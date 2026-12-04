#include "mode1_board.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace pod {
using namespace dsp56k;

[[noreturn]] void failMode1(const char* message, TWord detail) {
    std::ostringstream error;
    error << message << " (" << std::hex << detail << ')';
    throw std::runtime_error(error.str());
}

Mode1Board::Mode1Board() {
    peripherals.setDeviceId(0x364);
    peripherals.getEsaiClock().setEnabled(false);
    for (TWord address = 0; address < 0x400; ++address)
        memory.set(MemArea_X, address, 1);
    for (TWord address = 0; address < 0x300; ++address)
        memory.set(MemArea_Y, address, 1);
}

bool Mode1Board::isShiWait(TWord pc) {
    constexpr std::array<TWord, 8> waits{0x5e, 0x63, 0x6a, 0x6f, 0x73, 0x7a, 0x7f, blockWait};
    return std::find(waits.begin(), waits.end(), pc) != waits.end();
}

TWord Mode1Board::spiReply() const {
    return imagesLoaded == 2 ? shi.peekTx() : 0;
}

void Mode1Board::transferWord(TWord word) {
    if (imagesLoaded < 2)
        upload(word);
    else
        exchange(word);
}

Mode1Board::Stereo Mode1Board::renderFrame(const Stereo& frame) {
    if (dsp.getPC().var != idle || nextSlot != 0)
        failMode1("DSP is busy at stereo frame", dsp.getPC().var);
    configureAudio();
    input = frame;
    runSlot();
    runSlot();
    return output;
}

void Mode1Board::runNestedSlot(TWord wait) {
    failMode1("Unexpected nested ESAI slot", wait);
}

void Mode1Board::resetUpload() {
    dsp.resetHW();
    imagesLoaded = 0;
    uploadIndex = uploadLength = 0;
    input = output = {};
}

void Mode1Board::upload(TWord word) {
    if (uploadIndex == 0) {
        if (imagesLoaded == 0 ? word != 10 : word != 1271 && word != 363 && word != 425)
            failMode1("Unexpected boot image length", word);
        uploadLength = word;
        if (imagesLoaded)
            programIdle = word == 363 ? 0xaf : word == 425 ? 0xb1 : idle;
    } else if (uploadIndex == 1) {
        if (word != 0)
            failMode1("Unexpected boot image destination", word);
    } else {
        dsp.memWriteP(uploadIndex - 2, word);
    }
    if (++uploadIndex != uploadLength + 2)
        return;

    // The on-chip ROM is outside the update. The fixture accepts its two
    // SPI uploads and supplies entry at the address from each header.
    dsp.setPC(0);
    const TWord end = imagesLoaded == 0 ? 0xff0000 : programIdle;
    for (unsigned i = 0; i < 3000 && dsp.getPC().var != end; ++i)
        dsp.execInterpreter();
    if (dsp.getPC().var != end)
        failMode1("DSP image did not reach its handoff", dsp.getPC().var);
    if (imagesLoaded == 0) {
        for (TWord address = 0; address < 0x400; ++address)
            if (memory.get(MemArea_X, address) != 0)
                failMode1("Bootstrap X memory clear failed", address);
        for (TWord address = 0; address < 0x300; ++address)
            if (memory.get(MemArea_Y, address) != 0)
                failMode1("Bootstrap Y memory clear failed", address);
    }
    ++imagesLoaded;
    uploadIndex = 0;
}

void Mode1Board::exchange(TWord word) {
    constexpr TWord receiveInterrupts = 3 << SHI::HCSR_HRIE0;
    ++runtimeWords;
    const bool inHandler = dsp.getPC().var != idle;
    const TWord control = shi.read(SHI::HCSR) & 0x3fff;
    if (inHandler) {
        // On the board HRNE is serviced by the active handler. Avoid
        // enqueuing new IRQ edges for the words it will poll and consume.
        shi.write(SHI::HCSR, control & ~receiveInterrupts);
    } else if (word == 8) {
        ++reads;
    }
    shi.exchange(word);
    for (unsigned i = 0; i < 256; ++i) {
        dsp.execInterpreter();
        const auto pc = dsp.getPC().var;
        if (!(shi.read(SHI::HCSR) & hrne) && (pc == idle || isShiWait(pc))) {
            if (inHandler)
                shi.write(SHI::HCSR, control);
            return;
        }
    }
    failMode1("DSP SHI handler did not reach a word boundary", dsp.getPC().var);
}

void Mode1Board::configureAudio() {
    if (audioConfigured)
        return;
    auto& esai = peripherals.getEsai();
    esai.setReadRxCallback([this](uint64_t&, Audio::RxFrame& frame) {
        frame.resize(2);
        frame[0][0] = input[0];
        frame[1][0] = input[1];
    });
    esai.setWriteTxCallback([this](uint64_t&, const Audio::TxFrame& frame) {
        if (frame.size() != 2)
            failMode1("Expected two codec slots", static_cast<TWord>(frame.size()));
        output = {frame[0][0], frame[1][0]};
    });
    audioConfigured = true;
}

void Mode1Board::runSlot() {
    const TWord resume = dsp.getPC().var;
    auto& esai = peripherals.getEsai();
    rendering = true;
    esai.execTX();
    esai.execRX();
    slotInstructions = 0;
    if (resume == idle) {
        do {
            dsp.execInterpreter();
        } while (dsp.getPC().var != idle || dsp.hasPendingInterrupt(0x30, 0x34));
    } else {
        runNestedSlot(resume);
    }
    rendering = false;
    if (memory.get(MemArea_X, nextSlot) != input[nextSlot])
        failMode1("DSP did not store the codec input slot", nextSlot);
    nextSlot ^= 1;
}

} // namespace pod
