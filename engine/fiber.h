#pragma once

#include <cstddef>
#include <memory>

namespace pod {

// A second call stack for code that waits in the middle of a call. The entry function starts
// at the first resume and hands control back at each yield.
//
// One thread resumes a fiber at a time, and a suspended fiber may continue on any thread. Code
// that runs on a fiber therefore keeps no thread-local address and no handled exception across
// a yield. It must not depend on the floating-point control state either. The Linux x86-64 switch
// gives the fiber its own, which starts with the defaults of a new thread. The macOS arm64 switch
// leaves the resuming thread's in place, and the fallback does what the C library does.
class Fiber {
public:
    using Entry = void (*)(void*) noexcept;

    Fiber(Entry entry, void* argument, std::size_t stackBytes);
    ~Fiber();
    Fiber(const Fiber&) = delete;
    Fiber& operator=(const Fiber&) = delete;

    // Run the fiber until it yields or its entry function returns. A fiber whose entry
    // function has returned cannot be resumed. Windows can throw a system_error
    // before entering the fiber if it cannot convert the caller.
    void resume();
    // Called on the fiber. Returns to the latest resume.
    void yield() noexcept;
#ifndef _WIN32
    // The most stack the fiber has used so far, to size it. Walks the stack: not for hot paths.
    std::size_t stackUsed() const noexcept;
#endif

private:
    class Platform;
    std::unique_ptr<Platform> platform;
};

} // namespace pod
