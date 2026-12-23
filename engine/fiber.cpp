#include "fiber.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <system_error>

namespace pod {

class Fiber::Platform {
public:
    Platform(Entry entry, void* argument, std::size_t stackBytes) : entry(entry), argument(argument) {
        fiber = CreateFiberEx(0, stackBytes, FIBER_FLAG_FLOAT_SWITCH, start, this);
        if (!fiber)
            throw std::system_error(GetLastError(), std::system_category(), "create board fiber");
    }

    ~Platform() { DeleteFiber(fiber); }

    void resume() {
        // The DAW can move successive calls between threads or use fibers itself.
        // Own a conversion only for this call and never reuse a previous caller.
        const bool convert = !IsThreadAFiber();
        caller = convert ? ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH) : GetCurrentFiber();
        if (!caller)
            throw std::system_error(GetLastError(), std::system_category(), "convert board caller");
        SwitchToFiber(fiber);
        if (convert)
            ConvertFiberToThread();
    }

    void yield() noexcept { SwitchToFiber(caller); }

private:
    static void CALLBACK start(void* data) noexcept {
        auto& self = *static_cast<Platform*>(data);
        self.entry(self.argument);
        self.yield(); // Returning from a Windows fiber entry would exit the host thread.
        std::terminate();
    }

    Entry entry;
    void* argument;
    void* fiber;
    void* caller = nullptr;
};
#else

#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <exception>
#include <system_error>
#include <utility>

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

// The sanitizers follow a stack switch only through the C library's context functions.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define POD_FIBER_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define POD_FIBER_SANITIZED 1
#endif
#endif

#if defined(__APPLE__) && defined(__aarch64__) && !defined(POD_FIBER_SANITIZED)
#define POD_FIBER_ARM64 1
#elif defined(__linux__) && defined(__x86_64__) && !defined(POD_FIBER_SANITIZED)
#define POD_FIBER_X64 1
#endif

#ifndef POD_FIBER_ARM64
#include <ucontext.h>
#endif

#ifdef POD_FIBER_ARM64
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

#ifdef POD_FIBER_X64
namespace {

// Saves the registers a call preserves on the leaving stack, the SSE and x87 control words
// among them, and takes the same from the entered one. No system call: swapcontext makes one
// for the signal mask on every switch.
extern "C" void pod_fiber_switch(void** from, void* to) noexcept;
extern "C" void pod_fiber_start() noexcept;

asm(
    ".text\n"
    ".p2align 4\n"
    ".globl pod_fiber_switch\n"
    ".hidden pod_fiber_switch\n"
    ".type pod_fiber_switch, @function\n"
    "pod_fiber_switch:\n"
    "    pushq %rbp\n"
    "    pushq %rbx\n"
    "    pushq %r12\n"
    "    pushq %r13\n"
    "    pushq %r14\n"
    "    pushq %r15\n"
    "    subq $8, %rsp\n"
    "    stmxcsr (%rsp)\n"
    "    fnstcw 4(%rsp)\n"
    "    movq %rsp, (%rdi)\n"
    "    movq %rsi, %rsp\n"
    "    ldmxcsr (%rsp)\n"
    "    fldcw 4(%rsp)\n"
    "    addq $8, %rsp\n"
    "    popq %r15\n"
    "    popq %r14\n"
    "    popq %r13\n"
    "    popq %r12\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    ret\n"
    ".size pod_fiber_switch, .-pod_fiber_switch\n"
    ".p2align 4\n"
    ".globl pod_fiber_start\n"
    ".hidden pod_fiber_start\n"
    ".type pod_fiber_start, @function\n"
    "pod_fiber_start:\n"
    "    .cfi_startproc\n"
    "    .cfi_undefined rip\n"
    "    movq %r13, %rdi\n"
    "    callq *%r12\n"
    "    ud2\n"
    "    .cfi_endproc\n"
    ".size pod_fiber_start, .-pod_fiber_start\n"
);

// A thread with a shadow stack needs it switched together with the stack. The C library does.
bool shadowStackActive() noexcept {
    std::uint64_t pointer = 0;
    asm volatile("rdsspq %0" : "+r"(pointer)); // Leaves the register alone without a shadow stack.
    return pointer != 0;
}

} // namespace
#endif

namespace pod {

class Fiber::Platform {
public:
    Platform(Entry entry, void* argument, std::size_t stackBytes) : entry(entry), argument(argument) {
        const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        // One page below the stack stays inaccessible, so an overflow faults at once.
        mappedBytes = (stackBytes + page - 1) / page * page + page;
        int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_STACK
        flags |= MAP_STACK;
#endif
        // Pages are committed when first touched: an idle fiber costs address space only.
        mapping = mmap(nullptr, mappedBytes, PROT_READ | PROT_WRITE, flags, -1, 0);
        if (mapping == MAP_FAILED)
            throw std::system_error(errno, std::generic_category(), "allocate fiber stack");
        if (mprotect(mapping, page, PROT_NONE) == -1) {
            const auto error = errno;
            munmap(mapping, mappedBytes);
            throw std::system_error(error, std::generic_category(), "protect fiber stack");
        }
        stack = static_cast<std::byte*>(mapping) + page;
        stackSize = mappedBytes - page;

#if defined(POD_FIBER_ARM64)
        auto top = reinterpret_cast<std::uintptr_t>(stack) + stackSize;
        top &= ~std::uintptr_t{15};
        fiber.sp = top;
        fiber.x29 = 0;
        fiber.x30 = reinterpret_cast<std::uint64_t>(&pod_fiber_trampoline);
        fiber.x19 = reinterpret_cast<std::uint64_t>(this);
        fiber.x20 = reinterpret_cast<std::uint64_t>(&run);
#else
#if defined(POD_FIBER_X64)
        if (!shadowStackActive()) {
            // The frame pod_fiber_switch pops on the first resume. Two zero words above it end
            // the chain of frames, and leave the stack aligned for the call in pod_fiber_start.
            auto* top = reinterpret_cast<std::uint64_t*>(
                (reinterpret_cast<std::uintptr_t>(stack) + stackSize) & ~std::uintptr_t{15}) - 2;
            auto* frame = top - 8;
            frame[0] = 0x1f80 | std::uint64_t{0x037f} << 32; // MXCSR and x87 control word of a new thread
            frame[1] = 0;                                    // r15
            frame[2] = 0;                                    // r14
            frame[3] = reinterpret_cast<std::uint64_t>(this); // r13: the argument of run
            frame[4] = reinterpret_cast<std::uint64_t>(&run); // r12
            frame[5] = 0;                                    // rbx
            frame[6] = 0;                                    // rbp
            frame[7] = reinterpret_cast<std::uint64_t>(&pod_fiber_start);
            fiberStack = frame;
            switchesStack = true;
            return;
        }
#endif
        if (getcontext(&fiberContext) == -1) {
            const auto error = errno;
            munmap(mapping, mappedBytes);
            throw std::system_error(error, std::generic_category(), "get fiber context");
        }
        fiberContext.uc_stack.ss_sp = stack;
        fiberContext.uc_stack.ss_size = stackSize;
        fiberContext.uc_link = nullptr;
        makecontext(&fiberContext, &start, 0);
#endif
    }

    ~Platform() { munmap(mapping, mappedBytes); }
    Platform(const Platform&) = delete;
    Platform& operator=(const Platform&) = delete;

    void resume() noexcept {
        if (finished)
            std::terminate();
#if defined(POD_FIBER_ARM64)
        pod_swap_context(&caller, &fiber);
#else
#if defined(POD_FIBER_X64)
        if (switchesStack) {
            pod_fiber_switch(&callerStack, fiberStack);
            return;
        }
#endif
        // makecontext passes integers only. The entry function reads this on its first line,
        // before the fiber can have moved to another thread.
        starting = this;
        swap(callerContext, fiberContext);
#endif
    }

    void yield() noexcept {
#if defined(POD_FIBER_ARM64)
        pod_swap_context(&fiber, &caller);
#else
#if defined(POD_FIBER_X64)
        if (switchesStack) {
            pod_fiber_switch(&fiberStack, callerStack);
            return;
        }
#endif
        swap(fiberContext, callerContext);
#endif
    }

    std::size_t stackUsed() const noexcept {
        // The mapping starts as zeros and the stack grows down from its top.
        std::size_t untouched = 0;
        while (untouched < stackSize && stack[untouched] == std::byte{})
            ++untouched;
        return stackSize - untouched;
    }

private:
    static void run(Platform* self) noexcept {
        self->entry(self->argument);
        self->finished = true;
        self->yield();
        std::terminate();
    }

    const Entry entry;
    void* const argument;
    void* mapping = nullptr;
    std::size_t mappedBytes = 0;
    std::byte* stack = nullptr;
    std::size_t stackSize = 0;
    bool finished = false;
#if defined(POD_FIBER_ARM64)
    Arm64Context caller{}, fiber{};
#else
    static void start() noexcept { run(starting); }

    static void swap(ucontext_t& from, const ucontext_t& to) noexcept {
        if (swapcontext(&from, &to) == -1)
            std::terminate();
    }

    static inline thread_local Platform* starting = nullptr;
    ucontext_t callerContext{}, fiberContext{};
#if defined(POD_FIBER_X64)
    void* callerStack = nullptr;
    void* fiberStack = nullptr;
    bool switchesStack = false;
#endif
#endif
};
#endif

Fiber::Fiber(Entry entry, void* argument, std::size_t stackBytes)
    : platform(std::make_unique<Platform>(entry, argument, stackBytes)) {}

Fiber::~Fiber() = default;

void Fiber::resume() { platform->resume(); }
void Fiber::yield() noexcept { platform->yield(); }
#ifndef _WIN32
std::size_t Fiber::stackUsed() const noexcept { return platform->stackUsed(); }
#endif

} // namespace pod
