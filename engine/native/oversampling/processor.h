#pragma once

#include "amplifier.h"
#include "timing.h"
#include "effects.h"
#include <utility>

// Process one board frame at a time. The previous lane can drain during a recall.
namespace streaming {
using namespace pod::native;
constexpr auto lag = timing::lag;
constexpr auto lead = lag - 20;
using Result = std::array<Sample, 4>;

struct Lane {
    SlicedAmp amp{};
    Model early, even;
    std::optional<timing::Output> a, b;
    PhaseFilter<2, 31250, Acc> down, boardDown;
    NativeFrontEnd effects{ReplayEnd::air};
    std::array<timing::Controls, lead+2> controls{};
    std::array<integrated::Visit, lag> visits{};
    std::array<Sample, lag> gains{};
    std::uint64_t count = 0;
    std::array<Acc, 2> cabinet{};
    bool started = false, hasReady = false;

    void start(const Model& m) {
        amp.board = early = even = m;
        amp.stages.lanes = {};
        amp.stages.prior = {};
        amp.stages.dry = {};
        amp.stages.tick = 0;
        amp.stages.shortPass.reset();
        amp.dry.reset();
        amp.wet.reset();
        amp.curve.input.fill(0);
        amp.curve.mid.fill(0);
        amp.curve.shaped.fill(0);
        amp.curve.at = 0;
        amp.controls = {};
        down.reset();
        boardDown.reset();
        a.emplace(m);
        b.emplace(m);
        effects.resetForUpload();
        effects.history = m.history;
        effects.parameters = m.parameters;
        count = 0;
        started = true;
        hasReady = false;
    }

    void input(const Model& m, Acc pre) {
        // Preserve the last pre-shaper state for a possible zero-input drain.
        std::copy_n(m.history.begin()+0x1a4, 12, amp.board.history.begin()+0x1a4);
        copyProbeParameters(amp.board, m, 0x18, 5);
        copyProbeParameters(amp.board, m, 0x33, 0x94-0x33);
        copyProbeParameters(amp.board, m, 0x140, 0x22);
        cabinet = amp.fromPre(reg24(pre));
        copyProbeParameters(early, m, 0x153, 15);
        copyProbeParameters(even, m, 0x153, 15);
    }

    Result advance(const Model* m, bool ready, Sample master) {
        const auto n = count++;
        const auto slot = n % lag;
        if (m) {
            const timing::Controls c{m->uc(0xc), m->history[0x1a3], m->c(0xe7), m->c(0x11f)};
            if (!n)
                controls.fill(c);
            controls[n % controls.size()] = c;
        } else {
            cabinet = amp.step();
            controls[n % controls.size()] = controls[(n-1) % controls.size()];
        }
        down.push(a->process(early.postShape(cabinet[0]), controls[(n+1) % controls.size()]));
        down.push(b->process(even.postShape(cabinet[1]), controls[(n+2) % controls.size()]));
        const Acc signal = std::llround(down.outputRaw());
        const auto dry = reg24(signal);
        ShortModulationFrame mod{0, 0, dry, dry};
        OutputMixFrame mix{extended(dry), extended(dry)};
        auto& pending = visits[slot];
        if (n >= lag && pending.ready)
            mix = integrated::renderVisit(effects, pending, signal, !m, &mod);
        if (!m)
            return {};
        std::copy_n(m->parameters.begin(), pending.x.size(), pending.x.begin());
        pending.ready = ready;
        hasReady |= ready;
        if (!n)
            gains.fill(master);
        const auto gain = std::min(master, std::exchange(gains[slot], master));
        return {mod.left, mod.right, masterOutput(mix.left, gain), masterOutput(mix.right, gain)};
    }
};

class Processor {
    Lane lanes[2];
    unsigned current = 0, remaining = 0;
    std::optional<integrated::restart::Ring> carry;
    bool ready = false;
    Model visitModel{};
    std::optional<timing::Output> swell;

public:
    static constexpr double delayFrames = 60.0 - 35.0 / 24.0;

    Processor() : Processor(edgeTaps, returnTaps, [] {
        PhaseFilter<2, 31250> wet;
        wet.setKernel(wetTaps);
        return wet;
    }()) {}

    Processor(const std::array<double, 41>& edge, const std::array<double, 230>& output,
              const PhaseFilter<2, 31250>& wet) {
        for (auto& lane : lanes) {
            lane.amp.stages.shortFilter = true;
            lane.amp.stages.shortPass.setKernel(output);
            lane.amp.wet = wet;
            lane.amp.dry.setKernel(edge);
            lane.down.setKernel(edge);
        }
    }

#ifdef POD_ALIAS_CAPTURE
    integrated::restart::Ring survivingRing() const {
        return carry ? *carry : integrated::restart::Ring(lanes[current].effects);
    }

#endif
    void reset() {
        current = remaining = 0;
        lanes[0].started = lanes[1].started = false;
        carry.reset();
        swell.reset();
    }

    void input(const Model& m, Acc pre) {
        auto& lane = lanes[current];
        if (!lane.started) {
            lane.start(m);
            if (swell) {
                swell->previous = m.history[0x2ac];
                lane.a = lane.b = swell;
            } else {
                swell.emplace(m);
            }
            if (carry) {
                carry->apply(lane.effects);
                carry.reset();
            }
        }
        lane.input(m, pre);
    }

    void visit(const Model& m, bool run) {
        ready = run;
        std::copy_n(m.parameters.begin(), 0x130, visitModel.parameters.begin());
        visitModel.history[0x1a3] = m.history[0x1a3];
    }

private:
    void drainTick() {
        auto& previous = lanes[current ^ 1];
        previous.advance(nullptr, false, 0);
        if (!--remaining) {
            carry.emplace(previous.effects);
            if (lanes[current].started) {
                carry->apply(lanes[current].effects);
                carry.reset();
            }
        }
    }

    void clear() {
        auto& lane = lanes[current];
        if (!lane.started)
            return; // A duplicate clear during bypass must not restart the old tail.
        if (remaining && !lane.hasReady) {
            // DMA5 prevented every modulation write in this short run. Keep
            // draining the older lane and discard only the current filters.
            lane.started = false;
            return;
        }
        // A ready visit during a second rapid restart needs the old ring
        // before this lane can retire. At most lag-1 ticks are outstanding.
        while (remaining)
            drainTick();
        current ^= 1;
        lanes[current].started = false;
        remaining = lag;
    }

public:
    Result finish(const Model& m, bool bypass, bool cleared, Sample master) {
        if (bypass && cleared)
            clear();
        if (remaining)
            drainTick();
        if (bypass)
            return {0, 0, m.c(5), m.c(7)};
        auto& lane = lanes[current];
        // The aligned board's undelayed Swell ring survives a Y-memory clear.
        lane.boardDown.push(lane.cabinet[0]);
        lane.boardDown.push(lane.cabinet[1]);
        const auto post = lane.amp.board.postShape(std::llround(lane.boardDown.outputRaw()));
        swell->process(post, {m.uc(0xc), m.history[0x1a3], m.c(0xe7), m.c(0x11f)});
        const auto result = lane.advance(&visitModel, ready, master);
        if (cleared)
            clear();
        return result;
    }
};
} // namespace streaming
