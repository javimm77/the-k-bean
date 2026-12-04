#include "recall_effects.h"
#include "arm_parameter_timing.h"

#include <algorithm>
#include <stdexcept>

namespace pod {
namespace {

class EffectRom {
public:
    explicit EffectRom(std::span<const std::uint8_t> bytes) : bytes(bytes) {}

    std::uint32_t read(std::uint32_t address, unsigned width = 4) const {
        constexpr std::uint32_t base = 0x80009000;
        const auto offset = address - base;
        if (offset > bytes.size() || width > bytes.size() - offset)
            throw std::runtime_error("Effect table lies outside the ARM image");
        return little(bytes.subspan(offset, width));
    }

    static std::uint32_t little(std::span<const std::uint8_t> bytes) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < bytes.size(); ++i)
            value |= std::uint32_t(bytes[i]) << (i * 8);
        return value;
    }

    ArmInterpolation interpolate(std::uint32_t table, unsigned width, unsigned position, unsigned step,
                                 bool signedWords = false, unsigned segments = 8) const {
        const auto knot = [&](unsigned index) {
            const auto value = read(table + index * width, width);
            if (!signedWords)
                return static_cast<int>(value);
            return static_cast<int>((value & 0xffffff) ^ 0x800000) - 0x800000;
        };
        return armInterpolate(position, step, segments, knot);
    }

private:
    std::span<const std::uint8_t> bytes;
};

RecallEffectWrite reverbWrite(const EffectRom& rom, std::uint32_t table, unsigned position) {
    const auto result = rom.interpolate(table + 4, 4, position, 32, true);
    return {rom.read(table), std::uint32_t(result.value) & 0xffffff, result.ticks};
}

} // namespace

RecallEffectWrite gateDecay(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001bb44, 4, position, 32, true);
    return {0x13, std::uint32_t(curve.value) & 0xffffff, curve.ticks};
}

RecallEffectWrite gateThreshold(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001bb20, 4, position, 32, true);
    return {0x10, std::uint32_t(curve.value) & 0xffffff, curve.ticks};
}

RecallEffectWrite recallAirGain(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001b4a0, 2, position, 32);
    return {0xd9, std::uint32_t(curve.value) << 8, curve.ticks};
}

RecallEffectWrite recallVolume(std::span<const std::uint8_t> image, unsigned minimum,
                               unsigned position, bool post) {
    const auto product = position * (255 - minimum);
    const auto value = minimum + product / 255;
    const auto curve = EffectRom(image).interpolate(post ? 0x8001ce30 : 0x8001ce54, 2, value, 16, false, 16);
    // 0x800122ac copies 17 unsigned halfwords into the interpolation workspace.
    constexpr unsigned halfwordTableTicks = 17 + 17 * 17;
    return {0xe6, std::uint32_t(curve.value) << 8,
            divisionTicks(product, 255, true) + halfwordTableTicks + curve.ticks};
}

RecallEffectWrite recallWah(std::span<const std::uint8_t> image, int low, int high, int position) {
    const auto product = position * (high - low);
    const auto value = low + product / 255;
    const auto curve = EffectRom(image).interpolate(0x8001ce78, 2, value, 16, false, 16);
    constexpr unsigned halfwordTableTicks = 17 + 17 * 17;
    return {0xf4, std::uint32_t(curve.value) << 8,
            divisionTicks(static_cast<unsigned>(product < 0 ? -product : product), 255, true) +
            halfwordTableTicks + curve.ticks};
}

RecallEffectWrite delayFeedback(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001bac4, 2, position, 32);
    return {0xda, std::uint32_t(curve.value) << 8, curve.ticks};
}

RecallEffectWrite delayLevel(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001bad8, 2, position, 32);
    return {0xee, std::uint32_t(curve.value) << 8, curve.ticks};
}

RecallEffectWrite swellRamp(std::span<const std::uint8_t> image, unsigned position) {
    const auto curve = EffectRom(image).interpolate(0x8001baf8, 2, position, 32);
    return {0x122, std::uint32_t(curve.value), curve.ticks};
}

ArmInterpolation effectTweakInterval(std::span<const std::uint8_t> image, std::uint32_t table, unsigned position) {
    return EffectRom(image).interpolate(table, 2, position, 32);
}

RecallEffectWrite modulationFeedback(unsigned position) {
    const auto control = static_cast<int>(position / 2);
    const auto word = control < 63 ? 0x8c5600 + 0x1d600 * control : 0x1d600 * (control - 64);
    return {0x105, std::uint32_t(word) & 0xffffff, divisionTicks(position, 2, true) + (control < 63 ? 2u : 0u)};
}

RecallEffectWrite oscillatorRate(unsigned period) {
    return {0x100, period ? 536'870 / period : 0, divisionTicks(536'870, period)};
}

RecallEffectWrite rotaryDepth(std::span<const std::uint8_t> image, unsigned period, unsigned spread) {
    const auto offset = static_cast<int>(period) - 100;
    const auto position = static_cast<std::uint16_t>(offset / 29);
    const auto curve = EffectRom(image).interpolate(0x8001baec, 1, position, 10, false, 10);
    const auto product = static_cast<unsigned>(curve.value) * ((spread >> 2) + 5);
    return {0x101, (product / 256) << 13,
            divisionTicks(static_cast<unsigned>(offset < 0 ? -offset : offset), 29, true) +
            curve.ticks + divisionTicks(product, 256)};
}

RecallEffectWrite chorusFlangerDepth(std::span<const std::uint8_t> image, unsigned slot, unsigned depth,
                                     unsigned period) {
    // Count the ARM depth calculation at 0x8000ee40 before the optional SHI call.
    unsigned ticks = 20 + (depth > 255);
    depth = std::min(255u, depth);
    if (period < 3250) {
        // Instruction counts for the effect-ID comparisons in each Chorus and Flanger slot.
        constexpr std::array<unsigned, 16> idTicks{9, 23, 0, 27, 11, 0, 0, 0, 7, 0, 0, 0, 13, 15, 0, 19};
        if (!idTicks[slot])
            return {0x40002298, depth, ticks + 28};
        const bool chorus = slot == 0 || slot == 4 || slot == 8 || slot == 12;
        const auto curve = EffectRom(image).interpolate(chorus ? 0x8001b854 : 0x8001b860, 1, period / 51, 8);
        const auto product = depth * static_cast<unsigned>(curve.value);
        constexpr unsigned byteTableTicks = 17 + 17 * 9;
        ticks += idTicks[slot] + (chorus ? 23 : 22) + divisionTicks(period, 51, true)
                 + byteTableTicks + curve.ticks + divisionTicks(product, 256);
        depth = product / 256;
    }
    return {0x40002298, depth, ticks};
}

ReverbParameterWrites reverbParameterWrites(std::span<const std::uint8_t> image, ReverbParameter parameter,
                                            unsigned position, bool spring) {
    const EffectRom rom(image);
    // The index follows the preset and cache order, with wet level before tone.
    constexpr std::array roomTables{0x8001cf28u, 0x8001cf78u, 0x8001cfa0u, 0x8001cfc8u, 0x8001cf50u};
    constexpr std::array springTables{0x8001cff0u, 0x8001d040u, 0x8001d068u, 0x8001d090u, 0x8001d0b8u};
    const auto index = static_cast<unsigned>(parameter);
    ReverbParameterWrites writes{reverbWrite(rom, (spring ? springTables : roomTables)[index], position), {}};
    if (spring && parameter == ReverbParameter::Decay)
        writes.second = reverbWrite(rom, 0x8001d018, position);
    return writes;
}

} // namespace pod
