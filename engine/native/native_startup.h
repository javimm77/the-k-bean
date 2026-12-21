#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace pod::native {

// The shared bootstrap (P:$4/$7) and Mode 1 (P:$4c8-$4cc) clear the same
// internal memories. Only these six nonzero data words survive P:$494-$4f5.
inline void initializeMode1(std::span<std::uint32_t, 0x400> x, std::span<std::int32_t, 0x300> y) {
    std::ranges::fill(x, 0);
    std::ranges::fill(y, 0);
    x[0x104] = 0x200;    // P:$4d4
    x[0x0d] = 0x7ef980;  // P:$4d8
    x[0x48] = 0x180;     // P:$4db
    x[0x4e] = 0x100;     // P:$4df
    x[0x127] = 0x180;    // P:$4e7
    x[0x0b] = 0x1800;    // P:$4eb
}

} // namespace pod::native
