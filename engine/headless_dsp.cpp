#include "headless_dsp.h"

#include <utility>

namespace pod {
using namespace dsp56k;

HeadlessDsp::Debugger::Debugger(HeadlessDsp& board)
    : DebuggerInterface(board.dsp), board(board) {}

void HeadlessDsp::Debugger::onExec(Word pc) {
    board.onInstruction(pc);
}

void HeadlessDsp::Debugger::onMemoryRead(EMemArea area, Word address) {
    if (board.observeDmaMemory && Mode1Dma::watchesMemory(area, address))
        board.activeTimeline->observeDmaMemory(address, std::nullopt);
}

void HeadlessDsp::Debugger::onMemoryWrite(EMemArea area, Word address, Word value) {
    if (board.observeDmaMemory && Mode1Dma::watchesMemory(area, address))
        board.activeTimeline->observeDmaMemory(address, value);
    if (board.activeTimeline && board.activeTimeline->collectsTrace() && area == MemArea_X)
        board.activeTimeline->onXWrite(board.dsp.getCurrentInstructionPC(), address, value);
}

HeadlessDsp::HeadlessDsp() { dsp.setDebugger(&debugger); }
HeadlessDsp::~HeadlessDsp() { dsp.setDebugger(nullptr); }

void HeadlessDsp::resetBeforeAudio() {
    if (activeTimeline || rendering || byteIndex || imagesLoaded)
        failMode1("Cold DSP reset requires an unused byte transport", dsp.getPC().var);
    resetUpload();
}

std::uint8_t HeadlessDsp::transferByte(std::uint8_t byte) {
    if (byteIndex == 0)
        reply = block.empty() ? spiReply() : 0;
    const auto response = static_cast<std::uint8_t>(reply >> (16 - 8 * byteIndex));
    incoming = (incoming << 8) | byte;
    if (++byteIndex == 3) {
        const Word word = incoming;
        incoming = 0;
        byteIndex = 0;
        receiveWord(word);
    }
    return response;
}

void HeadlessDsp::receiveWord(Word word) {
    if (block.empty()) {
        const bool writesBlock = !(word & 1) && (word & 4);
        if (imagesLoaded == 2 && dsp.getPC().var == idle && writesBlock)
            block.push_back(word);
        else
            transferWord(word);
        return;
    }

    block.push_back(word);
    if (block.size() == 2 && word == 0)
        failMode1("Zero-length SHI block", word);
    if (block.size() != block[1] + 3)
        return;

    // The interpreter enters the entire DO loop at P:$84 in one call. Feed
    // its payload at the original polling instruction once the ARM has sent
    // the block. P:$53/$7d/$82/$89 put zero in HTX for these continuations.
    nextDataWord = 3;
    for (unsigned header = 0; header < 3; ++header) {
        if (header && spiReply() != 0)
            failMode1("Nonzero SHI block header reply", spiReply());
        transferWord(block[header]);
    }
    if (nextDataWord != block.size() || dsp.getPC().var != idle)
        failMode1("Incomplete DSP SHI block", dsp.getPC().var);
    block.clear();
}

void HeadlessDsp::onInstruction(Word pc) {
    if (activeTimeline) {
        activeTimeline->onExec(pc);
        return;
    }
    if (pc == blockWait && !(shi.read(SHI::HCSR) & hrne)) {
        if (nextDataWord < 3 || nextDataWord >= block.size() || spiReply() != 0)
            failMode1("Unexpected DSP SHI block continuation", pc);
        shi.exchange(block[nextDataWord++]);
        ++runtimeWords;
        ++blockWords;
    }
    if (rendering) {
        if (++slotInstructions > 8000)
            failMode1("ESAI handler exceeded its instruction limit", pc);
        peripherals.getDMA().exec();
    }
}

void HeadlessDsp::runTimeline(Mode1Timeline::ReadEvent readEvent, Mode1Timeline::Respond respond,
                              bool collectTrace, bool useJit, bool profileDma, Dma5Mode dma5Mode, bool coldStart) {
    configureAudio();
    Mode1Dma dma{peripherals, profileDma, dma5Mode, collectTrace};
    Mode1Timeline runtime{dsp, peripherals, dma, input, output, collectTrace, useJit, profileDma,
                          [this] { resetUpload(); }, [this](Word word) {
                              upload(word);
                              return imagesLoaded == 2 ? programIdle : 0;
                          }};
    activeTimeline = &runtime;
    observeDmaMemory = dma5Mode != Dma5Mode::PerWord;
    runtime.run(std::move(readEvent), std::move(respond), coldStart);
    observeDmaMemory = false;
    activeTimeline = nullptr;
}

HeadlessDsp::Word HeadlessDsp::readX(Word address) {
    return memory.get(MemArea_X, address);
}

void HeadlessDsp::verifyBoot(bool factoryStartup) {
    // The timeline owns SHI traffic and may have an ESAI interrupt in flight.
    const bool incompleteByteTransport = !activeTimeline && (!runtimeWords ||
        (factoryStartup && (runtimeWords != 788 || blockWords != 161 || reads != 3)) ||
        dsp.getPC().var != idle || byteIndex != 0 || !block.empty());
    if (imagesLoaded != 2 || incompleteByteTransport)
        failMode1("Unexpected mode-1 startup state", dsp.getPC().var);
}

} // namespace pod
