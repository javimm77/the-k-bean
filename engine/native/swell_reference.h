#pragma once

#include "fixed_point.h"

#include <cstdlib>
#include <span>

namespace pod::native {

inline Acc swellSample(std::span<std::uint32_t> x, Sample detector, Acc input) {
    x[0x119] = reg24(input) & wordMask;
    auto peak = std::max(s24(x[0x11a]), std::abs(detector));
    const auto count = s24(x[0x11b]) - 1;
    if (count <= 0) {
        x[0x11b] = 1527;
        x[0x11c] = x[0x11d];
        x[0x11d] = reg24(extended(peak));
        peak = 256;
    } else {
        x[0x11b] = count;
    }
    x[0x11a] = reg24(extended(peak));

    const auto previousGain = s24(x[0x11f]);
    if (s24(x[0x120]) > 0) {
        if (peak >= std::abs(s24(x[0x11c]) + s24(x[0x11d]))) {
            x[0x120] = 0;
            x[0x121] = 0x6c28f5;
            x[0x11e] = 0;
        }
    } else if (previousGain <= 0) {
        x[0x120] = one - 1;
        x[0x121] = x[0x122];
        x[0x11e] = 86;
    }

    const auto gain = reg24(extended(s24(x[0x11e])) + multiply(previousGain, s24(x[0x120])) +
                            multiply(previousGain, s24(x[0x121])));
    x[0x11f] = gain & wordMask;
    const auto write = x[0x127];
    x[write] = x[0x119];
    const auto read = (write & ~0x7fu) | ((write + 1) & 0x7fu);
    x[0x127] = read;
    return multiply(s24(x[read]), gain);
}

} // namespace pod::native
