#pragma once

#include "arm_parameter_timing.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace pod {

using RecallPreset = std::array<std::uint8_t, 0x50>;

struct RecallEffectWrite {
    std::uint32_t address, value;
    unsigned interpolationTicks;
};

RecallEffectWrite gateDecay(std::span<const std::uint8_t> image, unsigned position);
RecallEffectWrite gateThreshold(std::span<const std::uint8_t> image, unsigned position);
RecallEffectWrite recallAirGain(std::span<const std::uint8_t> image, unsigned position);
RecallEffectWrite recallVolume(std::span<const std::uint8_t> image, unsigned minimum,
                               unsigned position, bool post);
RecallEffectWrite recallWah(std::span<const std::uint8_t> image, int low, int high, int position);
RecallEffectWrite delayFeedback(std::span<const std::uint8_t> image, unsigned position);
RecallEffectWrite delayLevel(std::span<const std::uint8_t> image, unsigned position);
RecallEffectWrite swellRamp(std::span<const std::uint8_t> image, unsigned position);
ArmInterpolation effectTweakInterval(std::span<const std::uint8_t> image, std::uint32_t table, unsigned position);
RecallEffectWrite modulationFeedback(unsigned position);
RecallEffectWrite oscillatorRate(unsigned period);
RecallEffectWrite rotaryDepth(std::span<const std::uint8_t> image, unsigned period, unsigned spread);
RecallEffectWrite chorusFlangerDepth(std::span<const std::uint8_t> image, unsigned slot, unsigned depth,
                                     unsigned period);
enum class ReverbParameter { Decay, Density, Diffusion, Level, Tone };

struct ReverbParameterWrites {
    RecallEffectWrite first;
    std::optional<RecallEffectWrite> second;
};

ReverbParameterWrites reverbParameterWrites(std::span<const std::uint8_t> image, ReverbParameter parameter,
                                            unsigned position, bool spring);

} // namespace pod
