#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace juce { class File; }

namespace pod {

struct Firmware {
    using Bytes = std::vector<std::uint8_t>;

    static constexpr std::array dspNames{"dsp-bootstrap.bin", "dsp-mode-1.bin", "dsp-mode-2.bin", "dsp-mode-3.bin"};
    Bytes sysex, image, arm;
    std::array<Bytes, dspNames.size()> dsp;

    static Firmware read(const juce::File& file);
};

} // namespace pod
