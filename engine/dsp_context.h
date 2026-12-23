#pragma once

#include "headless_dsp.h"

#include <chrono>
#include <exception>
#include <memory>
#include <span>

namespace pod {

class TimelineHooks;

// Preserves the interpreter stack when the DSP waits inside the SHI DO loop.
// One thread at a time drives this object. A Windows caller must stay on its original fiber.
class DspContext {
public:
    DspContext(HeadlessDsp& dsp, bool collectTrace, bool useJit, bool profileDma, Dma5Mode dma5Mode,
               bool coldStart);
    ~DspContext();

    DspContext(const DspContext&) = delete;
    DspContext& operator=(const DspContext&) = delete;

    Mode1Timeline::Reply send(Mode1Timeline::Event event);
    // The board can submit consecutive events when the ARM has no work between them.
    void send(std::span<const Mode1Timeline::Event> events, std::span<Mode1Timeline::Reply> replies);
    void finish();
    void profile(bool enable) { profiling = enable; }
    std::uint64_t lastDspNs() const { return dspNs; }
    std::uint64_t dmaTransferNs() const { return dsp.timeline().dmaTransferNs(); }
    Mode1Timeline::Profile dspProfile() const { return dsp.timeline().executionProfile(); }

private:
    class Platform;

    void resume() noexcept;
    void run() noexcept;

    HeadlessDsp& dsp;
    const bool collectTrace, useJit, profileDma;
    const Dma5Mode dma5Mode;
    const bool coldStart;
    std::unique_ptr<Platform> platform;
    const TimelineHooks* timelineHooks = nullptr;
    std::span<const Mode1Timeline::Event> pendingEvents;
    std::span<Mode1Timeline::Reply> pendingReplies;
    std::exception_ptr error;
    bool profiling = false;
    std::chrono::steady_clock::time_point dspStart{};
    std::uint64_t dspNs = 0;
    bool started = false, finished = false;
};

} // namespace pod
