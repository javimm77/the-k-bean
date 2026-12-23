#pragma once

#include "dsp56kEmu/debuggerinterface.h"
#include "dsp56kEmu/types.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace pod {

class Mode1Dma;
class TimelineHooks;

// The patched emulator finds a board's hooks through the debugger attached to its DSP. Every
// debugger attached in this build derives from this class. Nothing is thread-local, so a board
// can be driven from any thread.
class TimelineDebugger : public dsp56k::DebuggerInterface {
public:
    using dsp56k::DebuggerInterface::DebuggerInterface;
    static TimelineDebugger* of(dsp56k::DebuggerInterface* debugger) {
        return static_cast<TimelineDebugger*>(debugger);
    }

    const TimelineHooks* hooks = nullptr; // While the board's timeline executes.
    Mode1Dma* dma = nullptr;              // While the timed DMA model is enabled.
};

class TimelineHooks {
public:
    using Interrupt = std::function<void(dsp56k::TWord)>;
    // Return the last executed instruction, or zero to run the interpreter.
    using LoopBlock = std::function<dsp56k::TWord(dsp56k::TWord)>;

    // loopMask has a nonzero byte for each PC where loopBlock can do anything. The
    // interpreter skips the call (and its std::function dispatch) everywhere else.
    TimelineHooks(TimelineDebugger& debugger, Interrupt interrupt, LoopBlock loopBlock,
                  const std::uint8_t* loopMask = nullptr, std::size_t loopMaskSize = 0)
        : interrupt(std::move(interrupt)), loopBlock(std::move(loopBlock)),
          mask(loopMask), maskSize(loopMaskSize), debugger(debugger),
          previous(std::exchange(debugger.hooks, this)) {}
    bool wants(dsp56k::TWord pc) const { return pc < maskSize && mask[pc]; }
    ~TimelineHooks() { debugger.hooks = previous; }
    TimelineHooks(const TimelineHooks&) = delete;
    TimelineHooks& operator=(const TimelineHooks&) = delete;

    // The hooks of the DSP this debugger is attached to, if its timeline is executing.
    static const TimelineHooks* active(dsp56k::DebuggerInterface* debugger) {
        return debugger ? TimelineDebugger::of(debugger)->hooks : nullptr;
    }

    const Interrupt interrupt;
    const LoopBlock loopBlock;

private:
    const std::uint8_t* mask;
    std::size_t maskSize;
    TimelineDebugger& debugger;
    const TimelineHooks* previous;
};

} // namespace pod
