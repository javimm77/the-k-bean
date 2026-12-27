#pragma once

#include "filter.h"

enum class FirRange { stock, wide, half };
using Phases = std::array<Sample, 6>;

// The split path retains even drive samples. At twice the board rate,
// append three of those per tick and keep the previous three. Each lane
// sees six new retained samples between successive reconstruction calls.
struct DoubleReconstruction {
    std::array<Model, 2> lanes;
    PhaseFilter<2> lowPass;
    // Keep the 240-tick total delay with the 11-tick midpoint stage.
    PhaseFilter<2, 187500, Sample, 11> shortPass;
    bool shortFilter = false;
    std::array<Sample, 3> prior{};
    // 240 drive ticks of filter delay plus one half-frame for the overlap.
    std::array<Sample, 41> dry{};
    unsigned tick = 0;

    // The symmetric 36-tap interpolator loses 35/24 board frames at
    // double rate. Advance only the dry branch by 35/12 half frames.
    // Seven-point Lagrange interpolation uses ages 35..41 before push.
    Sample compensatedDry() const {
        static constexpr auto weights = [] {
            std::array<double, 7> w{};
            for (int i = 0; i < 7; ++i) {
                w[i] = 1;
                for (int j = 0; j < 7; ++j)
                    if (i != j)
                        w[i] *= (35.0 / 12 - j) / (i - j);
            }
            return w;
        }();
        double result = 0;
        for (unsigned i = 0; i < weights.size(); ++i)
            result += weights[i] * dry[(tick + i) % dry.size()];
        return std::clamp<long>(std::lround(result), -one, one - 1);
    }

    Acc process(const Phases& chronological, Sample direct, bool compensateDry = false,
                FirRange range = FirRange::stock) {
        Model& lane = lanes[tick % 2];
        for (unsigned j = 0; j < 6; ++j) {
            if (shortFilter)
                shortPass.push(chronological[j]);
            else
                lowPass.push(chronological[j]);
            if (j % 2 == 0) {
                lane.history[0x1d5 - j / 2] = prior[j / 2];
                // The added filter can overshoot even though the curve is
                // bounded. Preserve that peak or reserve a bit for the next FIR.
                if (shortFilter)
                    prior[j / 2] = Sample(std::lround(shortPass.outputRaw() * 0.5));
                else if (range == FirRange::stock)
                    prior[j / 2] = lowPass.output();
                else
                    prior[j / 2] = Sample(std::lround(lowPass.outputRaw() * (range == FirRange::half ? 0.5 : 1.0)));
                lane.history[0x1d2 - j / 2] = prior[j / 2];
            }
        }
        lane.history[0x1cb] = compensateDry ? compensatedDry() : dry[tick % dry.size()];
        dry[tick % dry.size()] = direct;
        ++tick;
        const Acc blend = lane.reconstructFrame();
        if (range != FirRange::half)
            return blend;
        // Restore only the reconstructed wet contribution in the wide blend.
        const Acc directTerm = multiply(lane.k(0x14f), lane.history[0x1cb]);
        return 2 * blend - directTerm;
    }
};
