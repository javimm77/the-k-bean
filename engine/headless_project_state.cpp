#include "headless_project_state.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace pod {
namespace {

constexpr std::array<std::uint8_t, 8> signature{'P', 'O', 'D', '2', 1, 0, 0, 0};

std::uint32_t crc32(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0xffffffff;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

void validate(const ProjectState& state) {
    const auto& settings = state.settings;
    if ((state.route != 4 && state.route != 6 && state.route != 12 && state.route != 14) ||
        state.guitarJack > 1 || state.wah > 1 ||
        !std::ranges::all_of(state.panelAdc, [](auto value) { return value <= 1023; }) ||
        !std::ranges::all_of(state.panelSelectors, [](auto value) { return value <= 15; }) ||
        (state.panelAdc[7] >= 512) != bool(state.route & 8) ||
        settings[0] > 3 || settings[1] > 1 || settings[2] > 1 || settings[3] >= 36 || settings[4] > 16 ||
        settings[0x18 + 8] >= 32 || settings[0x18 + 0x28] >= 16)
        throw std::runtime_error("Invalid project settings");
    if (state.presetFlash.size() != ProjectState::presetFlashSize ||
        state.globalFlash.size() != ProjectState::globalFlashSize ||
        state.modelFlash.size() != ProjectState::modelFlashSize)
        throw std::runtime_error("Invalid project flash lengths");
}

} // namespace

std::vector<std::uint8_t> encodeProjectState(const ProjectState& state) {
    validate(state);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(ProjectState::encodedSize);
    const auto append = [&](std::span<const std::uint8_t> data) {
        bytes.insert(bytes.end(), data.begin(), data.end());
    };
    append(signature);
    append(std::array{state.route, state.guitarJack, state.pedal, state.wah, state.panelSelectors[0],
                      state.panelSelectors[1], std::uint8_t(state.settingsDirty), std::uint8_t(state.midiSettingsPending)});
    for (const auto position : state.panelAdc)
        append(std::array{std::uint8_t(position), std::uint8_t(position >> 8)});
    append(state.settings);
    append(state.presetFlash);
    append(state.globalFlash);
    append(state.modelFlash);
    const auto crc = crc32(bytes);
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(crc >> shift);
    return bytes;
}

ProjectState decodeProjectState(std::span<const std::uint8_t> bytes) {
    if (bytes.size() != ProjectState::encodedSize || !std::ranges::equal(bytes.first(signature.size()), signature))
        throw std::runtime_error("Unsupported project state format or length");
    const auto checksum = bytes.last<4>();
    const auto expected = std::uint32_t(checksum[0]) | (std::uint32_t(checksum[1]) << 8) |
                          (std::uint32_t(checksum[2]) << 16) | (std::uint32_t(checksum[3]) << 24);
    if (crc32(bytes.first(bytes.size() - checksum.size())) != expected)
        throw std::runtime_error("Invalid project state checksum");
    bytes = bytes.subspan(signature.size());
    if (bytes[6] > 1 || bytes[7] > 1)
        throw std::runtime_error("Invalid project state flags");
    ProjectState state;
    state.route = bytes[0];
    state.guitarJack = bytes[1];
    state.pedal = bytes[2];
    state.wah = bytes[3];
    state.panelSelectors = {bytes[4], bytes[5]};
    state.settingsDirty = bytes[6];
    state.midiSettingsPending = bytes[7];
    bytes = bytes.subspan(8);
    for (auto& position : state.panelAdc) {
        position = bytes[0] | (std::uint16_t(bytes[1]) << 8);
        bytes = bytes.subspan(2);
    }
    std::ranges::copy(bytes.first(state.settings.size()), state.settings.begin());
    bytes = bytes.subspan(state.settings.size());
    for (const auto [region, length] : {std::pair{&state.presetFlash, ProjectState::presetFlashSize},
                                       {&state.globalFlash, ProjectState::globalFlashSize},
                                       {&state.modelFlash, ProjectState::modelFlashSize}}) {
        const auto data = bytes.first(length);
        region->assign(data.begin(), data.end());
        bytes = bytes.subspan(length);
    }
    validate(state);
    return state;
}

} // namespace pod
