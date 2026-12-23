// Self-check for engine/fiber.h. Run it after porting the stack switch to another platform:
// the board depends on a fiber continuing on a thread other than the one that suspended it.

#include "fiber.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAILED: %s\n", what);
        ++failures;
    }
}

// Runs a callable as a fiber's entry function.
template <typename Body>
struct Task {
    explicit Task(Body body, std::size_t stackBytes = 256 * 1024)
        : body(std::move(body)), fiber(entry, this, stackBytes) {}
    static void entry(void* self) noexcept {
        auto& task = *static_cast<Task*>(self);
        task.body(task.fiber);
        task.done = true;
    }
    Body body;
    bool done = false;
    pod::Fiber fiber;
};

// Reads its own frames back while unwinding, so every level has to stay intact.
std::uint64_t descend(unsigned depth) {
    volatile std::uint64_t frame[64];
    for (unsigned index = 0; index < 64; ++index)
        frame[index] = depth * 64ull + index;
    std::uint64_t sum = depth ? descend(depth - 1) : 0;
    for (unsigned index = 0; index < 64; ++index)
        sum += frame[index];
    return sum;
}

// The C library declares pthread_self as a function of nothing, so a compiler may reuse its
// result across a yield. The volatile pointer makes every call a real one.
std::thread::id (*volatile currentThread)() = [] { return std::this_thread::get_id(); };

std::thread::id onOtherThread(pod::Fiber& fiber) {
    std::thread::id id;
    std::thread([&] {
        id = currentThread();
        fiber.resume();
    }).join();
    return id;
}

#ifdef _WIN32
void hostOwnership() {
    expect(!IsThreadAFiber(), "plain host thread at start");
    Task task([](pod::Fiber& self) {
        for (int i = 0; i < 2048; ++i)
            self.yield();
    });
    for (int i = 0; i < 1024; ++i) {
        task.fiber.resume();
        expect(!IsThreadAFiber(), "ordinary callback returns as a thread");
    }
    int cookie = 0;
    void* host = ConvertThreadToFiberEx(&cookie, FIBER_FLAG_FLOAT_SWITCH);
    expect(host != nullptr, "host conversion succeeds");
    if (!host)
        return;
    while (!task.done) {
        task.fiber.resume();
        expect(IsThreadAFiber() && GetCurrentFiber() == host && GetFiberData() == &cookie,
               "host retains its own fiber and data");
    }
    expect(ConvertFiberToThread() != 0, "host owns conversion at shutdown");
}
#endif

void ordering() {
    std::string log;
    Task task([&](pod::Fiber& self) {
        for (char step = 'a'; step <= 'c'; ++step) {
            log += step;
            self.yield();
        }
        log += 'z';
    });
    for (char step = '1'; !task.done; ++step) {
        log += step;
        task.fiber.resume();
    }
    expect(log == "1a2b3c4z", "resume and yield alternate, and the entry function's return ends the fiber");
}

void stackDepth() {
    constexpr unsigned depth = 400; // Well over 200 KiB of frames.
    std::uint64_t expected = 0, result = 0;
    for (std::uint64_t value = 0; value < (depth + 1) * 64ull; ++value)
        expected += value;
    Task task([&](pod::Fiber& self) {
        self.yield();
        result = descend(depth);
    }, 1024 * 1024);
    task.fiber.resume();
#ifndef _WIN32
    const auto before = task.fiber.stackUsed();
#endif
    task.fiber.resume();
    expect(task.done && result == expected, "deep frames stay intact on the fiber's stack");
#ifndef _WIN32
    expect(task.fiber.stackUsed() >= 200 * 1024 && task.fiber.stackUsed() <= 1024 * 1024 && before < 64 * 1024,
           "stackUsed reports the high-water mark");
#endif
}

void migration() {
    std::vector<std::thread::id> observed, resumers;
    std::uint64_t checksum = 0;
    Task task([&](pod::Fiber& self) {
        std::uint64_t local = 1; // Lives on the fiber's stack across every move.
        for (int step = 0; step < 6; ++step) {
            observed.push_back(currentThread());
            local = local * 31 + static_cast<std::uint64_t>(step);
            self.yield();
        }
        checksum = local;
    });
    for (int step = 0; step < 3; ++step) {
        resumers.push_back(currentThread());
        task.fiber.resume();
        resumers.push_back(onOtherThread(task.fiber));
    }
    task.fiber.resume();
    std::uint64_t expected = 1;
    for (int step = 0; step < 6; ++step)
        expected = expected * 31 + static_cast<std::uint64_t>(step);
    expect(task.done && checksum == expected, "locals survive a move to another thread");
    expect(observed == resumers && resumers[0] != resumers[1], "the fiber runs on whichever thread resumes it");
}

void exceptions() {
    std::string caught;
    Task task([&](pod::Fiber& self) {
        for (int round = 0; round < 3; ++round) {
            try {
                self.yield(); // Suspended inside the try block, possibly resumed elsewhere.
                throw std::runtime_error("round " + std::to_string(round));
            } catch (const std::runtime_error& error) {
                caught += error.what();
                caught += ';';
            }
        }
    });
    task.fiber.resume();
    onOtherThread(task.fiber);
    task.fiber.resume();
    try {
        throw std::logic_error("caller");
    } catch (const std::logic_error&) {
        onOtherThread(task.fiber); // The caller is handling an exception of its own meanwhile.
    }
    expect(task.done && caught == "round 0;round 1;round 2;", "exceptions unwind within the fiber");
}

void nesting() {
    // The board is a fiber that drives the emulator, another fiber.
    std::string log;
    Task inner([&](pod::Fiber& self) {
        for (char step = 'a'; step <= 'd'; ++step) {
            log += step;
            self.yield();
        }
    });
    Task outer([&](pod::Fiber& self) {
        while (!inner.done) {
            inner.fiber.resume();
            log += '|';
            self.yield();
        }
    });
    outer.fiber.resume();
    onOtherThread(outer.fiber);
    outer.fiber.resume();
    onOtherThread(outer.fiber);
    while (!outer.done)
        outer.fiber.resume();
    expect(log == "a|b|c|d||", "a fiber resumes another one, on any thread");
}

void manyFibers() {
    std::uint64_t sum = 0;
    for (std::uint64_t index = 0; index < 2000; ++index) {
        Task task([&](pod::Fiber& self) {
            sum += index;
            self.yield();
            sum += index;
        });
        task.fiber.resume();
        task.fiber.resume();
    }
    expect(sum == 2000ull * 1999, "stacks are released with their fibers");
}

#if defined(__x86_64__) || defined(_M_X64)
void floatingPointControl() {
    const auto original = _mm_getcsr();
    constexpr unsigned flushToZero = 0x8000, denormalsAreZero = 0x0040, controlBits = 0xffc0;
    _mm_setcsr(original | flushToZero | denormalsAreZero); // What an audio thread typically runs with.
    const auto callers = _mm_getcsr() & controlBits;
    Task task([&](pod::Fiber& self) {
        _mm_setcsr((_mm_getcsr() & ~0x6000u) | 0x2000); // Round down, on the fiber only.
        self.yield();
        _mm_setcsr(0x1f80);
    });
    task.fiber.resume();
    expect((_mm_getcsr() & controlBits) == callers, "a fiber leaves its caller's rounding and denormal modes alone");
    task.fiber.resume();
    expect(task.done && (_mm_getcsr() & controlBits) == callers, "also when it ends");
    _mm_setcsr(original);
}
#endif

} // namespace

int main() {
#ifdef _WIN32
    hostOwnership();
#endif
    ordering();
    stackDepth();
    migration();
    exceptions();
    nesting();
    manyFibers();
#if defined(__x86_64__) || defined(_M_X64)
    floatingPointControl();
#endif
    std::printf(failures ? "%d fiber checks failed\n" : "fiber checks passed\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
