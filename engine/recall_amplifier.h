#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>

namespace pod {

struct RecallAmplifierState {
    static constexpr std::uint32_t wordsAddress = 0x40000268;
    static constexpr std::uint32_t controlsAddress = 0x400022af;
    static constexpr std::uint32_t presetFieldsAddress = 0x40000a90;
    using PresetFields = std::array<std::uint8_t, 16>;

    // Include the firmware's tone-list cursors so the original ARM can resume.
    std::array<std::uint8_t, 0x34c - 0x268> words{};
    std::array<std::uint8_t, 15> controls{};
};

// Return the instruction count of the original routine with individual DSP writes suppressed.
unsigned applyRecallAmplifierPreset(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                                    const RecallAmplifierState::PresetFields& preset, bool wah);
unsigned refreshRecallAmplifier(std::span<const std::uint8_t> image, RecallAmplifierState& state);

// The callback starts an X write at the given tick offset and returns at its final SPI byte.
using AmplifierWrite = std::function<void(unsigned, std::uint32_t, std::uint32_t)>;
enum class AmplifierControl {
    Drive, Bass, Middle, Treble, Volume, Drive2, Presence, DriveBoost, VolumeBoost, PresenceBoost, PreBoost
};
unsigned applyLiveAmplifierControl(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                                   AmplifierControl control, std::uint8_t value, const AmplifierWrite& write);
unsigned applyLiveAmplifierWah(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                               bool enabled, const AmplifierWrite& write);

} // namespace pod
