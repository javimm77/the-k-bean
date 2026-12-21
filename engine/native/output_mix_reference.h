#pragma once

#include "fixed_point.h"

#include <span>

namespace pod::native {

inline constexpr unsigned airBase = 0x212000, airLength = 1017, airSecondOffset = 339;

struct OutputMixFrame {
    Acc left = 0, right = 0;
    Sample firstTap = 0;
    bool operator==(const OutputMixFrame&) const = default;
};

constexpr Sample reverbMix(Sample dry, Sample wet, Sample dryGain, Sample wetGain) {
    return reg24(multiply(dryGain, dry) + multiply(wetGain, wet));
}

constexpr Sample ambienceFilter(Sample send, Sample previousState, Sample previousTap, Sample retention) {
    const Acc input = extended(send) + multiply(0x2ccccc, previousTap);
    return reg24(input + multiply(retention, previousState - reg24(input)));
}

constexpr Acc ambienceMix(Sample state, Sample firstTap, Sample secondTap, Sample gain) {
    const Sample firstSum = reg24(extended(state) + extended(firstTap));
    const Sample room = reg24(extended(firstSum) + extended(secondTap));
    return multiply(gain, room);
}

// P:$406-$436. The two DMA reads at P:$425/$42c share this packed ring.
inline OutputMixFrame mixOutput(std::span<std::uint32_t> x, std::span<Sample> y, std::span<Sample> ring) {
    const auto dryGain = s24(x[0xe9]), wetGain = s24(x[0xeb]);
    const auto left = reverbMix(y[0x2b5], y[0x2c1], dryGain, wetGain);
    const auto right = reverbMix(y[0x2b6], y[0x2c2], dryGain, wetGain);
    y[0x2c1] = left;
    y[0x2c2] = right;

    auto& state = y[0x296];
    auto& cursor = y[0x297];
    auto& secondTap = y[0x298];
    state = ambienceFilter(s24(x[0xdf]), state, secondTap, s24(x[0xd4]));
    ring[cursor] = state;
    x[0x15] = x[0xd6];  // P:$422 stages the ring length for both DMA helpers.
    const auto length = static_cast<Sample>(x[0x15]);
    if (++cursor == length)
        cursor = 0;
    const auto firstTap = ring[cursor];
    auto secondRead = cursor - static_cast<Sample>(x[0xd8]);
    if (secondRead < 0)
        secondRead += length;
    secondTap = ring[secondRead];
    const auto ambience = ambienceMix(state, firstTap, secondTap, s24(x[0xd9]));
    return {extended(left) + ambience, extended(right) + ambience, firstTap};
}

constexpr Sample masterOutput(Acc mixed, Sample master) {
    return reg24(4 * multiply(master, reg24(mixed)));
}

} // namespace pod::native
