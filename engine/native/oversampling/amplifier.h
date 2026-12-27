#pragma once

#include "drive.h"
#include "reconstruction.h"

// Copy the raw words and their decoded values without disturbing the lane's history.
inline void copyProbeParameters(Model& dst, const Model& src, std::size_t first, std::size_t count) {
    std::copy_n(src.parameters.begin() + first, count, dst.parameters.begin() + first);
    std::copy_n(src.coefficients.begin() + first, count, dst.coefficients.begin() + first);
}

// P:$199-$1a1 in chronological order. The wide probe allows an extra
// input bit up to the original 24-bit transfer after each dot product.
inline std::array<Sample, 6> inputPhases(Model& m, Sample input) {
    auto& y = m.history;
    std::array<Sample, 6> out{};
    for (unsigned i = 0; i < 6; ++i) {
        const unsigned first = 0x56 + (5-i)*6;
        Acc acc = multiply(m.k(first), input);
        for (unsigned j = 1; j < 6; ++j)
            acc += multiply(m.k(first+j), y[0x1cb+j-1]);
        out[i] = reg24(acc);
    }
    for (unsigned j = 4; j > 0; --j)
        y[0x1cb+j] = y[0x1cb+j-1];
    y[0x1cb] = input;
    return out;
}

inline Acc cabinetLane(Model& lane, Acc input) {
    return lane.cabinetSerial(lane.cabinetParallel(lane.cabinetInput(input)));
}

// A second lane owns the old filters while the board starts its next run.
// This fixed configuration is checked tick by tick against the immediate drain.
struct SlicedAmp {
    Model board;
    DoubleReconstruction stages;
    PhaseFilter<2, 31250> dry, wet;
    DrivePair curve;
    DriveSchedule controls;
    unsigned segment, tick = 0;

    std::array<Acc, 2> step(Acc input = 0, bool doubled = true) {
        return fromPre(reg24(board.preShape(input)), doubled);
    }

    std::array<Acc, 2> fromPre(Sample pre, bool doubled = true) {
        dry.push(pre);
        wet.push(pre);
        controls.push({board.uc(0x18), 2u + board.uc(0x1a) + board.uc(0x1c)});
        std::array<Acc, 2> pair{};
        for (unsigned phase = 0; phase < 2; ++phase) {
            auto words = inputPhases(board, Sample(std::lround(wet.interpolateRaw(phase))));
            for (unsigned i = 0; i < words.size(); ++i) {
                const auto t = 6*phase+i;
                words[i] = curve.process(words[i], controls.read(t, false), controls.read(t, true), doubled);
            }
            auto& lane = stages.lanes[phase];
            copyProbeParameters(lane, board, 0x7a, 26);
            copyProbeParameters(lane, board, 0x14e, 2);
            const auto blend = stages.process(words, dry.interpolate(phase), lane.k(0x14f), FirRange::half);
            if (!phase) {
                copyProbeParameters(lane, board, 0x33, 35);
                copyProbeParameters(lane, board, 0x150, 3);
            }
            pair[phase] = cabinetLane(phase ? board : lane, blend);
        }
        return pair;
    }
};
