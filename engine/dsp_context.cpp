#include "dsp_context.h"
#include "timeline_interrupts.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "fiber.h"
#endif

#include <stdexcept>
#include <system_error>
#include <utility>

namespace pod {

class DspContext::Platform {
public:
#ifdef _WIN32
    explicit Platform(DspContext& owner) {
        fiber = CreateFiberEx(0, stackSize, FIBER_FLAG_FLOAT_SWITCH, entry, &owner);
        if (!fiber)
            throw std::system_error(GetLastError(), std::system_category(), "create DSP fiber");
        if (!IsThreadAFiber()) {
            if (!ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH)) {
                const auto error = GetLastError();
                DeleteFiber(fiber);
                throw std::system_error(error, std::system_category(), "convert board thread to fiber");
            }
            convertedCaller = GetCurrentFiber();
        }
        // A board fiber may migrate. Only contexts on the converted root fiber
        // share ownership of its thread-local conversion.
        ownsConversion = convertedCaller == GetCurrentFiber();
        if (ownsConversion)
            ++users;
    }

    ~Platform() {
        DeleteFiber(fiber);
        if (ownsConversion && --users == 0) {
            convertedCaller = nullptr;
            ConvertFiberToThread();
        }
    }

    void resume() noexcept {
        caller = GetCurrentFiber();
        SwitchToFiber(fiber);
    }

    void yield() noexcept { SwitchToFiber(caller); }
#else
    explicit Platform(DspContext& owner) : fiber(entry, &owner, stackSize) {}

    void resume() noexcept { fiber.resume(); }

    void yield() noexcept { fiber.yield(); }
#endif

private:
    static constexpr std::size_t stackSize = 1024 * 1024;
#ifdef _WIN32
    static void CALLBACK entry(void* data) noexcept {
        auto& owner = *static_cast<DspContext*>(data);
        owner.run();
        owner.platform->yield();
        std::terminate();
    }

    static inline thread_local unsigned users = 0;
    static inline thread_local void* convertedCaller = nullptr;
    bool ownsConversion = false;
    void* caller = nullptr;
    void* fiber = nullptr;
#else
    static void entry(void* owner) noexcept { static_cast<DspContext*>(owner)->run(); }

    Fiber fiber;
#endif
};

DspContext::DspContext(HeadlessDsp& dsp, bool collectTrace, bool useJit, bool profileDma, Dma5Mode dma5Mode,
                       bool coldStart)
    : dsp(dsp), collectTrace(collectTrace), useJit(useJit), profileDma(profileDma), dma5Mode(dma5Mode),
      coldStart(coldStart), platform(std::make_unique<Platform>(*this)) {}

DspContext::~DspContext() {
    if (started && !finished)
        resume();
}

Mode1Timeline::Reply DspContext::send(Mode1Timeline::Event event) {
    Mode1Timeline::Reply reply;
    send(std::span(&event, 1), std::span(&reply, 1));
    return reply;
}

void DspContext::send(std::span<const Mode1Timeline::Event> events, std::span<Mode1Timeline::Reply> replies) {
    if (finished)
        throw std::logic_error("DSP timeline has already finished");
    if (events.empty() || events.size() != replies.size())
        throw std::logic_error("DSP timeline needs one reply per event");
    pendingEvents = events;
    pendingReplies = replies;
    started = true;
    resume();
    if (error)
        std::rethrow_exception(error);
    if (finished || !pendingEvents.empty() || !pendingReplies.empty())
        throw std::logic_error("DSP timeline stopped before replying");
}

void DspContext::finish() {
    if (started && !finished)
        resume();
    if (error)
        std::rethrow_exception(error);
    if (!finished)
        throw std::logic_error("DSP timeline did not return to idle");
}

void DspContext::resume() noexcept {
    // The hooks are in effect only while the emulator executes.
    auto& active = dsp.timelineHooks();
    const auto* previous = std::exchange(active, timelineHooks);
    platform->resume();
    timelineHooks = std::exchange(active, previous);
}

void DspContext::run() noexcept {
    using Clock = std::chrono::steady_clock;
    try {
        dsp.runTimeline(
            [&]() -> std::optional<Mode1Timeline::Event> {
                if (pendingEvents.empty())
                    return {};
                const auto event = pendingEvents.front();
                pendingEvents = pendingEvents.subspan(1);
                return event;
            },
            [&](Mode1Timeline::Reply response) {
                pendingReplies.front() = response;
                pendingReplies = pendingReplies.subspan(1);
                if (!pendingReplies.empty())
                    return;
                if (profiling)
                    dspNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - dspStart).count();
                platform->yield();
                if (profiling)
                    dspStart = Clock::now();
            }, collectTrace, useJit, profileDma, dma5Mode, coldStart);
    } catch (...) {
        error = std::current_exception();
    }
    finished = true;
}

} // namespace pod
