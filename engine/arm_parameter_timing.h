#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>

namespace pod {

inline unsigned divisionTicks(std::uint32_t dividend, std::uint32_t divisor, bool signedEntry = false) {
    // ARM 0x8001a244 / 0x8001a254 selects a starting quotient bit, then
    // processes eight more bits for each remaining byte of the quotient.
    const unsigned signedPrologue = signedEntry ? 3 : 0;
    if (!divisor)
        return 8 + signedPrologue;
    unsigned fullBytes = 0;
    for (const unsigned shift : {16, 8}) {
        if (divisor <= dividend >> shift) {
            divisor <<= shift;
            fullBytes += shift / 8;
        }
    }
    const auto bits = std::max<unsigned>(std::bit_width(dividend / divisor), 1);
    const auto search = 2 * std::min(bits, 7u);
    const auto digit = 3 * bits - (bits > 1 && bits < 8);
    return 20 + signedPrologue + search + digit + 27 * fullBytes;
}

struct ArmInterpolation {
    int value;
    unsigned ticks;
};

template<class Knot>
ArmInterpolation armInterpolate(unsigned position, unsigned step, unsigned segments, Knot knot) {
    // Timing of 0x8001214c after converting the knots to words.
    if (!position)
        return {knot(0), 16};
    if (position >= segments * step - 1)
        return {knot(segments), 20};
    const auto segment = position / step;
    const auto fraction = static_cast<int>(position % step);
    const auto interval = static_cast<int>(step);
    const auto left = knot(segment);
    const auto base = 47 + divisionTicks(segments * step, segments) + 2 * divisionTicks(position, step);
    if (!fraction)
        return {left, base + 2};
    const auto right = knot(segment + 1);
    const bool descending = left > right;
    const auto distance = descending ? left - right : right - left;
    const auto offset = descending ? interval - fraction : fraction;
    const auto ticks = base + 6 + (descending ? 4 : 0) + divisionTicks(distance * offset, step);
    const auto sum = left * (interval - fraction) + right * fraction;
    return {(sum - (sum < 0 ? interval - 1 : 0)) / interval, ticks};
}

} // namespace pod
