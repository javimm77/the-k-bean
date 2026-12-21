#pragma once

#include "fixed_point.h"

#include <cstdlib>
#include <span>

namespace pod::native {

constexpr Sample smoothWord(Sample current, Sample target, Sample rate) {
    return current + ((Acc(target - current) * rate) >> 23);
}

struct InputBlend {
    Acc output;
    Sample peak, weight, meter;
    unsigned extraCycles;
};

inline InputBlend blendInput(Sample even, Sample odd, Sample release,
                             Sample previousPeak, Sample weight, Sample meter) {
    const Sample magnitude = std::abs(odd);
    const Acc peak = extended(magnitude) + (magnitude < previousPeak
                         ? multiply(release, previousPeak - magnitude) : 0);
    // Relative to the shortest P:$d8-$f2 path. P:$da adds three
    // clocks on attack, and the low-weight clamp can add one more.
    unsigned extra = magnitude >= previousPeak ? 3 : 0;
    if (peak >= extended(0x5a9df7))
        weight = one - 1;
    else if (peak < extended(0x2d6a86)) {
        extra += 14 + (weight < 0x1000);
        weight = std::max(0, weight - 0x1000);
    } else {
        extra += 2;
    }
    const Acc attenuated = extended(odd) >> 4;
    const Acc output = attenuated + multiply(weight, even) - multiply(weight, reg24(attenuated));
    return {output, reg24(peak), weight, reg24(std::max(std::abs(output), std::abs(extended(meter)))), extra};
}

struct CompressorFrame {
    Acc output;
    Sample envelope, gain;
    unsigned cycles;
};

// P:$119-$156. Keep the detector and target wide until the DSP transfers
// them to a 24-bit operand. Coefficients start at X:$106.
inline CompressorFrame compressInput(Acc input, Sample oldEnvelope, Sample oldGain,
                                     std::span<const std::uint32_t, 18> coefficients) {
    auto c = [&](unsigned address) { return s24(coefficients[address - 0x106]); };
    const Acc magnitude = std::abs(input);
    const Sample envelope = reg24(magnitude + multiply(c(0x106), oldEnvelope - reg24(magnitude)));
    const Acc detector = 8 * multiply(envelope, 0x478b1a);
    Acc target = extended(one - 1);
    unsigned cycles = 44;
    if (detector >= extended(c(0x107))) {
        const bool upper = detector >= extended(c(0x108));
        const unsigned address = upper ? 0x110 : 0x109;
        const Sample d = reg24(detector - extended(c(address)));
        auto power = [d](Sample count) {
            Sample word = d;
            for (Sample i = 0; i < count; ++i)
                word = reg24(multiply(word, word));
            return word;
        };
        const Sample level = reg24(detector);
        target = 2 * (multiply(c(address + 2), power(c(address + 1))) +
                      multiply(c(address + 4), power(c(address + 3))) -
                      multiply(c(address + 5), reg24(multiply(level, level))) + extended(c(address + 6)));
        cycles = (upper ? 78 : 74) + 2 * (c(address + 1) + c(address + 3));
    }
    const Sample gain = reg24(target + multiply(0x7881e9, oldGain - reg24(target)));
    const Sample scaled = reg24(multiply(gain, reg24(input)));
    return {32 * multiply(c(0x117), scaled), envelope, gain, cycles};
}

struct GateInput {
    Acc output;
    Sample envelope, gain;
};

inline GateInput gateInput(Acc input, Sample previousEnvelope, Sample previousGain,
                           Sample envelopeRetention, Sample sensitivity, Sample gainRetention, Sample bias) {
    const Sample detector = reg24(16 * std::abs(input));
    const Sample envelope = reg24(extended(detector) + multiply(envelopeRetention, previousEnvelope - detector));
    const Acc target = 16 * extended(reg24(256 * multiply(sensitivity, envelope)));
    const Acc peak = std::max(target, extended(previousGain));
    const Acc gain = target + multiply(gainRetention, reg24(peak) - reg24(target));
    return {multiply(reg24(input), reg24(gain + extended(bias))), envelope, reg24(gain)};
}

constexpr Acc gateOutput(Acc input, Sample gain, Sample previous) {
    return extended(previous) + multiply(reg24(8 * extended(gain)), reg24(input) - previous);
}

} // namespace pod::native
