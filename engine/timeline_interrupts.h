#pragma once

#include "dsp56kEmu/types.h"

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

    TimelineHooks(const dsp56k::DSP& core, Interrupt interrupt, LoopBlock loopBlock)
        : core(core), interrupt(std::move(interrupt)), loopBlock(std::move(loopBlock)),
          previous(std::exchange(active, this)) {}
    ~TimelineHooks() { active = previous; }
    TimelineHooks(const TimelineHooks&) = delete;
    TimelineHooks& operator=(const TimelineHooks&) = delete;

    const dsp56k::DSP& core;
    const Interrupt interrupt;
    const LoopBlock loopBlock;
    inline static thread_local const TimelineHooks* active = nullptr;

private:
    const TimelineHooks* previous;
};

} // namespace pod
