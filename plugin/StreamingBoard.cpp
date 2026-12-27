#include "StreamingBoard.h"
#include "streaming_dsp.h"
#include "fiber.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#ifndef _WIN32
#include <time.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <CoreAudio/CoreAudio.h>
#include <os/workgroup.h>
#endif

namespace pod {

double StreamingBoard::additionalDelayFrames(DspEngine engine, bool oversample) {
    return engine == DspEngine::Reimplementation && oversample ? streaming::Processor::delayFrames : 0.0;
}

// An explicit choice in a session takes precedence over this startup default.
AudioProcessing defaultAudioProcessing() {
    const char* choice = std::getenv("KBEAN_INLINE");
    if (choice && (*choice == '0' || *choice == '1'))
        return *choice == '1' ? AudioProcessing::Inline : AudioProcessing::Worker;
#if defined(__linux__) || defined(_WIN32)
    return AudioProcessing::Inline;
#else
    return AudioProcessing::Worker;
#endif
}

namespace {

using Timeline = Mode1Timeline;
using Op = Timeline::Operation;
constexpr std::uint64_t slotTicks = 48'000'000 / (2 * StreamingBoard::sampleRate);
constexpr std::uint64_t frameTicks = 2 * slotTicks;

std::uint64_t frameBoundary(std::uint64_t tick) { return (tick + frameTicks - 1) / frameTicks * frameTicks; }

std::uint64_t dspCycle(std::uint64_t tick) {
    // Round from the 48 MHz peripheral clock up to the next 100 MHz DSP cycle.
    return tick / 12 * 25 + (tick % 12 * 25 + 11) / 12;
}

// A slot is a whole number of DSP cycles, so consecutive slots need no second conversion.
static_assert(slotTicks % 12 == 0);
constexpr std::uint64_t slotCycles = slotTicks / 12 * 25;

struct RenderBlock {
    std::span<const StreamingBoard::Stereo> input;
    std::span<StreamingBoard::Stereo> output;
    std::span<TimedControlEvent> events;
    std::vector<StreamingBoard::MidiMessage>& reports;
    PanelState& panel;
    bool mirrorMono;
    StreamingBoard::ProcessingMode mode;
    bool inputClipped = false;
};

struct Request {
    RenderBlock* audio{};
    ProjectState* snapshot{};
    bool* normalApplication{};
    bool usePhysicalRouting = false;
    bool* canSwitchEngine{};
};

struct StopBoard {};

void check(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

#ifdef __APPLE__
void requestRealtimeThread() {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    mach_timebase_info_data_t tb{};
    if (mach_timebase_info(&tb) == KERN_SUCCESS && tb.numer != 0) {
        const auto toAbs = [&](uint64_t ns) { return static_cast<uint32_t>((ns * tb.denom) / tb.numer); };
        thread_time_constraint_policy_data_t p{toAbs(2'900'000), toAbs(2'000'000), toAbs(2'700'000), 1};
        thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&p), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    }
}
#endif

#ifdef _WIN32
class AudioThreadPriority {
public:
    ~AudioThreadPriority() { setRealtime(false); }

    void setRealtime(bool live) {
        if (live == realtime)
            return;
        realtime = live;
        if (live) {
            DWORD taskIndex = 0;
            task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        } else if (task) {
            AvRevertMmThreadCharacteristics(task);
            task = nullptr;
        }
    }

private:
    HANDLE task = nullptr;
    bool realtime = false;
};
#elif defined(__APPLE__)
// Join the default output device's audio workgroup so the scheduler places the
// DSP worker alongside the host's I/O thread (performance cores, shared
// deadline) instead of treating it as an unrelated thread.
class AudioWorkgroupMembership {
public:
    AudioWorkgroupMembership() {
        // Opt in with KBEAN_WORKGROUP=1. It gave no measured gain, and a DAW's CPU
        // meter can read very differently once the worker shares the I/O workgroup.
        const char* enabled = std::getenv("KBEAN_WORKGROUP");
        if (!enabled || *enabled != '1')
            return;
        AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice,
                                           kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectID device = kAudioObjectUnknown;
        UInt32 size = sizeof(device);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr ||
            device == kAudioObjectUnknown)
            return;
        address = {kAudioDevicePropertyIOThreadOSWorkgroup, kAudioObjectPropertyScopeGlobal,
                   kAudioObjectPropertyElementMain};
        os_workgroup_t group = nullptr;
        size = sizeof(group);
        if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &group) != noErr || !group)
            return;
        if (os_workgroup_join(group, &token) == 0) {
            workgroup = group;
            joined = true;
        }
    }

    ~AudioWorkgroupMembership() {
        if (joined)
            os_workgroup_leave(workgroup, &token);
        if (workgroup)
            os_release(workgroup);
    }

    AudioWorkgroupMembership(const AudioWorkgroupMembership&) = delete;
    AudioWorkgroupMembership& operator=(const AudioWorkgroupMembership&) = delete;

private:
    os_workgroup_t workgroup = nullptr;
    os_workgroup_join_token_s token{};
    bool joined = false;
};
#endif

} // namespace

// Runs the board, which waits for its next request in the middle of the controller's code.
//
// Inline, the board is a fiber: a request resumes it on the calling thread, and it yields when
// it wants the next one. No other thread is involved, so an audio callback costs no context
// switch and its timing does not depend on a second thread being scheduled. Only a buffered
// render, which has to proceed while the caller does something else, borrows a helper thread.
//
// Otherwise the board owns a thread, and every request is handed to it and awaited.
class StreamingBoard::Worker {
public:
    Worker(Image image, const std::optional<ProjectState>& state, bool jit, bool scanPanel,
           std::optional<PowerOn> powerOn, AirRoute defaultAir, DspEngine engine, AudioProcessing processing, bool oversample)
        : startup{std::move(image), state, jit, scanPanel, powerOn, defaultAir, engine, oversample},
          inlineBoard(processing == AudioProcessing::Inline) {
        try {
            if (inlineBoard) {
                board.emplace(&Worker::boardEntry, this, boardStackBytes);
                board->resume(); // Boots the board. It yields at its first request.
                if (error)
                    std::rethrow_exception(error);
                return;
            }
            thread = std::thread([this] { threadMain(); });
            std::unique_lock lock(gate);
            changed.wait(lock, [&] { return initialized || stopped; });
            if (error)
                std::rethrow_exception(error);
        } catch (...) {
            stop();
            throw;
        }
    }

    ~Worker() { stop(); }

    void submit(Request request) {
        std::scoped_lock client(clientGate);
        std::unique_lock lock(gate);
        waitIdle(lock);
        if (inlineBoard) {
            lock.unlock();
            pending = &request;
            board->resume();
            if (error)
                std::rethrow_exception(error);
            check(!stopped, "The POD board has stopped");
            return;
        }
        pending = &request;
        wake.store(true, std::memory_order_release);
        changed.notify_all();
        waitIdle(lock);
    }

    void startRender(RenderBuffers& buffers, bool mirrorMono, ProcessingMode mode) {
        std::scoped_lock client(clientGate);
        std::unique_lock lock(gate);
        check(!bufferedBlock, "The previous POD render has not been collected");
        waitIdle(lock);
        if (inlineBoard && !thread.joinable())
            thread = std::thread([this] { helperMain(); });
        std::swap(bufferedAudio, buffers);
        bufferedAudio.reports.clear();
        bufferedBlock.emplace(RenderBlock{bufferedAudio.input, bufferedAudio.output, bufferedAudio.events,
                                           bufferedAudio.reports, bufferedPanel, mirrorMono, mode});
        bufferedRequest.audio = &*bufferedBlock;
        if (inlineBoard)
            rendering = true;
        else
            pending = &bufferedRequest;
        wake.store(true, std::memory_order_release);
        changed.notify_all();
    }

    void finishRender(RenderBuffers& buffers, PanelState& panel) {
        std::scoped_lock client(clientGate);
        std::unique_lock lock(gate);
        check(bufferedBlock.has_value(), "No pending POD render");
        waitIdle(lock);
        bufferedBlock.reset();
        std::swap(bufferedAudio, buffers);
        panel = bufferedPanel;
    }

    int currentProgram() const { return program.load(std::memory_order_relaxed); }
    PanelLayout layout;
    PanelState initialPanel;

private:
    class BoardClock;

    struct Startup {
        Image image;
        std::optional<ProjectState> state;
        bool jit, scanPanel;
        std::optional<PowerOn> powerOn;
        AirRoute defaultAir;
        DspEngine engine;
        bool oversample;
    };

    void stop() {
        {
            std::scoped_lock lock(gate);
            stopped = true;
            wake.store(true, std::memory_order_release);
        }
        changed.notify_all();
        if (thread.joinable())
            thread.join();
        // The board is waiting for a request. It unwinds when it finds itself stopped.
        if (board && !boardFinished) {
            try {
                board->resume();
            } catch (const std::system_error&) {
                // Windows could not convert the caller. There is no stack to unwind
                // on a failed boot, and teardown must never throw into the host.
            }
        }
    }

    // The board is busy while its own thread serves a request, or while the helper renders a block.
    void waitIdle(std::unique_lock<std::mutex>& lock) {
        changed.wait(lock, [&] { return !(inlineBoard ? rendering : pending != nullptr) || stopped; });
        if (error)
            std::rethrow_exception(error);
        check(!stopped, "The POD board has stopped");
    }

    // Stay on-core briefly: a core that idles between blocks drops to a low clock on Apple Silicon.
    void spinUntilWoken(std::unique_lock<std::mutex>& lock) {
        if (!spinNs || !realtimeBlocks.load(std::memory_order_relaxed))
            return;
        lock.unlock();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(spinNs);
        while (!wake.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
#if defined(__aarch64__)
            __builtin_arm_yield();
#endif
        }
        lock.lock();
    }

    // Called by the board: completes the request it was given and waits for the next one.
    Request& nextRequest() {
        if (inlineBoard) {
            pending = nullptr;
            // Whoever resumes the board has set the next request, or stopped it.
            if (!stopped)
                board->yield();
            if (stopped)
                throw StopBoard{};
            return *pending;
        }
        std::unique_lock lock(gate);
        pending = nullptr;
        wake.store(false, std::memory_order_release);
        initialized = true;
        changed.notify_all();
        spinUntilWoken(lock);
        changed.wait(lock, [&] { return pending || stopped; });
        if (stopped)
            throw StopBoard{};
        return *pending;
    }

    void run() noexcept;
    void threadMain() noexcept;
    void helperMain() noexcept;

    static void boardEntry(void* self) noexcept {
        auto& worker = *static_cast<Worker*>(self);
        worker.run();
        worker.boardFinished = true;
    }

    // The controller's code and the native engine nest far less deep than this.
    static constexpr std::size_t boardStackBytes = 1024 * 1024;

    const Startup startup;
    const bool inlineBoard;
    std::mutex clientGate, gate;
    // Keep the worker warm by default on Apple Silicon. KBEAN_SPIN_US overrides
    // the duration on every platform, including zero to sleep immediately.
#if defined(__APPLE__)
    static constexpr std::uint64_t defaultSpinUs = 1000;
#else
    static constexpr std::uint64_t defaultSpinUs = 0;
#endif
    const std::uint64_t spinNs = [] {
        const auto* value = std::getenv("KBEAN_SPIN_US");
        return (value ? std::strtoull(value, nullptr, 10) : defaultSpinUs) * 1000;
    }();
    std::condition_variable changed;
    Request* pending = nullptr;
    std::atomic<bool> realtimeBlocks{false}; // spin only while the host renders in real time
    std::atomic<bool> wake{false}; // mirrors pending || stopped for the lock-free spin
    std::exception_ptr error;
    std::atomic<int> program = 1;
    bool initialized = false;
    // Atomic for the inline board: it looks at this without the gate, also on the helper thread.
    std::atomic<bool> stopped{false};
    bool rendering = false; // Inline: the helper thread has a buffered block to render.
    RenderBuffers bufferedAudio;
    PanelState bufferedPanel;
    std::optional<RenderBlock> bufferedBlock;
    Request bufferedRequest;
    std::optional<Fiber> board;
    bool boardFinished = false;
    // The board's own thread, or inline the helper for buffered renders, started at the first one.
    std::thread thread;
};

class StreamingBoard::Worker::BoardClock final : public HeadlessArmClock {
public:
    BoardClock(Worker& worker, std::span<const std::uint8_t> image, const std::optional<ProjectState>& state,
               bool jit, std::optional<PowerOn> powerOn, AirRoute defaultAir, DspEngine engine, bool oversample)
        : HeadlessArmClock(slotTicks), worker(worker), dsp(image, jit, engine, oversample),
          arm(HeadlessArm::NativeDspStartup{}, image, dsp,
              state ? std::span(state->presetFlash) : std::span<const std::uint8_t>{},
              state ? std::span(state->globalFlash) : std::span<const std::uint8_t>{},
              state ? std::span(state->modelFlash) : std::span<const std::uint8_t>{}) {
        ProjectState defaultPanel;
        defaultPanel.panelAdc[7] = 1023;
        defaultPanel.route |= 8;
        const auto* startupPanel = state && powerOn ? &*state : nullptr;
        if (!state && defaultAir == AirRoute::Direct)
            startupPanel = &defaultPanel;
        arm.bootWithSettings(*this, 0, powerOn ? powerOn->buttons : 0, startupPanel);
        if (state && !powerOn)
            arm.restoreProjectState(*state);
        const auto origin = frameBoundary(arm.tick());
        arm.advance(origin);
        synchronize(origin);
        if (!arm.serviceActive())
            while (arm.nextMidiOutput()) {}
        audioEnabled = arm.normalAppReady() || arm.serviceActive();
        worker.layout = arm.panelLayout();
        worker.initialPanel = arm.panelState();
    }

    void stream(bool scanPanel) {
        if (scanPanel)
            arm.startPanelPolling(UINT64_MAX);
        exchangeBlock();
        if (arm.serviceActive())
            collectMidi();
        for (;;) {
            if (arm.dispatchControl(end)) {
                if (!block)
                    return;
                collectMidi();
                if (!audioEnabled && arm.normalAppReady()) {
                    arm.advance(frameBoundary(arm.tick()));
                    audioEnabled = true;
                }
                continue;
            }
            if (arm.tick() < end)
                arm.advance(end);
            exchangeBlock();
        }
    }

    void drainSlots(std::uint64_t until) override {
        while (nextSlot <= until) {
            bool first = nextSlot % frameTicks != 0;
            if (block && first && position == block->input.size()) {
                try {
                    exchangeBlock();
                } catch (const StopBoard&) {
                    // A board replacement can arrive mid-SHI transaction. With
                    // the host buffers released, finish this controller call on
                    // silence before destroying the suspended DSP context.
                    check(!block, "Stopped with host audio still attached");
                }
            }
            // The ARM is waiting through this interval. Keep each slot timestamp
            // and stop at this host block's last slot before requesting more input.
            auto count = std::min<std::uint64_t>((until - nextSlot) / slotTicks + 1, slotEvents.size());
            if (block)
                count = std::min<std::uint64_t>(count, 2 * (block->input.size() - position) - !first);
            auto frame = position;
            auto even = first;
            auto due = dspCycle(nextSlot);
            for (auto& event : std::span(slotEvents).first(count)) {
                const auto input = block && even && audioEnabled ? block->input[frame] : Stereo{};
                event = {due, Op::slot, input};
                due += slotCycles;
                nextSlot += slotTicks;
                frame += !even;
                even = !even;
            }
            if (block && frame == block->input.size() && even &&
                arm.normalAppReady() && arm.load(0x400005c8) == 1)
                slotEvents[count - 1].data = 1;

            const auto replies = std::span(slotReplies).first(count);
            dsp.sendSlots(std::span(slotEvents).first(count), replies);
            const auto mono = block && block->mirrorMono && !arm.stereoOutput();
            for (const auto& reply : replies) {
                check(reply.hasPcm == !first, "Unexpected DSP codec slot order");
                first = !first;
                if (block && reply.hasPcm) {
                    auto pcm = audioEnabled ? reply.pcm : Stereo{};
                    if (mono)
                        pcm[1] = pcm[0];
                    block->output[position++] = pcm;
                    block->inputClipped = reply.value != 0;
                }
            }
        }
    }

    void synchronize(std::uint64_t tick) override { send(tick, Op::probe); }
    bool ready(std::uint64_t tick) override { return send(tick, Op::ready).value != 0; }
    void selectDspImage(unsigned mode) override {
        dsp.selectImage(mode, dspCycle(arm.tick()), nextSlot % frameTicks != 0);
    }
    void resetDsp(std::uint64_t tick, bool asserted) override { send(tick, Op::reset, {}, asserted); }

    void startWord(std::uint64_t tick) override {
        outgoing = send(tick, Op::start).value;
        incoming = 0;
        byteIndex = 0;
    }

    std::uint8_t finishByte(std::uint64_t tick, std::uint8_t byte) override {
        const auto reply = static_cast<std::uint8_t>(outgoing >> (16 - 8 * byteIndex));
        incoming = (incoming << 8) | byte;
        if (++byteIndex == 3)
            send(tick, Op::word, {}, incoming);
        return reply;
    }

private:
    Timeline::Reply send(std::uint64_t tick, Op operation, Stereo input = {}, std::uint32_t data = 0) {
        return dsp.send({dspCycle(tick), operation, input, data});
    }

    // KBEAN_BLOCK_STATS=<file>: wall vs on-CPU time the worker spends per host block.
    struct BlockStats {
        const char* path = std::getenv("KBEAN_BLOCK_STATS");
        std::uint64_t startWall = 0, startCpu = 0, lastEnd = 0;
        std::uint64_t realtime = 0, spinUs = 0;
        std::uint64_t blocks = 0, busyWall = 0, busyCpu = 0, waitWall = 0, maxWall = 0, over = 0, frames = 0;
        std::uint64_t stackBytes = 0; // The most stack the inline board has used.
        static std::uint64_t wall() {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }
        static std::uint64_t cpu() {
#ifdef _WIN32
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user))
                return 0;
            ULARGE_INTEGER kernelTime{};
            kernelTime.LowPart = kernel.dwLowDateTime;
            kernelTime.HighPart = kernel.dwHighDateTime;
            ULARGE_INTEGER userTime{};
            userTime.LowPart = user.dwLowDateTime;
            userTime.HighPart = user.dwHighDateTime;
            return (kernelTime.QuadPart + userTime.QuadPart) * 100;
#elif defined(__APPLE__)
            return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
#else
            timespec value{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value);
            return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ull +
                   static_cast<std::uint64_t>(value.tv_nsec);
#endif
        }
        void finish(std::size_t blockFrames) {
            if (!path || !startWall)
                return;
            const auto w = wall() - startWall;
            busyWall += w;
            busyCpu += cpu() - startCpu;
            maxWall = std::max(maxWall, w);
            frames += blockFrames;
            if (w > blockFrames * 1'000'000'000ull / StreamingBoard::sampleRate)
                ++over;
            lastEnd = wall();
            if (++blocks % 512 == 0)
                if (auto* f = std::fopen(path, "w")) {
                    std::fprintf(f, "blocks=%llu boardFrames=%llu busyWallMs=%.1f busyCpuMs=%.1f waitWallMs=%.1f "
                                    "maxBlockWallUs=%.0f blocksOverBudget=%llu realtimeBlocks=%llu spinUs=%llu "
                                    "inlineStackBytes=%llu\n",
                                 (unsigned long long)blocks, (unsigned long long)frames, busyWall / 1e6, busyCpu / 1e6,
                                 waitWall / 1e6, maxWall / 1e3, (unsigned long long)over, (unsigned long long)realtime,
                                 (unsigned long long)spinUs, (unsigned long long)stackBytes);
                    std::fclose(f);
                }
        }
        void begin() {
            if (!path)
                return;
            startWall = wall();
            startCpu = cpu();
            if (lastEnd)
                waitWall += startWall - lastEnd;
        }
    } blockStats;

    void exchangeBlock() {
        blockStats.spinUs = worker.spinNs / 1000;
#ifndef _WIN32
        if (blockStats.path && worker.board && blockStats.blocks % 512 == 511)
            blockStats.stackBytes = worker.board->stackUsed();
#endif
        check(!block || position == block->output.size(), "Incomplete POD audio block");
        if (block)
            blockStats.finish(block->input.size());
        if (block) {
            block->panel = arm.panelState();
            block->panel.inputClipped = block->inputClipped;
        }
        worker.program.store(arm.currentProgram(), std::memory_order_relaxed);
        block = nullptr;
        for (;;) {
            auto& request = worker.nextRequest();
            if (request.snapshot) {
                if (request.canSwitchEngine)
                    *request.canSwitchEngine = arm.panelState().advancedAvailable;
                *request.snapshot = arm.projectState();
                const auto normal = arm.normalAppReady() && !arm.serviceActive() && !arm.cabinetTuningActive();
                if (request.normalApplication)
                    *request.normalApplication = normal;
                if (request.usePhysicalRouting || !normal) {
                    // Special startup modes can hold the audio routing in a different state from the switches.
                    const auto panel = arm.panelState();
                    request.snapshot->panelAdc[7] = panel.adc[7];
                    request.snapshot->route = 4 | (panel.digital & 2) | (panel.adc[7] >= 512 ? 8 : 0);
                }
                continue;
            }
            block = request.audio;
            worker.realtimeBlocks.store(block->mode == ProcessingMode::Realtime, std::memory_order_relaxed);
#ifdef _WIN32
            // Only our dedicated worker owns this MMCSS registration. Never change host priority.
            if (!worker.inlineBoard)
                audioPriority.setRealtime(block->mode == ProcessingMode::Realtime);
#endif
            break;
        }
        blockStats.realtime += block->mode == ProcessingMode::Realtime;
        blockStats.begin();
        position = 0;
        origin = nextSlot - slotTicks;
        end = origin + block->input.size() * frameTicks;
        for (auto& event : block->events) {
            event.arrival = origin + event.arrival * frameTicks;
            if (event.midiChannel == localMidiChannel)
                event.midiChannel = arm.midiReceiveChannel();
            arm.queueControl(std::move(event));
        }
    }

    void collectMidi() {
        const auto frame = std::min<std::uint64_t>((std::max(origin, arm.tick()) - origin) / frameTicks,
                                                   block->output.size() - 1);
        while (const auto message = arm.nextMidiOutput()) {
            const auto bytes = std::span(message->bytes).first(message->size);
            if (bytes.empty())
                continue;
            if (bytes.front() == 0xf0 || !sysex.empty()) {
                sysex.insert(sysex.end(), bytes.begin(), bytes.end());
                if (sysex.back() == 0xf7)
                    block->reports.push_back({static_cast<std::size_t>(frame), std::exchange(sysex, {})});
            } else {
                block->reports.push_back({static_cast<std::size_t>(frame), {bytes.begin(), bytes.end()}});
            }
        }
    }

    Worker& worker;
    StreamingDsp dsp;
    HeadlessArm arm;
#ifdef _WIN32
    AudioThreadPriority audioPriority;
#endif
    static constexpr std::size_t slotsPerBatch = 256;
    std::array<Timeline::Event, slotsPerBatch> slotEvents;
    std::array<Timeline::Reply, slotsPerBatch> slotReplies;
    RenderBlock* block = nullptr;
    std::size_t position = 0;
    std::uint64_t origin = 0, end = 0;
    std::uint32_t incoming = 0, outgoing = 0;
    unsigned byteIndex = 0;
    bool audioEnabled = false;
    std::vector<std::uint8_t> sysex;
};

void StreamingBoard::Worker::run() noexcept {
    try {
        BoardClock clock{*this, *startup.image, startup.state, startup.jit, startup.powerOn, startup.defaultAir,
                         startup.engine, startup.oversample};
        clock.stream(startup.scanPanel);
    } catch (const StopBoard&) {
        return;
    } catch (...) {
        {
            std::scoped_lock lock(gate);
            error = std::current_exception();
            stopped = true;
        }
        changed.notify_all();
    }
}

void StreamingBoard::Worker::threadMain() noexcept {
#ifdef __APPLE__
    requestRealtimeThread();
    // Declared after the policy so it is left before the thread exits.
    AudioWorkgroupMembership workgroup;
#endif
    run();
}

// Inline, a buffered render has to proceed while its caller returns: this thread resumes the
// board for it. Requests that are waited for never come here.
void StreamingBoard::Worker::helperMain() noexcept {
#ifdef __APPLE__
    requestRealtimeThread();
    AudioWorkgroupMembership workgroup;
#endif
#ifdef _WIN32
    AudioThreadPriority priority;
#endif
    std::unique_lock lock(gate);
    for (;;) {
        spinUntilWoken(lock);
        changed.wait(lock, [&] { return rendering || stopped; });
        if (stopped)
            return;
        wake.store(false, std::memory_order_release);
        lock.unlock();
        pending = &bufferedRequest;
#ifdef _WIN32
        priority.setRealtime(bufferedBlock->mode == ProcessingMode::Realtime);
#endif
        try {
            board->resume();
        } catch (...) {
            lock.lock();
            error = std::current_exception();
            stopped = true;
            rendering = false;
            changed.notify_all();
            return;
        }
        lock.lock();
        rendering = false;
        changed.notify_all();
    }
}

StreamingBoard::StreamingBoard(Image image, const std::optional<ProjectState>& state, bool jit, bool scanPanel,
                               std::optional<PowerOn> powerOn, AirRoute defaultAir, DspEngine engine, AudioProcessing processing, bool oversample)
    : worker(std::make_unique<Worker>(std::move(image), state, jit, scanPanel, powerOn, defaultAir, engine, processing, oversample)),
      lastPanel(worker->initialPanel) {}

StreamingBoard::~StreamingBoard() = default;

void StreamingBoard::render(std::span<const Stereo> input, std::span<Stereo> output,
                            std::span<TimedControlEvent> events, std::vector<MidiMessage>& reports, bool mirrorMono,
                            ProcessingMode mode) {
    check(input.size() == output.size() && !input.empty(), "Invalid POD audio block size");
    check(std::ranges::all_of(events, [&](const auto& event) { return event.arrival < input.size(); }),
          "MIDI event outside the POD audio block");
    reports.clear();
    RenderBlock block{input, output, events, reports, lastPanel, mirrorMono, mode};
    worker->submit({&block, nullptr});
}

void StreamingBoard::startRender(RenderBuffers& buffers, bool mirrorMono, ProcessingMode mode) {
    check(buffers.input.size() == buffers.output.size() && !buffers.input.empty(), "Invalid POD audio block size");
    check(std::ranges::all_of(buffers.events, [&](const auto& event) { return event.arrival < buffers.input.size(); }),
          "MIDI event outside the POD audio block");
    worker->startRender(buffers, mirrorMono, mode);
}

void StreamingBoard::finishRender(RenderBuffers& buffers) {
    worker->finishRender(buffers, lastPanel);
}

ProjectState StreamingBoard::projectState(bool* normalApplication, bool usePhysicalRouting, bool* canSwitchEngine) {
    ProjectState result;
    worker->submit({nullptr, &result, normalApplication, usePhysicalRouting, canSwitchEngine});
    return result;
}

int StreamingBoard::currentProgram() const { return worker->currentProgram(); }
const PanelLayout& StreamingBoard::panelLayout() const { return worker->layout; }

} // namespace pod
