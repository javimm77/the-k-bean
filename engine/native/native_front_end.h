#pragma once

#include "amplifier_reference.h"
#include "input_reference.h"
#include "long_delay_reference.h"
#include "modulation_reference.h"
#include "output_mix_reference.h"
#include "reverb_reference.h"
#include "swell_reference.h"

#include <optional>
#include <type_traits>
#include <stdexcept>

#if defined(_MSC_VER)
#define POD_ALWAYS_INLINE __forceinline
#else
#define POD_ALWAYS_INLINE [[gnu::always_inline]] inline
#endif

namespace pod::native {

#ifdef POD_ALIAS_CAPTURE
class NativeFrontEnd;
void seedEffects(const NativeFrontEnd&);
OutputMixFrame probeEffects(const Model&, Acc, bool, OutputMixFrame);
void seedReverb(const Model&, const Reverb&);
void probeReverb(const Model&, Acc, const ReverbFrame&);
void probeDynamics(const Model&, const std::array<Acc, 7>*);
Acc probeNonlinear(Model&, Acc, Acc);
Acc probeCabinet(Model&, Acc);
Acc probePost(Model&, Acc);
OutputMixFrame probeHoldoff(OutputMixFrame);
LongDelayFrame probeDelay(const Model&, Acc, const ShortModulationFrame&, LongDelayFrame);
Sample probeMaster(Sample gain, bool bypass);
void captureTransition(const Model&, bool bypass, bool cleared, Sample master);
Acc probeTiming(const Model&, Acc, Acc);
void captureAmplifier(const Model&, Acc pre, Acc shaped, Acc cabinet);
#endif

enum class ReplayEnd { handoff, modulation, longDelay, room, spring, air, codec, transition };

constexpr std::array reverbCursorAddresses{0x1efu, 0x1f6u, 0x204u, 0x250u, 0x290u};
constexpr std::array springStateAddresses{0x211u, 0x24fu, 0x251u, 0x28fu, 0x292u, 0x294u};
constexpr std::array outputMixAddresses{0x2c1u, 0x2c2u, 0x296u, 0x297u, 0x298u};
constexpr unsigned onChipClearWords = 0x2f8;
constexpr Sample clearSentinel = 0x415263;

inline Sample codecOddInput(Sample guitar) {
    return std::clamp(16 * guitar, -one, one - 1);
}

struct CodecFrame {
    std::array<Sample, 2> computed{}, staged{}, captured{};
    Sample master = 0;
    bool operator==(const CodecFrame&) const = default;
};

struct FrontEndFrame {
    std::array<Acc, 7> checkpoints;
    Acc a, b;
    std::uint32_t nextPc, swellCursor, swellGain;
    ShortModulationFrame modulation{};
    std::array<Sample, 3> modulationState{};
    LongDelayFrame delay{};
    std::array<Sample, 4> delayState{};
    std::uint32_t delayOffset = 0;
    ReverbFrame reverb{};
    Sample springSend = 0;
    std::array<Sample, reverbCursorAddresses.size()> reverbCursors{};
    std::array<Sample, springStateAddresses.size()> springState{};
    std::uint32_t reverbLevel = 0;
    bool spring = false;
    OutputMixFrame mix{};
    std::array<Sample, outputMixAddresses.size()> mixState{};
    std::uint32_t airGain = 0;
    CodecFrame codec{};
    bool ampBypassed = false, cleared = false;
    std::uint32_t inputGain = 0, clearRequest = 0;
};

// Cycle costs for the clocked cabinet fixture with the pre-amp pedal,
// optional noise gate and optional Swell. All offsets start at vector $32.
struct CabinetDma {
    std::uint64_t start = 0, launch = 0, done = 0, poll = 0;
    std::uint64_t request = 0;
    bool resumed = false;
    std::uint64_t serviceCycles = 0;

    // Packed DMA0 transfers cost one internal clock plus three SRAM bytes
    // at seven clocks each. Charge only failed four-clock JCLR polls here.
    static constexpr unsigned wait(unsigned elapsed) {
        constexpr unsigned transfer = 1 + 3 * 7;
        return elapsed >= transfer ? 0 : ((transfer - elapsed + 3) / 4) * 4;
    }

    static unsigned effectsCycles(unsigned features, unsigned lines) {
        // 1A before the tank is configured, then the nine-line Room.
        // P:$2a6, $35c, $395 and $406 through the master gain entry.
        if (features == 1)
            return 176 + 193 + 273 + 191;
        // Gate, Wah, compressor, Swell and volume position are charged before
        // P:$2a4. Spring and the secondary echo are accounted for below.
        // Match the observed modulation paths independently of those controls,
        // including intermediate stereo states during SHI updates.
        constexpr unsigned independent = 0x2 | 0x4 | 0x10 | 0x80 | 0x100 | 0x3000 | 0x4000;
        switch (features & ~independent) {
        case 0x001: case 0x021: case 0x041: case 0x201:
        case 0x209: case 0x241: case 0x641: case 0x649:
        case 0x801: case 0x841: case 0xa01: case 0xa41:
            break;
        default:
            throw std::runtime_error("Unsupported modulation timing path");
        }
        constexpr auto writeWait = wait(16); // P:$48f after each P:$484
        unsigned modulation = 168 + writeWait; // P:$2a6-$35b, stereo ring
        if (features & 0x200)
            modulation += 10; // Shaped oscillator, P:$2ba-$2e5
        if (features & 0x20)
            modulation += 9; // Tremolo, P:$2e6-$2ef
        if (features & 0x400)
            modulation -= 7; // Rotary split and return skip the normal interpolation path.
        else if (features & 0x40)
            modulation += 105 + writeWait + wait(3); // Chorus, P:$310
        if (features & 0x800)
            modulation += 5 + wait(10); // Stereo return, P:$349
        constexpr auto delay = 173 + 2 * writeWait + wait(19); // P:$35c-$394, P:$374
        constexpr auto tank = 314 + 4 * writeWait + wait(8); // P:$395-$3d7, P:$3c9
        constexpr auto spring = 600 + 2 * writeWait; // P:$3d8-$405
        constexpr auto air = 143 + writeWait + 2 * wait(3); // P:$406-$436, P:$427/$42e
        const unsigned echo = (features & 0x4000) ? 17 : 0; // Secondary return, P:$380-$394
        // CC 37 changes X:$9 separately from X:$c. During either transition
        // P:$3b6 runs one line with the Spring cascades at P:$3d8 disabled.
        const unsigned reverb = (lines == 1 ? tank : 946) + ((features & 0x10) ? spring : 0);
        return modulation + delay + echo + reverb + air;
    }

    bool ready(unsigned features, unsigned lines, unsigned blendCycles, unsigned dynamicsCycles, bool clear, bool refresh) {
        serviceCycles = 0;
        const auto gate = (features & 2) != 0;
        // P:$ac-$b0 copies three coefficient pairs on a pending refresh.
        // Rotary gains at P:$0bb run even during bypass and DMA5 holdoff.
        // P:$0d0 copies the left gain to the right in mono.
        const unsigned rotary = (features & 0x400) ? ((features & 8) ? 25 : 26) : 0;
        const auto bypassTest = start + 146 + rotary + (refresh ? 12 : 0) + blendCycles + (gate ? 20 : 0);
        if (!(features & 1)) {
            if (clear) {
                // Branch, master gain and clear through retirement of P:$458.
                request = bypassTest + 4 + 11 + 804;
                // Repeated requests during factory boot leave the active transfer running.
                if (!launch || request >= done) {
                    launch = request;
                    done = launch + 8 * 0x64001;
                    resumed = false;
                }
                serviceCycles = request - start + 5; // P:$45a request reset and RTI
                // The DMA trace records duplicates at the DCR5 write, before MOVEP retires.
                if (request != launch)
                    request -= 3;
            } else {
                serviceCycles = bypassTest - start + 26; // P:$115 to master gain and return
            }
            return false;
        }
        // P:$115-$251 includes the second gate stage when enabled.
        const unsigned pedal = (features & 0x3000) ? 4 : 0;
        const unsigned wah = (features & 4) ? 39 : 0; // P:$15c-$16e including the call to P:$45c
        const auto statusRead = bypassTest + (gate ? 759 : 746) + pedal + wah + dynamicsCycles;
        if (launch && !resumed) {
            poll = statusRead;
            resumed = poll >= done;
            if (!resumed) {
                serviceCycles = poll - start + 26;
                return false;
            }
        }
        // P:$2a4 test, active effects, then P:$437 through RTI at P:$45b.
        serviceCycles = statusRead - start + 4 + effectsCycles(features, lines) + 22;
        return true;
    }
};

// Mode 1 from P:$09e (codec words present) to the selected checkpoint.
class NativeFrontEnd : public Model {
public:
    explicit NativeFrontEnd(ReplayEnd end) : end(end) {
        if (end >= ReplayEnd::longDelay)
            longDelay.emplace();
        if (end >= ReplayEnd::room)
            reverb.emplace();
    }

    // A new Mode 1 upload reuses the already allocated external memories.
    void resetForUpload() {
        clearState();
        parameters.fill(0);
        coefficients.fill(0);
        history.fill(0);
    }

    ShortModulation shortModulation;
    std::optional<LongDelay> longDelay;
    std::optional<Reverb> reverb;

    // For a caller that stores into `parameters` without keeping `coefficients` in step.
    FrontEndFrame render(Sample even, Sample odd, bool effectsReady, CabinetDma* dma = nullptr) {
        decodeCoefficients();
        return renderDecoded(even, odd, effectsReady, dma);
    }

    // Inlined on purpose: a caller that reads a few fields of the frame, as the streaming engine
    // does, no longer pays to record all the others for every sample.
    template<class Parallel = void>
    POD_ALWAYS_INLINE FrontEndFrame renderDecoded(Sample even, Sample odd, bool effectsReady,
                                                  CabinetDma* dma = nullptr, Parallel* parallel = nullptr) {
        setWord(0, even);
        setWord(1, odd);
        for (unsigned address = 0xe2; address <= 0xf4; address += 2)
            setWord(address + 1, smoothWord(c(address + 1), k(address), k(0xb)));
        const bool refresh = parameters[0x16] & 1;
        if (refresh) {
            parameters[0x16] = 0;
            for (unsigned address = 0x17; address <= 0x1b; address += 2)
                parameters[address + 1] = parameters[address];
        }

        // TX clocks before the even and odd handlers update the register.
        const std::array captured{c(3), c(2)};
        parameters[2] = parameters[5];
        parameters[3] = parameters[7];
        const auto evenScaled = reg24(multiply(c(0xe5), even));
        const auto oddScaled = reg24(multiply(c(0xe5), odd));
        setWord(4, evenScaled);
        setWord(6, oddScaled);
        const auto features = parameters[0xc];
        if (features & 0x400) {
            const auto [left, right] = rotaryGains(history[0x2aa], history[0x2a9], features & 8);
            history[0x2b3] = left;
            history[0x2b4] = right;
        }
        const auto blend = blendInput(evenScaled, oddScaled, k(0xd), history[0x1a0], c(0xe), c(0x12e));
        history[0x1a0] = blend.peak;
        setWord(0xe, blend.weight);
        setWord(0x12e, blend.meter);

#ifdef POD_ALIAS_CAPTURE
        probeDynamics(*this, nullptr);
#endif
        Acc ampIn = blend.output;
        if (features & 2) {
            const auto gate = gateInput(ampIn, history[0x1a2], history[0x1a3],
                                        k(0xf), k(0x10), k(0x13), k(0x14));
            history[0x1a1] = reg24(ampIn);
            history[0x1a2] = gate.envelope;
            history[0x1a3] = gate.gain;
            ampIn = gate.output;
        }
        FrontEndFrame result{};
        result.checkpoints[0] = blend.output;
        result.ampBypassed = !(features & 1);
        result.a = ampIn;
        unsigned compressorCycles = 0;
        unsigned swellCycles = 5; // P:$251 to P:$2a4 with Swell disabled.
        if (!result.ampBypassed) {
            if (features & 0x80) {
                const auto compressed = compressInput(ampIn, history[0x2ab], history[0x2c3],
                                                      std::span{parameters}.subspan<0x106, 18>());
                setWord(0x118, reg24(ampIn));
                history[0x2ab] = compressed.envelope;
                history[0x2c3] = compressed.gain;
                ampIn = compressed.output;
                compressorCycles = compressed.cycles;
            }
            if (features & (1 << 12))
                ampIn = multiply(c(0xe7), reg24(ampIn));
            if (features & 4) {
                // P:$15c-$16e. The shift uses the wide B accumulator at the helper return.
                const auto p = c(0xf5);
                const auto k = extended(0xf5c28) + multiply(0x666665, reg24(multiply(p, p)));
                setWord(0xfe, reg24(k - extended(0x7a0f8)));
                setWord(0xff, reg24(k >> 1));
                const auto signal = multiply(c(0xfe), reg24(ampIn));
                ampIn = 16 * resonance(signal, 0xfe, 0x2ad).wideLowPass;
            }
            const auto pre = preShape(ampIn);
            if constexpr (!std::is_void_v<Parallel>)
                if (parallel)
                    parallel->input(*this, pre);
#ifdef POD_ALIAS_CAPTURE
            const auto shaped = probeNonlinear(*this, pre, ampIn);
            const auto cabinet = probeCabinet(*this, shaped);
#else
            const auto shaped = nonlinear(pre);
            const auto cabinet = cabinetSerial(cabinetParallel(cabinetInput(shaped)));
#endif
#ifdef POD_ALIAS_CAPTURE
            captureAmplifier(*this, pre, shaped, cabinet);
            const auto post = probePost(*this, cabinet);
#else
            const auto post = postShape(cabinet);
#endif
            parameters[0x15] = 0x800;
            Acc output = post;
            if (features & 2) {
                output = gateOutput(output, history[0x1a3], history[0x2ac]);
                history[0x2ac] = reg24(output);
            }
            if (features & (1 << 13))
                output = multiply(c(0xe7), reg24(output));
            const auto priorMode = parameters[0x120];
            const bool rollover = c(0x11b) <= 1;
            const auto afterSwell = features & (1 << 8) ? swellSample(parameters, history[0x1a5], output) : output;
            if (dma && (features & 0x100)) {
                swellCycles = priorMode ? 73 : 75;
                if (rollover)
                    swellCycles += 16;
                if (parameters[0x120] != priorMode)
                    swellCycles += 16;
            }
#ifdef POD_ALIAS_CAPTURE
            result.a = probeTiming(*this, post, afterSwell);
#else
            result.a = afterSwell;
#endif
            result.checkpoints = {blend.output, ampIn, pre, cabinet, post, output, result.a};
        }
#ifdef POD_ALIAS_CAPTURE
        probeDynamics(*this, &result.checkpoints);
#endif
        if (dma)
            effectsReady = dma->ready(features, parameters[9], blend.extraCycles, swellCycles + compressorCycles,
                                      parameters[0x32] & 1, refresh);
        const bool runEffects = !result.ampBypassed && effectsReady;
        result.b = extended(reg24(result.a));
        result.nextPc = runEffects ? 0x2a6u : 0x437u;
        result.swellCursor = parameters[0x127];
        result.swellGain = parameters[0x11f];
#ifdef POD_ALIAS_CAPTURE
        if (!result.ampBypassed)
            seedEffects(*this);
#endif
        if (end >= ReplayEnd::modulation && runEffects)
            result.modulation = shortModulation.render(parameters, history, result.a);
        result.modulationState = {history[0x29c], history[0x2bf], history[0x2b7]};
        if (longDelay) {
            if (runEffects) {
                result.delay = longDelay->render(parameters, history, result.modulation.send);
#ifdef POD_ALIAS_CAPTURE
                result.delay = probeDelay(*this, result.a, result.modulation, result.delay);
                history[0x2b5] = reg24(result.delay.left);
                history[0x2b6] = reg24(result.delay.right);
#endif
            }
            result.delayState = {history[0x299], history[0x2b9], history[0x29b], history[0x2ba]};
            result.delayOffset = parameters[0xdc];
        }
        if (reverb) {
#ifdef POD_ALIAS_CAPTURE
            if (runEffects)
                seedReverb(*this, *reverb);
#endif
            if (runEffects)
                result.reverb = reverb->render(parameters, history, result.delay.left, &result.springSend,
                                               coefficients);
#ifdef POD_ALIAS_CAPTURE
            if (runEffects)
                probeReverb(*this, result.delay.left, result.reverb);
#endif
            for (unsigned index = 0; index < reverbCursorAddresses.size(); ++index)
                result.reverbCursors[index] = history[reverbCursorAddresses[index]];
            for (unsigned index = 0; index < springStateAddresses.size(); ++index)
                result.springState[index] = history[springStateAddresses[index]];
            result.reverbLevel = parameters[0x96];
            result.spring = features & 0x10;
        }
        if (end >= ReplayEnd::air) {
            if constexpr (!std::is_void_v<Parallel>)
                if (parallel && !result.ampBypassed)
                    parallel->visit(*this, runEffects);
            result.mix = runEffects ? mixOutput(parameters, history, reverb->words(airBase, airLength)) :
                                      OutputMixFrame{result.a, result.b};
#ifdef POD_ALIAS_CAPTURE
            if (!runEffects && !result.ampBypassed)
                result.mix = probeHoldoff(result.mix);
            result.mix = probeEffects(*this, result.a, runEffects, result.mix);
#endif
            for (unsigned index = 0; index < outputMixAddresses.size(); ++index)
                result.mixState[index] = history[outputMixAddresses[index]];
            result.airGain = parameters[0xd9];
        }
        if (end >= ReplayEnd::codec) {
#ifdef POD_ALIAS_CAPTURE
            const auto master = probeMaster(c(0xe3), result.ampBypassed);
#else
            const auto master = c(0xe3);
#endif
            const auto left = masterOutput(result.mix.left, master);
            const auto right = masterOutput(result.mix.right, master);
            setWord(5, left);
            setWord(7, right);
            result.codec = {{left, right}, {c(2), c(3)}, captured, master};
            if (end == ReplayEnd::transition) {
                result.inputGain = parameters[0xe5];
                result.cleared = (parameters[0x32] & 1) != 0;
                if (result.cleared)
                    clearState();
                result.clearRequest = parameters[0x32];
                if constexpr (!std::is_void_v<Parallel>) {
                    if (parallel) {
                        const auto pcm = parallel->finish(*this, result.ampBypassed, result.cleared, master);
                        setWord(5, pcm[2]);
                        setWord(7, pcm[3]);
                        result.codec.computed = {pcm[2], pcm[3]};
                    }
                }
#ifdef POD_ALIAS_CAPTURE
                captureTransition(*this, result.ampBypassed, result.cleared, master);
#endif
            }
            // The current odd input arrives after processing and feeds the next even handler.
            setWord(1, codecOddInput(even));
        }
        return result;
    }

private:
    const ReplayEnd end;
    void setWord(unsigned address, Sample value) { parameters[address] = value & wordMask; }

    void clearState() {
        // P:$445-$447 clears on-chip Y. All modeled packed rings lie in the DMA5 range.
        std::ranges::fill(std::span{history}.first(onChipClearWords), 0);
        shortModulation.modulationRing.fill(0);
        shortModulation.stereoRing.fill(0);
        std::ranges::fill(longDelay->primary(), 0);
        std::ranges::fill(longDelay->secondary(), 0);
        std::ranges::fill(reverb->words(Reverb::packedBase, Reverb::packedLength), 0);
        parameters[0x32] = 0;
    }
};

} // namespace pod::native
