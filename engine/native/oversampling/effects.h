#pragma once

#include "../native_front_end.h"
namespace integrated {
using namespace pod::native;
struct Visit {
    std::array<std::uint32_t, 0x130> x{};
    Acc input{};
    OutputMixFrame expected{};
    bool ready{};
};
using Watch = void (*)(const NativeFrontEnd&, const Visit&, Acc, bool, const ShortModulationFrame&);
inline OutputMixFrame renderVisit(NativeFrontEnd& effect, const Visit& v, Acc input, bool modulationOnly = false,
                       ShortModulationFrame* result = nullptr, Watch observer = nullptr) {
    if (!v.ready) {
        if (observer)
            observer(effect, v, input, modulationOnly, {});
        return {input, extended(reg24(input))};
    }
    auto& x = effect.parameters;
    auto& y = effect.history;
    // The local modulation cursor and ring belong to the audio lane.
    const auto cursor = x[0x104];
    std::copy(v.x.begin(), v.x.end(), x.begin());
    x[0x104] = cursor;
    if (x[0xc] & 0x400) {
        const auto gains = rotaryGains(y[0x2aa], y[0x2a9], x[0xc] & 8);
        y[0x2b3] = gains[0];
        y[0x2b4] = gains[1];
    }
    const auto mod = effect.shortModulation.render(x, y, input);
    if (result)
        *result = mod;
    if (observer)
        observer(effect, v, input, modulationOnly, mod);
    if (modulationOnly)
        return {};
    const auto delay = effect.longDelay->render(x, y, mod.send);
    effect.reverb->render(x, y, delay.left);
    return mixOutput(x, y, effect.reverb->words(airBase, airLength));
}

namespace restart {
struct Ring {
    std::array<std::uint32_t, 512> words;
    unsigned cursor;

    explicit Ring(const Model& m) : cursor(m.uc(0x104)) {
        std::copy_n(m.parameters.begin() + 0x200, words.size(), words.begin());
    }
    bool operator==(const Ring&) const = default;
    void apply(Model& m) const {
        std::copy(words.begin(), words.end(), m.parameters.begin() + 0x200);
        m.parameters[0x104] = cursor;
    }
};
} // namespace restart
} // namespace integrated
