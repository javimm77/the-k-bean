#pragma once

#include "fixed_point.h"

#include <array>
#include <cstdlib>

inline Sample limitDrive(Sample phase, Sample drive, unsigned shift) {
    const Acc product = multiply(phase, drive);
    const Acc scale = Acc(1) << shift;
    if (product < extended(-one) / scale)
        return -one + 1;
    if (product >= extended(one) / scale)
        return one - 1;
    return reg24(product * scale);
}

inline Sample phaseCurve(Sample input) {
    const Sample magnitude = std::min(std::abs(input), one - 1);
    return reg24(2 * extended(input) - multiply(input, magnitude));
}

class Model {
  public:
    std::array<std::uint32_t, 0x400> parameters{};
    std::array<Sample, 0x300> history{};

    Sample c(unsigned at) const { return s24(parameters[at]); }
    Sample uc(unsigned at) const { return parameters[at] & wordMask; }
    Acc lp(Acc u, unsigned control, unsigned at) {
        const Acc value = u + multiply(c(control), history[at] - reg24(u));
        history[at] = reg24(value);
        return value;
    }
    Acc hp(Acc u, unsigned control, unsigned at) { return extended(reg24(u)) - lp(u, control, at); }

    struct Resonator {
        Sample input, band, lowPass;
        Acc wideLowPass;
    };
    Resonator resonance(Acc signal, unsigned control, unsigned state) {
        const Sample u = reg24(signal);
        const Acc h0 = extended(history[state]) + multiply(c(control), history[state + 1]);
        const Acc band = 2 * multiply(c(control + 1), u - history[state + 1]) - h0;
        const Acc h1 = extended(history[state + 1]) + multiply(c(control), reg24(band));
        history[state] = reg24(h0);
        history[state + 1] = reg24(h1);
        return {u, reg24(band), reg24(h1), h1};
    }

    Acc coupled(Acc signal, unsigned control, unsigned state) {
        const Sample u = reg24(signal);
        const Acc t0 = extended(history[state]) + multiply(c(control), u - history[state + 1]);
        const Acc v = multiply(c(control + 1), u + reg24(t0)) - extended(u);
        const Acc t1 =
            extended(history[state + 2]) + multiply(c(control + 2), reg24(v) - history[state + 3]);
        history[state] = u;
        history[state + 1] = reg24(t0);
        history[state + 2] = reg24(v);
        history[state + 3] = reg24(t1);
        return extended(reg24(v + multiply(c(control + 3), reg24(t1) - reg24(v)) +
                              multiply(uc(control + 4), u)));
    }

    Acc preShape(Acc x) {
        Acc a = hp(x, 0x140, 0x1a4);
        a = lp(a, 0x141, 0x1a5);
        a = lp(lp(a, 0x142, 0x1a6), 0x142, 0x1a7);
        const Sample dry = reg24(a);
        a = extended(dry) + 4 * multiply(c(0x144), reg24(hp(a, 0x143, 0x1a8)));
        const auto shaped = resonance(a, 0x145, 0x1a9);
        a = extended(shaped.input) + multiply(c(0x147), shaped.lowPass - shaped.input);
        return hp(coupled(a, 0x148, 0x1ab), 0x14d, 0x1af);
    }

    Acc nonlinear(Acc x) {
        for (unsigned phase = 0; phase < 6; ++phase) {
            unsigned at = 0x56 + phase * 6;
            Acc up = multiply(c(at), reg24(x));
            for (unsigned j = 1; j < 6; ++j)
                up += multiply(c(at + j), history[0x1cb + j - 1]);
            const Sample driven = limitDrive(reg24(up), uc(0x18), 2 + uc(0x1a) + uc(0x1c));
            history[0x1d0 + phase] = phaseCurve(driven);
        }
        for (int j = 4; j > 0; --j)
            history[0x1cb + j] = history[0x1cb + j - 1];
        history[0x1cb] = reg24(x);
        Acc fir[2]{};
        for (unsigned pass = 0; pass < 2; ++pass)
            for (unsigned j = 0; j < 9; ++j)
                fir[pass] += multiply(c(0x7a + j), history[0x1d0 + 2 * pass + j]);
        for (unsigned j = 0; j < 6; ++j)
            history[0x1d6 + j] = history[0x1d0 + j];
        Acc reconstructed = 0;
        const unsigned counts[]{8, 9};
        unsigned state = 0x1dc, control = 0x83;
        for (unsigned pass = 0; pass < 2; ++pass) {
            Sample previous = reg24(fir[1 - pass]);
            for (unsigned j = 0; j < counts[pass]; ++j) {
                reconstructed += multiply(c(control++), previous);
                std::swap(history[state++], previous);
            }
        }
        const Sample wet = reg24(reconstructed >> 2), dry = history[0x1cb];
        return multiply(c(0x14e), wet) + multiply(c(0x14f), dry);
    }

    Sample cabinetInput(Acc input) {
        const auto shaped = resonance(input, 0x150, 0x1b0);
        const Acc band = multiply(c(0x152), shaped.band);
        return reg24(multiply(c(0x55), reg24(band)));
    }

    Acc cabinetParallel(Sample input) {
        const unsigned first = 0x33;
        Acc parallel = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned x = first + 4 * i, y = 0x1bc + 2 * i;
            const Acc v = multiply(c(x), input - history[0x1bb]) - multiply(c(x + 1), history[y]) +
                          2 * multiply(c(x + 2), history[y + 1]);
            history[y] = history[y + 1];
            history[y + 1] = reg24(v);
            parallel += multiply(c(x + 3), history[y + 1]);
        }
        history[0x1bb] = history[0x1c4];
        history[0x1c4] = input;
        return 4 * parallel + extended(input);
    }

    Acc cabinetSerial(Acc value) {
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned x = 0x43 + 6 * i, y = 0x1c5 + 2 * i;
            const Sample u = reg24(value);
            const Acc a = multiply(c(x), u) + multiply(c(x + 1), history[y]);
            const Acc b = multiply(c(x + 2), reg24(a)) + multiply(c(x + 1), history[y + 1]);
            const unsigned offset = parameters[x + 3], modulo = parameters[x + 4],
                           index = parameters[x + 5];
            const unsigned delayed = (index & ~modulo) | ((index - offset) & modulo);
            value = extended(u) + extended(history[delayed]) - b;
            history[y] = reg24(a);
            history[y + 1] = reg24(b);
            history[index] = reg24(a);
            // Before the cabinet upload M=0 selects reverse carry. A unit
            // increment toggles bit zero at the P:$216 cursor store.
            parameters[x + 5] = modulo ? (index & ~modulo) | ((index + 1) & modulo) : (index ^ 1);
        }
        return value;
    }
    Acc postShape(Acc signal) {
        const Sample input = reg24(signal);
        const Acc low = multiply(uc(0x154), reg24(lp(signal, 0x153, 0x1b2)));
        Acc a = 4 * extended(reg24(low)) + multiply(c(0x155), input);
        const Sample first = reg24(a);
        const Acc high = multiply(uc(0x157), reg24(hp(a, 0x156, 0x1b3)));
        a = (extended(reg24(high)) + extended(first)) >> 1;
        const Sample second = reg24(a);
        a = 4 * multiply(c(0x159), reg24(hp(a, 0x158, 0x1b4))) + extended(second);
        const auto shaped = resonance(a, 0x15a, 0x1b5);
        a = 4 * multiply(c(0x15c), shaped.lowPass) + extended(shaped.input);
        return coupled(a, 0x15d, 0x1b7);
    }
};
