#pragma once

#include <algorithm>
#include <cstdint>

// Marks a test that almost never holds, so the compiler branches around its code and keeps
// that code out of the usual path instead of computing both outcomes and selecting one.
#if defined(__has_builtin)
#if __has_builtin(__builtin_expect_with_probability)
#define POD_RARELY(condition) __builtin_expect_with_probability(static_cast<bool>(condition), false, 0.9999)
#endif
#endif
#ifndef POD_RARELY
#define POD_RARELY(condition) (condition)
#endif

using Sample = std::int32_t;
using Acc = std::int64_t;
inline constexpr Acc wordScale = 1ll << 24;
inline constexpr Sample one = 1 << 23;
inline constexpr std::uint32_t wordMask = 0xffffff;

// Sign-extend the low 24 bits.
constexpr Sample s24(std::uint32_t value) { return static_cast<Sample>(value << 8) >> 8; }

// The accumulator's upper word, saturated to 24 bits as the DSP's limiter does on a move.
// Few moves saturate, and those that do tend to do so sample after sample: one predictable
// test keeps the limiter out of the arithmetic that follows every other move. limited() gives
// the word as wide as the accumulator, for arithmetic that goes on there.
constexpr Acc limited(Acc a) {
    const Acc word = a >> 24;
    if (POD_RARELY(static_cast<std::uint64_t>(word + one) >= 2 * static_cast<std::uint64_t>(one)))
        return word < 0 ? -one : one - 1;
    return word;
}
constexpr Sample reg24(Acc a) { return static_cast<Sample>(limited(a)); }
constexpr Acc extended(Sample value) { return Acc(value) * wordScale; }
constexpr Acc multiply(Sample a, Sample b) { return Acc(a) * b * 2; }
