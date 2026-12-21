#pragma once

#include <algorithm>
#include <cstdint>

using Sample = std::int32_t;
using Acc = std::int64_t;
inline constexpr Acc wordScale = 1ll << 24;
inline constexpr Sample one = 1 << 23;
inline constexpr std::uint32_t wordMask = 0xffffff;

constexpr Sample s24(std::uint32_t value) {
    const auto word = static_cast<Sample>(value & wordMask);
    return word < one ? word : word - 2 * one;
}

constexpr Sample reg24(Acc a) { return std::clamp<Acc>(a >> 24, -one, one - 1); }
constexpr Acc extended(Sample value) { return Acc(value) * wordScale; }
constexpr Acc multiply(Sample a, Sample b) { return Acc(a) * b * 2; }
