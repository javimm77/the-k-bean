#pragma once

#include "fixed_point.h"

#include <array>
#include <cstdlib>
#include <span>

namespace pod::native {

inline constexpr Sample modulationHalf = 0x3fffff;

struct Oscillator {
    Sample phase, first, second;
};

inline Sample waveform(Sample phase, bool curved) {
    const Acc triangle = extended(2 * (std::abs(phase) - modulationHalf));
    const auto word = reg24(triangle);
    return curved ? reg24(2 * extended(word) - multiply(word, reg24(std::abs(triangle)))) : word;
}

inline Oscillator oscillator(Sample previous, Sample rate, bool curved) {
    const auto next = previous + rate;
    const auto phase = s24(next);
    return {phase, waveform(next, curved), waveform(s24(phase + modulationHalf), curved)};
}

constexpr Acc modulationOffset(Acc wave, Sample depth, Sample base) {
    return extended(base) + multiply(depth, reg24((wave >> 1) + extended(modulationHalf)));
}

constexpr Acc interpolateModulation(Sample newer, Sample older, Sample delay) {
    const auto fraction = (delay & 0x1fff) * 1024;
    return extended(newer) + multiply(fraction, reg24(extended(older - newer)));
}

constexpr Acc tremoloProduct(Sample input, Acc control) {
    const auto gain = reg24((extended(reg24(32 * control)) >> 1) + extended(modulationHalf));
    return multiply(input, gain);
}

inline std::array<Sample, 2> rotaryGains(Sample first, Sample second, bool stereo) {
    const auto shared = reg24(extended(one - 1) + multiply(first, second));
    const auto difference = reg24(extended(std::abs(second) - reg24(extended(std::abs(first)))) >> 2);
    const auto common = multiply(shared, difference);
    const auto side = reg24(multiply(shared, 0x4ccccc));
    const auto left = reg24(common + extended(side));
    return {left, stereo ? reg24(extended(reg24(common) - side)) : left};
}

struct RotarySplit {
    Sample firstState, secondState, low, high;
};

constexpr RotarySplit rotarySplit(Acc input, Sample s0, Sample s1, Sample k0, Sample k1, Sample k2, Sample k3) {
    const auto dry = reg24(input);
    const auto a0 = input + multiply(k0, s0 - dry);
    const auto first = reg24(a0);
    const auto a1 = a0 + multiply(k1, s1 - first);
    return {first, reg24(a1), reg24(multiply(k2, reg24(a1 + extended(first)))),
            reg24(multiply(k3, reg24(extended(dry - first))))};
}

constexpr std::array<Acc, 2> rotaryMix(Sample low, Sample high, Sample wet, Sample gainLeft, Sample gainRight) {
    const auto mixedHigh = reg24(2 * extended(high + wet));
    return {2 * extended(low) + multiply(gainLeft, mixedHigh),
            extended(reg24(2 * extended(low))) + multiply(gainRight, mixedHigh)};
}

struct FilterOutput {
    Acc output, input;
};

inline FilterOutput modulationFilter(Acc control, Sample dry, Sample previous, Sample feedback,
                                     std::span<Sample, 9> history) {
    const auto coefficient = reg24(control - extended(one));
    const auto input = extended(dry) + multiply(feedback, previous);
    auto old = history[0];
    auto stage = input;
    history[0] = reg24(input);
    for (auto& state : history.subspan<1>()) {
        stage = extended(old) + multiply(coefficient, reg24(stage) - state);
        old = state;
        state = reg24(stage);
    }
    return {stage, input};
}

struct ShortModulationFrame {
    Acc filterControl = 0, send = 0;
    Sample left = 0, right = 0;
    bool operator==(const ShortModulationFrame&) const = default;
};

class ShortModulation {
public:
    static constexpr unsigned ringLength = 0x800;
    // Sample arrays represent the words at base + 3 * index in packed SRAM.
    std::array<Sample, ringLength> modulationRing{}, stereoRing{};

    ShortModulationFrame render(std::span<std::uint32_t> x, std::span<Sample> y, Acc input) {
        const auto word = [&](unsigned address) { return s24(x[address]); };
        const auto features = x[0xc];
        const bool rotary = features & 0x400;
        auto dry = reg24(input);
        if (rotary) {
            const auto split = rotarySplit(input, y[0x2af], y[0x2b0],
                                          word(0x123), word(0x124), word(0x125), word(0x126));
            y[0x2af] = split.firstState;
            y[0x2b0] = split.secondState;
            y[0x2b1] = dry;
            y[0x2b2] = split.low;
            dry = split.high;
        }
        y[0x29d] = dry;

        const auto wave = oscillator(y[0x29c], word(0x100), features & 0x200);
        y[0x29c] = wave.phase;
        y[0x2aa] = wave.first;
        y[0x2a9] = wave.second;
        const auto motion = rotary ? 2 * multiply(reg24(-extended(wave.second)), wave.first) : extended(wave.second);
        auto control = modulationOffset(motion, word(0x101), word(0x102));
        unsigned filterFeedback = 0x105;
        if (features & 0x20) {
            control = tremoloProduct(dry, control);
            y[0x29e] = reg24(control);
            filterFeedback = 0x108;
        }
        if (features & 0x40) {
            const auto delay = reg24(control);
            x[0x103] = delay & wordMask;
            const auto cursor = x[0x104];
            const auto newer = (cursor - (delay >> 13)) & 0x1ffu;
            auto wet = reg24(interpolateModulation(word(0x200 + newer), word(0x200 + ((newer - 1) & 0x1ff)), delay));
            if (!rotary) {
                wet = y[0x2c0] = exchange(modulationRing, y[0x2bf], x[0xde], wet);
            }
            y[0x29e] = wet;
            control = extended(dry) + multiply(word(0x105), wet);
            x[cursor] = reg24(control) & wordMask;
            x[0x104] = 0x200 + ((cursor + 1) & 0x1ff);
            filterFeedback = 0x106;
        }
        if (features & 0x8000) {
            const auto result = modulationFilter(control, dry, y[0x29f], word(filterFeedback), y.subspan<0x2a0, 9>());
            y[0x29e] = y[0x29f] = reg24(result.output);
        }

        Acc send;
        if (rotary) {
            const auto [left, right] = rotaryMix(y[0x2b2], dry, y[0x29e], y[0x2b3], y[0x2b4]);
            y[0x2b5] = reg24(left);
            y[0x2b6] = reg24(right);
            send = left + right;
        } else {
            const auto left = reg24(multiply(word(0xf1), dry) + multiply(word(0xf3), y[0x29e]));
            y[0x2b5] = left;
            y[0x2b8] = exchange(stereoRing, y[0x2b7], x[0x129], left);
            y[0x2b6] = features & 0x800 ? y[0x2b8] : left;
            send = extended(left);
        }
        return {control, send, y[0x2b5], y[0x2b6]};
    }

private:
    static Sample exchange(std::array<Sample, ringLength>& ring, Sample& cursor, unsigned offset, Sample input) {
        ring[cursor] = input;
        cursor = (cursor + 1) & (ringLength - 1);
        return ring[(cursor - offset) & (ringLength - 1)];
    }
};

} // namespace pod::native
