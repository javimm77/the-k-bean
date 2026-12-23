#pragma once

#include "fixed_point.h"

#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace pod::native {

struct ReverbFrame {
    Acc a = 0, b = 0;
    Sample left = 0, right = 0, airSend = 0, tankInput = 0;
    bool operator==(const ReverbFrame&) const = default;
};

class Reverb {
public:
    static constexpr unsigned packedBase = 0x200000;
    static constexpr unsigned packedLength = (0x216e00 - packedBase) / 3;

    std::span<const Sample> words() const { return packed; }
    std::span<Sample> words(unsigned base, unsigned count) {
        return std::span{packed}.subspan((base - packedBase) / 3, count);
    }

    // `decoded`, when given, holds the signed value of each word of x that this code only reads.
    ReverbFrame render(std::span<std::uint32_t> x, std::span<Sample> y, Acc input, Sample* lastSend = nullptr,
                       std::span<const Sample> decoded = {}) {
        inputAndTank(x, y, input, decoded);
        auto [a, b] = sumRoom(y);
        if (x[0xc] & 0x10)
            std::tie(a, b) = spring(x, y, lastSend);
        return {a, b, y[0x2c1], y[0x2c2], s24(x[0xdf]), s24(x[0xc7])};
    }

private:
    // P:$395-$3c5. Spring uses the same input and the first tank line.
    void inputAndTank(std::span<std::uint32_t> x, std::span<Sample> y, Acc input, std::span<const Sample> decoded) {
        const auto word = [&](unsigned address) { return decoded.empty() ? s24(x[address]) : decoded[address]; };
        const auto dry = reg24(input);
        x[0x97] = dry & wordMask;
        y[0x1ec] = dry;

        const auto tap = y[0x208];
        const auto low = extended(tap) + multiply(word(0x98), y[0x1ed] - tap);
        y[0x1ed] = reg24(low);
        const auto high = extended(tap) - low;
        auto diffused = high + multiply(word(0x99), y[0x1ee] - reg24(high));
        y[0x1ee] = reg24(diffused);

        const auto density = word(0x9a);
        for (unsigned line = 0; line < 3; ++line) {
            const auto address = 0x9b + 2 * line;
            const auto previous = y[0x205 + line];
            const auto sent = reg24(diffused - multiply(density, previous));
            x[0x15] = x[address + 1];  // P:$3a6 stages the length for the DMA helper.
            y[0x205 + line] = exchange(x[address], x[0x15], y[0x1ef + line], sent);
            diffused = extended(previous) + multiply(density, sent);
        }
        x[0xdf] = reg24(diffused) & wordMask;
        const auto injected = reg24(multiply(word(0x96), reg24(diffused + multiply(word(0xa1), y[0x1f2]))));
        x[0xc7] = injected & wordMask;

        for (unsigned line = 0; line < x[9]; ++line) {
            const auto address = 0xa2 + 4 * line;
            auto& state = y[0x1f3 + 2 * line];
            auto& returned = y[0x208 + line];
            state = reg24(extended(returned) + multiply(word(address), state - returned));
            const auto gain = reg24(multiply(word(address + 1), state));
            const auto source = line == 0 ? dry : injected;
            const auto sent = reg24(extended(source) + multiply(word(0xc6), gain));
            x[0x15] = x[address + 3];  // P:$3c0 stages the length for the DMA helper.
            returned = exchange(x[address + 2], x[0x15], y[0x1f4 + 2 * line], sent);
        }
    }

    // P:$3cb-$3d6 leaves A wide with the combined sum and B with the right sum.
    static std::pair<Acc, Acc> sumRoom(std::span<Sample> y) {
        Acc left = 0, right = 0;
        for (unsigned tap = 0; tap < 4; ++tap) {
            left += extended(y[0x209 + tap]);
            right += extended(y[0x20d + tap]);
        }
        y[0x1f2] = reg24(left + right);
        y[0x2c1] = reg24(left);
        y[0x2c2] = reg24(right);
        return {left + right, right};
    }

    // P:$3d8-$404. The Room tap sum above still updates Y:$1f2 in Spring mode.
    std::pair<Acc, Acc> spring(std::span<std::uint32_t> x, std::span<Sample> y, Sample* lastSend) {
        const auto allPass = s24(x[0x12f]);
        const auto injected = s24(x[0xc7]);
        Acc wet = 0;
        for (unsigned cascade = 0; cascade < 2; ++cascade) {
            const auto param = 0xc8 + 6 * cascade;
            auto state = y.subspan(0x211 + 0x40 * cascade, 0x40);
            auto& previousWet = y[0x291 + 2 * cascade];
            auto& returned = y[0x292 + 2 * cascade];
            const Acc prefix = extended(previousWet) + multiply(s24(x[param]), state[0] - previousWet);
            state[0] = previousWet;
            Acc v = extended(injected) + multiply(s24(x[param + 1]), reg24(prefix));
            const auto c0 = s24(x[param + 2]), c1 = s24(x[param + 3]);
            // Thirty all-pass stages in a row. A stage takes v from the one before and passes on
            //     2 * (state[pair] / 2 + c1 * state[pair + 1] + c0 * word - c0 * state[pair + 2] - c1 * state[pair + 3])
            // with word = reg24(v) and the products as multiply() gives them. No stage reads a
            // state word that an earlier one has written in the same sample, so all but the term
            // with word is known before v is. It is added up first, which leaves one
            // multiplication and one addition between a stage and the next. The sums are whole
            // numbers far inside 64 bits, so the order in which they are added does not matter.
            const Acc k0 = 4 * Acc{c0}, k1 = 4 * Acc{c1};
            for (unsigned pair = 1; pair < 61; pair += 2) {
                const Acc known =
                    extended(state[pair]) + k1 * (Acc{state[pair + 1]} - state[pair + 3]) - k0 * state[pair + 2];
                const Acc word = limited(v);
                state[pair] = state[pair + 1];
                state[pair + 1] = static_cast<Sample>(word);
                v = known + k0 * word;
            }
            state[61] = state[62];
            state[62] = reg24(v);
            const auto sent = reg24(v - multiply(allPass, returned));
            if (lastSend && cascade == 1)
                *lastSend = sent;
            wet = extended(returned) + multiply(allPass, sent);
            x[0x15] = x[param + 5];  // P:$3f7 stages the length for the DMA helper.
            returned = exchange(x[param + 4], x[0x15], state[63], sent);
            previousWet = reg24(wet);
        }
        const auto firstReturn = extended(y[0x292]);
        y[0x2c1] = y[0x2c2] = reg24(wet + firstReturn);
        return {wet + firstReturn, firstReturn};
    }

    Sample exchange(unsigned base, unsigned length, Sample& cursor, Sample value) {
        const auto start = (base - packedBase) / 3;
        packed[start + cursor] = value;
        ++cursor;
        if (unsigned(cursor) >= length)
            cursor = 0;
        // The reverb rings use their length as the read offset.
        return packed[start + cursor];
    }

    std::vector<Sample> packed = std::vector<Sample>(packedLength);
};

} // namespace pod::native
