#pragma once

#include "controller_dsp.h"
#include "mode1_board.h"
#include "mode1_dma.h"
#include "mode1_timeline.h"
#include "timeline_interrupts.h"

#include <cstdint>
#include <vector>

namespace pod {

class HeadlessDsp final : public Mode1Board, public ControllerDsp {
public:
    HeadlessDsp();
    ~HeadlessDsp() override;

    std::uint8_t transferByte(std::uint8_t byte) override;
    void resetBeforeAudio();
    Word readX(Word address) override;
    void verifyBoot(bool factoryStartup) override;
    void runTimeline(Mode1Timeline::ReadEvent readEvent, Mode1Timeline::Respond respond,
                     bool collectTrace, bool useJit, bool profileDma, Dma5Mode dma5Mode, bool coldStart);
    const Mode1Timeline& timeline() const { return *activeTimeline; }
    // The hooks the emulator calls while this board's timeline executes.
    const TimelineHooks*& timelineHooks() { return debugger.hooks; }

private:
    void receiveWord(Word word);
    void onInstruction(Word pc);

    class Debugger final : public TimelineDebugger {
    public:
        explicit Debugger(HeadlessDsp& board);
        void onExec(Word pc) override;
        void onMemoryRead(dsp56k::EMemArea area, Word address) override;
        void onMemoryWrite(dsp56k::EMemArea area, Word address, Word value) override;

    private:
        HeadlessDsp& board;
    };

    Debugger debugger{*this};
    Mode1Timeline* activeTimeline = nullptr;
    bool observeDmaMemory = false;
    Word incoming = 0, reply = 0;
    unsigned byteIndex = 0;
    std::vector<Word> block;
    std::size_t nextDataWord = 0;
};

} // namespace pod
