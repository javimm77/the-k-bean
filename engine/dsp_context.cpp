#include "dsp_context.h"
#include "timeline_interrupts.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__) && defined(__aarch64__)
#include <cstdint>
#include <cstdlib>
#include <new>
#else
#include <ucontext.h>
#include <cerrno>
#endif

#include <stdexcept>
#include <system_error>
#include <utility>

#if defined(__APPLE__) && defined(__aarch64__)
namespace {

struct alignas(16) Arm64Context {
    std::uint64_t x19, x20, x21, x22, x23, x24, x25, x26, x27, x28, x29, x30;
    std::uint64_t sp;
    std::uint64_t pad;
    double d8, d9, d10, d11, d12, d13, d14, d15;
};

extern "C" void pod_swap_context(Arm64Context* from, const Arm64Context* to) noexcept;
extern "C" void pod_fiber_trampoline() noexcept;

asm(
    ".text\n"
    ".globl _pod_swap_context\n"
    ".align 2\n"
    "_pod_swap_context:\n"
    "    stp x19, x20, [x0, #0]\n"
    "    stp x21, x22, [x0, #16]\n"
    "    stp x23, x24, [x0, #32]\n"
    "    stp x25, x26, [x0, #48]\n"
    "    stp x27, x28, [x0, #64]\n"
    "    stp x29, x30, [x0, #80]\n"
    "    mov x9, sp\n"
    "    str x9, [x0, #96]\n"
    "    stp d8,  d9,  [x0, #112]\n"
    "    stp d10, d11, [x0, #128]\n"
    "    stp d12, d13, [x0, #144]\n"
    "    stp d14, d15, [x0, #160]\n"
    "    ldp x19, x20, [x1, #0]\n"
    "    ldp x21, x22, [x1, #16]\n"
    "    ldp x23, x24, [x1, #32]\n"
    "    ldp x25, x26, [x1, #48]\n"
    "    ldp x27, x28, [x1, #64]\n"
    "    ldp x29, x30, [x1, #80]\n"
    "    ldr x9, [x1, #96]\n"
    "    mov sp, x9\n"
    "    ldp d8,  d9,  [x1, #112]\n"
    "    ldp d10, d11, [x1, #128]\n"
    "    ldp d12, d13, [x1, #144]\n"
    "    ldp d14, d15, [x1, #160]\n"
    "    ret\n"
    ".globl _pod_fiber_trampoline\n"
    ".align 2\n"
    "_pod_fiber_trampoline:\n"
    "    mov x0, x19\n"
    "    blr x20\n"
    "    brk #0\n"
);

} // namespace
#endif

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
            convertedThread = true;
        }
        ++users;
    }

    ~Platform() {
        DeleteFiber(fiber);
        if (--users == 0 && std::exchange(convertedThread, false))
            ConvertFiberToThread();
    }

    void resume() noexcept {
        caller = GetCurrentFiber();
        SwitchToFiber(fiber);
    }

    void yield() noexcept { SwitchToFiber(caller); }
#elif defined(__APPLE__) && defined(__aarch64__)
    explicit Platform(DspContext& owner)
        : stack(static_cast<std::byte*>(::operator new(stackSize, std::align_val_t{16}))) {
        auto top = reinterpret_cast<std::uintptr_t>(stack) + stackSize;
        top &= ~std::uintptr_t{15};
        fiber.sp = top;
        fiber.x29 = 0;
        fiber.x30 = reinterpret_cast<std::uint64_t>(&pod_fiber_trampoline);
        fiber.x19 = reinterpret_cast<std::uint64_t>(&owner);
        fiber.x20 = reinterpret_cast<std::uint64_t>(&entry);
    }

    ~Platform() {
        ::operator delete(stack, std::align_val_t{16});
    }

    void resume() noexcept { pod_swap_context(&caller, &fiber); }

    void yield() noexcept { pod_swap_context(&fiber, &caller); }
#else
    explicit Platform(DspContext& owner) : owner(owner), stack(stackSize) {
        if (getcontext(&fiber) == -1)
            throw std::system_error(errno, std::generic_category(), "get DSP context");
        fiber.uc_stack.ss_sp = stack.data();
        fiber.uc_stack.ss_size = stack.size();
        fiber.uc_link = &caller;
        makecontext(&fiber, entry, 0);
    }

    void resume() noexcept {
        auto* previous = std::exchange(entering, &owner);
        swap(caller, fiber);
        entering = previous;
    }

    void yield() noexcept { swap(fiber, caller); }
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
    static inline thread_local bool convertedThread = false;
    void* caller = nullptr;
    void* fiber = nullptr;
#elif defined(__APPLE__) && defined(__aarch64__)
    static void entry(DspContext* owner) noexcept {
        owner->run();
        owner->platform->yield();
        std::terminate();
    }

    std::byte* stack = nullptr;
    Arm64Context caller{}, fiber{};
#else
    static void entry() noexcept { entering->run(); }

    static void swap(ucontext_t& from, const ucontext_t& to) noexcept {
        if (swapcontext(&from, &to) == -1)
            std::terminate();
    }

    static inline thread_local DspContext* entering = nullptr;
    DspContext& owner;
    std::vector<std::byte> stack;
    ucontext_t caller{}, fiber{};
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
    auto* previous = std::exchange(TimelineHooks::active, timelineHooks);
    platform->resume();
    timelineHooks = std::exchange(TimelineHooks::active, previous);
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
