#pragma once

#include "dsp56kEmu/types.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace dsp56k {
class DSP;
}

namespace pod {

class TimelineHooks {
public:
    using Interrupt = std::function<void(dsp56k::TWord)>;
    // Return the last executed instruction, or zero to run the interpreter.
    using LoopBlock = std::function<dsp56k::TWord(dsp56k::TWord)>;

    // loopMask has a nonzero byte for each PC where loopBlock can do anything. The
    // interpreter skips the call (and its std::function dispatch) everywhere else.
    TimelineHooks(const dsp56k::DSP& core, Interrupt interrupt, LoopBlock loopBlock,
                  const std::uint8_t* loopMask = nullptr, std::size_t loopMaskSize = 0)
        : core(core), interrupt(std::move(interrupt)), loopBlock(std::move(loopBlock)),
          mask(loopMask), maskSize(loopMaskSize), previous(std::exchange(active, this)) {}
    bool wants(dsp56k::TWord pc) const { return pc < maskSize && mask[pc]; }
    ~TimelineHooks() { active = previous; }
    TimelineHooks(const TimelineHooks&) = delete;
    TimelineHooks& operator=(const TimelineHooks&) = delete;

    const dsp56k::DSP& core;
    const Interrupt interrupt;
    const LoopBlock loopBlock;
    inline static thread_local const TimelineHooks* active = nullptr;

private:
    const std::uint8_t* mask;
    std::size_t maskSize;
    const TimelineHooks* previous;
};

} // namespace pod
