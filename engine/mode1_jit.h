#pragma once

#include "dsp56kEmu/types.h"

#include <array>
#include <cstdint>
#include <optional>

namespace dsp56k {
class DSP;
}

namespace pod {

class Mode1Jit {
public:
    using Word = dsp56k::TWord;
    static constexpr Word springLoopStart = 0x3eb;
    static constexpr Word dma0AddressRepeat = 0x48a;

    explicit Mode1Jit(dsp56k::DSP& dsp);
    ~Mode1Jit();
    Mode1Jit(const Mode1Jit&) = delete;
    Mode1Jit& operator=(const Mode1Jit&) = delete;

    unsigned cyclesAt(Word pc, std::optional<Word> loopLast = std::nullopt) const {
        if (pc >= blocks.size())
            return 0;
        const auto& block = blocks[pc];
        if (loopLast && pc <= *loopLast && block.end > *loopLast + 1)
            return 0;
        return block.cycles;
    }
    // True for a span whose only memory write is its first instruction. A DMA0
    // source sample falling inside it reads the same word whether it happens
    // after that instruction or after the whole span.
    bool allowsDmaSampleInside(Word pc) const { return pc < blocks.size() && blocks[pc].sampleOk; }
    Word execute(Word pc);
    auto counts() const {
        return std::array{executions, instructions, dspInstructions()};
    }

private:
    struct Block {
        Word end = 0, last = 0;
        unsigned decoded = 0, instructions = 0, cycles = 0;
        bool sampleOk = false;
    };

    std::uint64_t dspInstructions() const;
    void selectMode();

    dsp56k::DSP& dsp;
    std::array<Block, 0x494> blocks{};
    std::uint64_t firstInstruction, executions = 0, instructions = 0;
    // What the generated code that the DSP now holds was selected for; see selectMode().
    const void* modeEntries = nullptr;
    std::array<Word, 8> modeModifiers{};
    Word modeStatus = 0;
};

} // namespace pod
