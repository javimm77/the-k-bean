#pragma once

#include "filter.h"

struct DriveControl {
    Sample gain;
    unsigned shift;
};

// The input filter adds 240 ticks at 375 kHz. The doubled interpolator
// saves 17.5. At tick n the direct input is n and the midpoint is n-5.5.
// Keep each board command until the corresponding phase reaches the curve.
struct DriveSchedule {
    std::array<DriveControl, 20> history{};
    unsigned at = 0;
    bool started = false;

    void push(DriveControl control) {
        if (!started) {
            history.fill(control);
            started = true;
        }
        at = (at + 1) % history.size();
        history[at] = control;
    }

    DriveControl read(unsigned phase, bool midpoint) const {
        // ceil(222.5) = 18*12 + 7, ceil(222.5+5.5) = 19*12.
        const unsigned age = midpoint || phase < 7 ? 19 : 18;
        return history[(at + history.size() - age) % history.size()];
    }
};

// The 375 kHz stream supplies even ticks. Only the missing midpoint needs interpolation.
struct DrivePair {
    // Mirror both histories to keep the symmetric tap pairs contiguous.
    std::array<Sample, 24> input{}, mid{}, shaped{};
    static constexpr Acc scale = Acc(1) << 30;
    // Symmetric 12-tap midpoint FIR, Q30 with exact unity DC gain.
    static constexpr std::array<Acc, 6> weights{
        663655814, -174081720, 63347242, -20068640, 4473154, -454938};
    unsigned at = 0;

    Acc midpoint(const std::array<Sample, 24>& words) const {
        Acc sum = 0;
        for (unsigned j = 0; j < 6; ++j)
            sum += weights[j] * (words[at+5-j] + words[at+6+j]);
        return sum;
    }

    static Sample rounded(Acc x, Acc divisor) {
        const auto magnitude = (std::abs(x) + divisor / 2) / divisor;
        return Sample(x < 0 ? -magnitude : magnitude);
    }

    Sample process(Sample x, Sample drive, unsigned shift, bool doubleCurve) {
        return process(x, {drive, shift}, {drive, shift}, doubleCurve);
    }

    Sample process(Sample x, DriveControl direct, DriveControl middle, bool doubleCurve) {
        input[at] = input[at+12] = x;
        shaped[at] = shaped[at+12] = phaseCurve(limitDrive(x, direct.gain, direct.shift));
        // At input tick n the midpoint is n-5.5. Filtering the midpoint
        // series with the same weights aligns it with tick n-11.
        Sample result = shaped[at+11];
        if (doubleCurve) {
            const auto half = std::clamp(rounded(midpoint(input), scale), -one, one-1);
            mid[at] = mid[at+12] = phaseCurve(limitDrive(half, middle.gain, middle.shift));
            result = rounded(result * scale + midpoint(mid), 2 * scale);
        }
        at = at ? at-1 : 11;
        return result;
    }
};
