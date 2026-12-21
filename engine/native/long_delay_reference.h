#pragma once

#include "fixed_point.h"

#include <span>
#include <vector>

namespace pod::native {

struct LongDelayFrame {
    Acc left = 0, right = 0;
    bool operator==(const LongDelayFrame&) const = default;
};

class LongDelay {
public:
    static constexpr unsigned primaryBase = 0x21b600, secondaryBase = 0x219e00;
    static constexpr int primaryLength = 0x18000, secondaryLength = 0x800;
    static constexpr unsigned maximumTapOffset = 98437;

    std::span<Sample> primary() { return std::span{ring}.subspan(secondaryLength); }
    std::span<Sample> secondary() { return std::span{ring}.first(secondaryLength); }
    std::span<const Sample> primary() const { return std::span{ring}.subspan(secondaryLength); }
    std::span<const Sample> secondary() const { return std::span{ring}.first(secondaryLength); }

    LongDelayFrame render(std::span<const std::uint32_t> x, std::span<Sample> y, Acc input) {
        const auto dry = s24(x[0xed]);
        const auto wet = s24(x[0xef]);
        y[0x29a] = reg24(input);
        const auto write = reg24(input + multiply(s24(x[0xda]), y[0x29b]));
        auto& cursor = y[0x299];
        primary()[cursor] = write;
        if (++cursor == primaryLength)
            cursor = 0;
        auto read = cursor - static_cast<int>(x[0xdc]);
        if (read < 0)
            read += primaryLength;
        // P:$488/$489 add the length once. Maximum Tap can still read
        // before the primary base, in the end of the secondary ring.
        const auto echo = ring[secondaryLength + read];
        y[0x29b] = echo;

        const auto left = reg24(multiply(dry, y[0x2b5]) + 2 * multiply(wet, echo));
        y[0x2c4] = reg24(multiply(dry, y[0x2b6]));

        auto& stereoCursor = y[0x2b9];
        secondary()[stereoCursor] = echo;
        if (++stereoCursor == secondaryLength)
            stereoCursor = 0;
        const auto stereoEcho = secondary()[(stereoCursor - x[0x12b]) & (secondaryLength - 1)];
        y[0x2ba] = stereoEcho;

        const auto right = extended(y[0x2c4]) + 2 * multiply(wet, x[0xc] & 0x4000 ? stereoEcho : echo);
        y[0x2b5] = left;
        y[0x2b6] = reg24(right);
        return {extended(left), right};
    }

private:
    // Both firmware regions are contiguous, in the same order as in packed SRAM.
    static_assert(secondaryBase + 3 * secondaryLength == primaryBase);
    std::vector<Sample> ring = std::vector<Sample>(secondaryLength + primaryLength);
};

} // namespace pod::native
