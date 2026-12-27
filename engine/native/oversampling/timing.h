#pragma once
#include "../native_front_end.h"

// The post-model stages read control words generated at the original rate.
// Preserve their original update clocks and delay only the output-side reads.
namespace timing {
constexpr unsigned lag = 59;
struct Controls {
    Sample features;
    Sample gate, volume, swell;
};

struct Output {
    Sample previous{};
    std::array<Sample, 128> ring{};
    unsigned cursor{};

    explicit Output(const Model& model) : previous(model.history[0x2ac]), cursor(model.uc(0x127) & 127) {
        for (unsigned i = 0; i < ring.size(); ++i)
            ring[i] = model.c(0x180 + i);
    }

    Acc process(Acc post, Controls c) {
        if (c.features & 2) {
            post = pod::native::gateOutput(post, c.gate, previous);
            previous = reg24(post);
        }
        if (c.features & 0x2000)
            post = multiply(c.volume, reg24(post));
        if (c.features & 0x100) {
            ring[cursor] = reg24(post);
            cursor = (cursor + 1) % ring.size();
            post = multiply(ring[cursor], c.swell);
        }
        return post;
    }
};

} // namespace timing
