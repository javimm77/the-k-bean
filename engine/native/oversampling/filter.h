#pragma once

#include "../amplifier_reference.h"
#include "coefficients.h"

#include <array>
#include <cmath>
#include <numbers>

// Increase only the number of drive/curve evaluations. Both filters retain
// their physical cutoff. Trim reserves ticks from the 20-frame delay
// for the optional drive interpolator and decimator.
template<int Factor, int BaseRate = 187500, class Word = Sample, int Trim = 0>
class PhaseFilter {
public:
    static_assert(BaseRate % 31250 == 0);
    static constexpr int radius = 20 * (BaseRate / 31250) * Factor - Trim;
    static_assert(radius > 0);
    static constexpr int taps = 2 * radius + 1;

    PhaseFilter() {
        if constexpr (radius == 40 && BaseRate == 31250 && Factor == 2) {
            weights = streaming::boardTaps;
            return;
        }
#ifdef POD_ALIAS_CAPTURE
        // Private probes also instantiate other unconfigured filter lengths.
        constexpr double cutoff = 13000.0 / (BaseRate * Factor);
        constexpr double beta = 9;
        double sum = 0;
        for (int i = 0; i <= radius; ++i) {
            const double x = std::numbers::pi * i;
            const double t = double(i) / radius;
            const double window = std::cyl_bessel_i(0, beta * std::sqrt(1 - t*t));
            weights[i] = window * (i ? std::sin(2 * cutoff * x) / x : 2 * cutoff);
            sum += (i ? 2 : 1) * weights[i];
        }
        for (auto& w : weights)
            w /= sum;
#endif
    }

    void setKernel(const std::array<double, radius + 1>& kernel) {
        weights = kernel;
    }

    void reset() {
        ring.fill(0);
        pos = 0;
    }

    void push(Word x) {
        ring[pos] = ring[pos + taps] = x;
        if (++pos == taps)
            pos = 0;
    }

    Sample output() const { return quantize(outputRaw()); }

    double outputRaw() const {
        const auto* center = ring.data() + pos + radius;
        double sum = weights[0] * center[0];
        for (int i = 1; i <= radius; ++i)
            sum += weights[i] * (center[-i] + center[i]);
        return sum;
    }

    Sample interpolate(int phase) const { return quantize(interpolateRaw(phase)); }

    double interpolateRaw(int phase) const {
        // Only every Factor-th sample is nonzero after zero insertion.
        const auto* latest = ring.data() + pos + taps - 1;
        double sum = 0;
        for (int tap = phase; tap < taps; tap += Factor)
            sum += weights[std::abs(tap - radius)] * *latest--;
        return sum * Factor;
    }

private:
    static Sample quantize(double x) {
        return std::clamp<long>(std::lround(x), -one, one - 1);
    }

    std::array<double, radius + 1> weights{};
    std::array<Word, 2 * taps> ring{};
    int pos = 0;
};
