#pragma once

#include "dsp56kEmu/dsp.h"
#include "dsp56kEmu/memory.h"
#include "dsp56kEmu/peripherals.h"

#include <array>

namespace pod {

[[noreturn]] void failMode1(const char* message, dsp56k::TWord detail);

class Mode1Board {
public:
    using Word = dsp56k::TWord;
    using Stereo = std::array<Word, 2>;

    Mode1Board();
    virtual ~Mode1Board() = default;

    Word spiReply() const;
    void transferWord(Word word);
    Stereo renderFrame(const Stereo& frame);

protected:
    static constexpr Word idle = 0x50, blockWait = 0x86;
    static constexpr Word hrne = 1 << dsp56k::SHI::HCSR_HRNE;
    static bool isShiWait(Word pc);

    void configureAudio();
    void resetUpload();
    void upload(Word word);
    Word programIdle = idle;
    void runSlot();
    virtual void runNestedSlot(Word wait);

    dsp56k::DefaultMemoryValidator validator;
    dsp56k::Memory memory{validator, 0x270000, 0x270000, 0x200000};
    dsp56k::Peripherals56362 peripherals;
    dsp56k::Peripherals56367 peripheralsY;
    dsp56k::DSP dsp{memory, &peripherals, &peripheralsY};
    dsp56k::SHI& shi = peripherals.getSHI();
    unsigned imagesLoaded = 0, runtimeWords = 0, blockWords = 0, reads = 0;
    bool rendering = false;
    unsigned slotInstructions = 0, nextSlot = 0;
    Stereo input{}, output{};

private:
    void exchange(Word word);

    Word uploadIndex = 0, uploadLength = 0;
    bool audioConfigured = false;
};

} // namespace pod
