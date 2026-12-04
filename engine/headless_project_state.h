#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pod {

struct ProjectState {
    static constexpr std::size_t presetFlashSize = 0x14000, globalFlashSize = 0x2000, modelFlashSize = 0x4000;
    static constexpr std::size_t settingsSize = 0xe8;
    static constexpr std::size_t encodedSize = 32 + settingsSize + presetFlashSize + globalFlashSize + modelFlashSize + 4;

    std::array<std::uint8_t, settingsSize> settings{};
    std::array<std::uint16_t, 8> panelAdc{};
    std::array<std::uint8_t, 2> panelSelectors{};
    std::uint8_t route = 6, guitarJack = 0, pedal = 0, wah = 0;
    bool settingsDirty = false, midiSettingsPending = false;
    std::vector<std::uint8_t> presetFlash, globalFlash, modelFlash;
};

std::vector<std::uint8_t> encodeProjectState(const ProjectState& state);
ProjectState decodeProjectState(std::span<const std::uint8_t> bytes);

} // namespace pod
