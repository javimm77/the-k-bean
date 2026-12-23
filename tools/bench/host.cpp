// Headless host for CPU, latency and regression measurements (POSIX only, not built by default).
//   kbean_bench <firmware.mpf> [--engine native|original] [--rate 48000] [--block 64]
//               [--scenario steady|tour|controls|impulse] [--program 1] [--seconds 20] [--warmup 3]
//               [--paced] [--buffered] [--offline] [--counters] [--fifo <priority>] [--pin <cpu>] [--dump out.f32]
// Drives PluginProcessor the way a DAW does: prepareToPlay, then processBlock with MIDI. The
// input and the MIDI schedule depend only on the sample rate, so two builds render the same
// material and a change that must not alter the audio keeps the hash identical.
#include "PluginProcessor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    std::string firmware, scenario = "steady", dump;
    pod::DspEngine engine = pod::DspEngine::Reimplementation;
    double rate = 48000, seconds = 20, warmup = 3;
    int block = 64, program = 1, fifo = 0, pin = -1;
    bool paced = false, buffered = false, offline = false, counters = false;
};

struct MidiEvent {
    std::uint64_t frame;
    std::uint8_t status, data1, data2;
    bool twoBytes;
};

[[noreturn]] void usage(const char* name) {
    std::fprintf(stderr,
                 "usage: %s firmware.mpf [--engine native|original] [--rate hz] [--block samples]\n"
                 "       [--scenario steady|tour|controls|impulse] [--program 0..37] [--seconds s] [--warmup s]\n"
                 "       [--paced] [--buffered] [--offline] [--counters] [--fifo priority] [--pin cpu] [--dump out.f32]\n",
                 name);
    std::exit(2);
}

Options parse(int argc, char** argv) {
    if (argc < 2)
        usage(argv[0]);
    Options options;
    options.firmware = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string name = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc)
                usage(argv[0]);
            return argv[++i];
        };
        if (name == "--engine") {
            const auto engine = value();
            if (engine != "native" && engine != "original")
                usage(argv[0]);
            options.engine = engine == "native" ? pod::DspEngine::Reimplementation : pod::DspEngine::Original;
        } else if (name == "--rate")
            options.rate = std::atof(value().c_str());
        else if (name == "--block")
            options.block = std::atoi(value().c_str());
        else if (name == "--scenario")
            options.scenario = value();
        else if (name == "--program")
            options.program = std::atoi(value().c_str());
        else if (name == "--seconds")
            options.seconds = std::atof(value().c_str());
        else if (name == "--warmup")
            options.warmup = std::atof(value().c_str());
        else if (name == "--fifo")
            options.fifo = std::atoi(value().c_str());
        else if (name == "--pin")
            options.pin = std::atoi(value().c_str());
        else if (name == "--dump")
            options.dump = value();
        else if (name == "--paced")
            options.paced = true;
        else if (name == "--buffered")
            options.buffered = true;
        else if (name == "--offline")
            options.offline = true;
        else if (name == "--counters")
            options.counters = true;
        else
            usage(argv[0]);
    }
    if (options.rate <= 0 || options.block <= 0 || options.seconds <= 0 || options.warmup < 0)
        usage(argv[0]);
    return options;
}

// Plucked notes with decaying harmonics over a low noise floor. Gates, compressors and the
// input meter see both loud attacks and quiet tails.
std::vector<float> guitar(double rate, std::size_t frames) {
    constexpr double notes[]{82.41, 110.0, 146.83, 196.0, 246.94, 329.63, 196.0, 146.83};
    constexpr double noteSeconds = 0.4;
    std::vector<float> samples(frames);
    std::uint64_t noise = 12345;
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const auto note = static_cast<std::size_t>(t / noteSeconds);
        const double local = t - static_cast<double>(note) * noteSeconds;
        const double frequency = notes[note % std::size(notes)];
        double sample = 0;
        for (int harmonic = 1; harmonic <= 6; ++harmonic)
            sample += std::sin(2.0 * std::numbers::pi * frequency * harmonic * local) *
                      std::exp(-local * (2.0 + 1.5 * harmonic)) / harmonic;
        noise = noise * 6364136223846793005ull + 1442695040888963407ull;
        const double hiss = (static_cast<double>(noise >> 40) / (1 << 23) - 1.0) * 0.0005;
        samples[i] = static_cast<float>(0.25 * sample + hiss);
    }
    return samples;
}

std::vector<MidiEvent> schedule(const Options& options, std::uint64_t frames) {
    std::vector<MidiEvent> events;
    const auto at = [&](double seconds) { return static_cast<std::uint64_t>(seconds * options.rate); };
    const auto program = [&](std::uint64_t frame, int number) {
        events.push_back({frame, 0xc0, static_cast<std::uint8_t>(number), 0, true});
    };
    if (options.scenario == "steady" || options.scenario == "impulse") {
        program(0, options.program);
    } else if (options.scenario == "tour") {
        // Every preset, then Manual, for an equal share of the run.
        const auto total = options.warmup + options.seconds;
        for (int slot = 0; slot < 37; ++slot)
            program(at(total * slot / 37), slot == 36 ? 0 : slot + 1);
    } else if (options.scenario == "controls") {
        // A program change twice a second, with controller bursts in between.
        constexpr int controllers[]{1, 4, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
        const auto burst = at(0.096), spacing = std::max<std::uint64_t>(1, at(0.0001));
        std::uint64_t nextProgram = 0, step = 0;
        int number = 0;
        for (std::uint64_t frame = 0; frame < frames; frame += burst, ++step) {
            if (frame >= nextProgram) {
                program(frame, 1 + number++ % 36);
                nextProgram = frame + at(0.5);
                continue;
            }
            std::uint64_t offset = 0;
            for (const auto controller : controllers)
                events.push_back({frame + spacing * offset++, 0xb0, static_cast<std::uint8_t>(controller),
                                  static_cast<std::uint8_t>((step * 37 + controller * 11) % 128), false});
        }
    } else {
        std::fprintf(stderr, "unknown scenario %s\n", options.scenario.c_str());
        std::exit(2);
    }
    std::ranges::stable_sort(events, {}, &MidiEvent::frame);
    return events;
}

std::uint64_t cpuNs(clockid_t clock) {
    timespec value{};
    clock_gettime(clock, &value);
    return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ull + static_cast<std::uint64_t>(value.tv_nsec);
}

// User-mode instructions and cycles of every thread, counted only while enabled. Opened before
// the plug-in creates its threads, because a counter is inherited at thread creation. Counting
// makes every context switch dearer, so take the timings from a run without --counters.
class Counter {
public:
    Counter(bool enabled, std::uint64_t event) {
#ifdef __linux__
        if (!enabled)
            return;
        perf_event_attr attributes{};
        attributes.type = PERF_TYPE_HARDWARE;
        attributes.size = sizeof(attributes);
        attributes.config = event;
        attributes.disabled = 1;
        attributes.inherit = 1;
        attributes.exclude_kernel = 1;
        attributes.exclude_hv = 1;
        descriptor = static_cast<int>(syscall(SYS_perf_event_open, &attributes, 0, -1, -1, 0));
#else
        (void)enabled;
        (void)event;
#endif
    }
    ~Counter() {
#ifdef __linux__
        if (descriptor >= 0)
            close(descriptor);
#endif
    }
    Counter(const Counter&) = delete;
    Counter& operator=(const Counter&) = delete;

    void start() { control(true); }
    std::uint64_t stop() {
        control(false);
        std::uint64_t value = 0;
#ifdef __linux__
        if (descriptor < 0 || read(descriptor, &value, sizeof(value)) != sizeof(value))
            return 0;
#endif
        return value;
    }

private:
    void control(bool enable) {
#ifdef __linux__
        if (descriptor >= 0) {
            if (enable)
                ioctl(descriptor, PERF_EVENT_IOC_RESET, 0);
            ioctl(descriptor, enable ? PERF_EVENT_IOC_ENABLE : PERF_EVENT_IOC_DISABLE, 0);
        }
#else
        (void)enable;
#endif
    }
    int descriptor = -1;
};

double percentile(const std::vector<std::uint32_t>& sorted, double fraction) {
    if (sorted.empty())
        return 0;
    const auto index = std::min(sorted.size() - 1, static_cast<std::size_t>(fraction * static_cast<double>(sorted.size())));
    return sorted[index] / 1e3;
}

} // namespace

#ifdef KBEAN_BENCH_IN_SHARED_OBJECT
// kbean_bench_shared calls this from its own executable.
[[gnu::visibility("default")]] int kbeanBenchMain(int argc, char** argv) {
#else
int main(int argc, char** argv) {
#endif
    const auto options = parse(argc, argv);
    // Keep the run independent of the firmware path a plug-in instance may have remembered.
    setenv("XDG_CONFIG_HOME", "/nonexistent-kbean-bench", 1);
#ifdef __linux__
    Counter instructions(options.counters, PERF_COUNT_HW_INSTRUCTIONS), cycles(options.counters, PERF_COUNT_HW_CPU_CYCLES);
#else
    Counter instructions(false, 0), cycles(false, 0);
#endif
    const juce::ScopedJuceInitialiser_GUI juce;

    const auto warmupBlocks = static_cast<std::uint64_t>(std::ceil(options.warmup * options.rate / options.block));
    const auto measuredBlocks = static_cast<std::uint64_t>(std::ceil(options.seconds * options.rate / options.block));
    const auto blocks = warmupBlocks + measuredBlocks;
    const auto frames = blocks * static_cast<std::uint64_t>(options.block);

    auto input = guitar(options.rate, frames);
    if (options.scenario == "impulse") {
        std::ranges::fill(input, 0.0f);
        input[warmupBlocks * static_cast<std::uint64_t>(options.block)] = 0.5f;
    }
    const auto events = schedule(options, frames);
    std::vector<float> output(2 * frames, 0.0f);
    std::vector<std::uint32_t> durations(measuredBlocks, 0);

    pod::PluginProcessor processor(options.engine);
    if (!processor.loadFirmware(juce::File(juce::String::fromUTF8(options.firmware.c_str())), false)) {
        std::fprintf(stderr, "firmware: %s\n", processor.firmwareStatus().error.toRawUTF8());
        return 1;
    }
    processor.setNonRealtime(options.offline);
    processor.setPlayConfigDetails(1, 2, options.rate, options.block);
    processor.prepareToPlay(options.rate, options.block);
    if (options.buffered)
        processor.setBufferedAudio(true);
    const int latency = processor.getLatencySamples();

#ifdef __linux__
    if (options.pin >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(static_cast<unsigned>(options.pin), &set);
        if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0)
            std::fprintf(stderr, "could not pin the audio thread\n");
    }
    prctl(PR_SET_TIMERSLACK, 1, 0, 0, 0);
#endif
    if (options.fifo > 0) {
        sched_param parameter{};
        parameter.sched_priority = options.fifo;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &parameter) != 0)
            std::fprintf(stderr, "SCHED_FIFO was refused; running at normal priority\n");
    }

    juce::AudioBuffer<float> buffer(2, options.block);
    juce::MidiBuffer midi;
    midi.ensureSize(4096);
    std::size_t nextEvent = 0;
    std::uint64_t midiOut = 0, overruns = 0;
    const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 * options.block / options.rate));
    std::uint64_t processStart = 0, threadStart = 0;
    rusage usageStart{};
    Clock::time_point wallStart{}, origin = Clock::now();

    for (std::uint64_t index = 0; index < blocks; ++index) {
        if (index == warmupBlocks) {
            getrusage(RUSAGE_SELF, &usageStart);
            processStart = cpuNs(CLOCK_PROCESS_CPUTIME_ID);
            threadStart = cpuNs(CLOCK_THREAD_CPUTIME_ID);
            wallStart = Clock::now();
            instructions.start();
            cycles.start();
        }
        const auto first = index * static_cast<std::uint64_t>(options.block);
        std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(first), options.block, buffer.getWritePointer(0));
        buffer.clear(1, 0, options.block);
        midi.clear();
        for (; nextEvent < events.size() && events[nextEvent].frame < first + static_cast<std::uint64_t>(options.block); ++nextEvent) {
            const auto& event = events[nextEvent];
            const std::uint8_t bytes[3]{event.status, event.data1, event.data2};
            midi.addEvent(bytes, event.twoBytes ? 2 : 3, static_cast<int>(event.frame - first));
        }
        if (options.paced)
            std::this_thread::sleep_until(origin + period * static_cast<std::int64_t>(index));
        const auto start = Clock::now();
        processor.processBlock(buffer, midi);
        const auto elapsed = Clock::now() - start;
        if (index >= warmupBlocks) {
            durations[index - warmupBlocks] = static_cast<std::uint32_t>(
                std::min<std::int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count(), UINT32_MAX));
            overruns += elapsed > period;
        }
        for (const auto message : midi) {
            (void)message;
            ++midiOut;
        }
        auto* frame = output.data() + 2 * first;
        const auto* left = buffer.getReadPointer(0);
        const auto* right = buffer.getReadPointer(1);
        for (int i = 0; i < options.block; ++i) {
            frame[2 * i] = left[i];
            frame[2 * i + 1] = right[i];
        }
    }

    const auto userCycles = cycles.stop(), userInstructions = instructions.stop();
    const auto wallNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - wallStart).count();
    const auto processNs = cpuNs(CLOCK_PROCESS_CPUTIME_ID) - processStart;
    const auto threadNs = cpuNs(CLOCK_THREAD_CPUTIME_ID) - threadStart;
    rusage usageEnd{};
    getrusage(RUSAGE_SELF, &usageEnd);
    const auto micros = [](const timeval& a, const timeval& b) {
        return (b.tv_sec - a.tv_sec) * 1'000'000ll + (b.tv_usec - a.tv_usec);
    };

    std::uint64_t hash = 1469598103934665603ull;
    double peak = 0;
    for (const auto sample : output) {
        std::uint32_t bits;
        std::memcpy(&bits, &sample, sizeof(bits));
        hash = (hash ^ bits) * 1099511628211ull;
        peak = std::max(peak, static_cast<double>(std::abs(sample)));
    }
    if (!options.dump.empty()) {
        if (auto* file = std::fopen(options.dump.c_str(), "wb")) {
            std::fwrite(output.data(), sizeof(float), output.size(), file);
            std::fclose(file);
        }
    }

    const double audioSeconds = static_cast<double>(measuredBlocks) * options.block / options.rate;
    const double callSumMs = [&] {
        double sum = 0;
        for (const auto value : durations)
            sum += value;
        return sum / 1e6;
    }();
    auto sorted = durations;
    std::ranges::sort(sorted);
    std::printf("engine=%s rate=%.0f block=%d scenario=%s program=%d paced=%d buffered=%d offline=%d\n",
                options.engine == pod::DspEngine::Reimplementation ? "native" : "original", options.rate, options.block,
                options.scenario.c_str(), options.program, options.paced, options.buffered, options.offline);
    std::printf("hash=%016llx peak=%.6f frames=%llu latency=%d midiOut=%llu\n", static_cast<unsigned long long>(hash), peak,
                static_cast<unsigned long long>(frames), latency, static_cast<unsigned long long>(midiOut));
    std::printf("audio=%.3fs wall=%.1fms cpu=%.2f%% (process %.1fms: audio thread %.1fms, other threads %.1fms; user %.1fms, system %.1fms)\n",
                audioSeconds, wallNs / 1e6, 100.0 * processNs / 1e9 / audioSeconds, processNs / 1e6, threadNs / 1e6,
                // The two clocks are read one after the other: without other threads the difference can dip below zero.
                (processNs > threadNs ? processNs - threadNs : 0) / 1e6, micros(usageStart.ru_utime, usageEnd.ru_utime) / 1e3,
                micros(usageStart.ru_stime, usageEnd.ru_stime) / 1e3);
    if (options.counters)
        std::printf("user-mode per audio second: instructions=%.3fM cycles=%.3fM\n", userInstructions / 1e6 / audioSeconds,
                    userCycles / 1e6 / audioSeconds);
    std::printf("callback us: mean=%.1f p50=%.1f p90=%.1f p99=%.1f p99.9=%.1f max=%.1f period=%.1f overruns=%llu sum=%.1fms min=%.1f\n",
                callSumMs * 1e3 / static_cast<double>(measuredBlocks), percentile(sorted, 0.50), percentile(sorted, 0.90),
                percentile(sorted, 0.99), percentile(sorted, 0.999), sorted.empty() ? 0.0 : sorted.back() / 1e3,
                period.count() / 1e3, static_cast<unsigned long long>(overruns), callSumMs,
                sorted.empty() ? 0.0 : sorted.front() / 1e3);
    std::printf("switches: voluntary=%ld involuntary=%ld\n", usageEnd.ru_nvcsw - usageStart.ru_nvcsw,
                usageEnd.ru_nivcsw - usageStart.ru_nivcsw);

    if (options.scenario == "impulse") {
        // Report where the response to the single input sample starts and peaks.
        const auto origin = warmupBlocks * static_cast<std::uint64_t>(options.block);
        double responsePeak = 0;
        std::uint64_t peakFrame = origin;
        for (auto frame = origin; frame < frames; ++frame) {
            const auto magnitude = std::abs(static_cast<double>(output[2 * frame]));
            if (magnitude > responsePeak) {
                responsePeak = magnitude;
                peakFrame = frame;
            }
        }
        std::uint64_t onset = peakFrame;
        for (auto frame = origin; frame <= peakFrame; ++frame)
            if (std::abs(static_cast<double>(output[2 * frame])) >= 0.1 * responsePeak) {
                onset = frame;
                break;
            }
        std::printf("impulse: reported=%d onset=%llu peak=%llu samples after the input (peak %.6f)\n", latency,
                    static_cast<unsigned long long>(onset - origin), static_cast<unsigned long long>(peakFrame - origin),
                    responsePeak);
    }
    return 0;
}
