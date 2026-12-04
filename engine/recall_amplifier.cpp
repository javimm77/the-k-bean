#include "recall_amplifier.h"
#include "arm_parameter_timing.h"

#include <algorithm>
#include <stdexcept>

namespace pod {
namespace {

constexpr std::uint32_t romBase = 0x80009000, missing = 0xffffffff, wordMask = 0xffffff;
constexpr std::uint32_t modelRecords = 0x8001a850, modelDescriptors = 0x8001aed0;
constexpr std::uint32_t toneLists = 0x8001a8d0, toneDescriptors = 0x8001b20c;
constexpr std::uint32_t offsetLists = 0x8001aad0, offsetDescriptors = 0x8001b2cc;
constexpr unsigned suppressedWriteTicks = 7;
constexpr unsigned xWriteLaunchTicks = 145, xWriteReturnTicks = 133;

unsigned signedDivisionTicks(int dividend, unsigned divisor) {
    const auto bits = static_cast<std::uint32_t>(dividend);
    return divisionTicks(dividend < 0 ? 0u - bits : bits, divisor, true);
}

enum Control {
    model, bass, preBoost, volume, driveBoost, drive, volumeBoost, drive2,
    presenceBoost, lastModel, middle, presence, treble, writesEnabled, wahEnabled
};

std::uint32_t little(std::span<const std::uint8_t> bytes, std::size_t index, unsigned size) {
    if (index > bytes.size() || size > bytes.size() - index)
        throw std::runtime_error("Amplifier data lies outside the image or state");
    std::uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= std::uint32_t(bytes[index + i]) << (8 * i);
    return value;
}

class Amplifier {
public:
    Amplifier(std::span<const std::uint8_t> image, RecallAmplifierState& state,
              const AmplifierWrite* write = nullptr)
        : image(image), state(state), controls(state.controls), write(write) {
        if ((controls[writesEnabled] != 0) != (write != nullptr))
            throw std::runtime_error("Unexpected individual DSP write mode");
    }

    unsigned apply(const RecallAmplifierState::PresetFields& preset, bool wah);
    unsigned refresh();
    unsigned moveControl(AmplifierControl control, std::uint8_t value);
    unsigned setWah(bool enabled);

private:
    std::uint32_t rom(std::uint32_t address, unsigned size = 4) const {
        return little(image, address - romBase, size);
    }
    std::uint32_t get(std::uint32_t address) const {
        return little(state.words, address - state.wordsAddress, 4);
    }
    void put(std::uint32_t address, std::uint32_t value) {
        const auto index = address - state.wordsAddress;
        if (index > state.words.size() - 4)
            throw std::runtime_error("Amplifier descriptor points outside its state");
        for (unsigned i = 0; i < 4; ++i)
            state.words[index + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    void coefficient(std::uint32_t destination, std::uint32_t value) {
        put(0x4000029c + 4 * (destination - 0x140), value);
    }
    void writeX(unsigned prefix, std::uint32_t address, std::uint32_t value);
    void sendCoefficient(std::uint32_t address, std::uint32_t value);
    int interpolate(unsigned position, unsigned step, unsigned segments, std::uint32_t table,
                    unsigned width, bool isSigned = false);
    std::uint32_t shape(unsigned position, std::uint32_t table, std::uint32_t interpolation);
    void loadModel();
    void tone(unsigned knob, unsigned position);
    void offsets(unsigned knob, unsigned position);
    void callback(std::uint32_t address);
    void secondary(unsigned index);
    void updateDrive();
    void updatePresence();
    void updatePreBoost();
    void updateVolume();

    std::span<const std::uint8_t> image;
    RecallAmplifierState& state;
    decltype(RecallAmplifierState::controls)& controls;
    const AmplifierWrite* write;
    unsigned ticks = 0;
};

void Amplifier::writeX(unsigned prefix, std::uint32_t address, std::uint32_t value) {
    // 0x8000b8c4 through the first SPDR store and from the last byte back to its caller.
    (*write)(ticks + prefix + xWriteLaunchTicks, address, value);
    ticks = xWriteReturnTicks;
}

void Amplifier::sendCoefficient(std::uint32_t address, std::uint32_t value) {
    coefficient(address, value);
    if (write) {
        // Individual-coefficient wrapper at 0x80009428.
        writeX(16, address, value);
        ticks += 2;
    } else {
        ticks += suppressedWriteTicks;
    }
}

int Amplifier::interpolate(unsigned position, unsigned step, unsigned segments, std::uint32_t table,
                           unsigned width, bool isSigned) {
    const auto knot = [=, this](unsigned index) -> int {
        const auto value = rom(table + index * width, width);
        if (!isSigned)
            return static_cast<int>(value);
        return width == 1 ? static_cast<std::int8_t>(value) : static_cast<std::int16_t>(value);
    };
    // The four Thumb wrappers copy the knots into a word table before entering 0x8001214c.
    if (isSigned) {
        ticks += 16 + 24 * (segments + 1);
        for (unsigned index = 0; index <= segments; ++index)
            ticks += knot(index) < 0 ? (width == 1 ? 16 : 17) : 0;
    } else {
        ticks += 17 + 17 * (segments + 1);
    }
    const auto result = armInterpolate(position, step, segments, knot);
    ticks += result.ticks;
    return result.value;
}

std::uint32_t Amplifier::shape(unsigned position, std::uint32_t table,
                              std::uint32_t interpolation) {
    switch (interpolation) {
    case 0: return position;
    case 0x800122ad: return interpolate(position, 8, 16, table, 2);
    case 0x800121d9: return static_cast<std::uint32_t>(interpolate(position, 8, 16, table, 2, true)) & wordMask;
    default: throw std::runtime_error("Unknown amplifier interpolation callback");
    }
}

void Amplifier::loadModel() {
    // 0x80009940 unpacks each four-byte model record and conditionally writes its destinations.
    ticks += 14;
    auto entry = rom(modelRecords + 4 * controls[model]);
    for (auto id = rom(entry, 1); id != 0xff; id = rom(entry, 1)) {
        const auto value = (rom(entry + 1, 1) << 16) | (rom(entry + 2, 1) << 8) | rom(entry + 3, 1);
        const auto descriptor = rom(modelDescriptors + 4 * id);
        const auto stateAddress = rom(descriptor);
        const auto dspAddress = rom(descriptor + 4);
        ticks += 49;
        if (stateAddress != missing) {
            ticks += 3;
            put(stateAddress, value);
        }
        if (dspAddress != missing) {
            ticks += 10 + suppressedWriteTicks;
            coefficient(dspAddress, value);
        }
        entry += 4;
    }
}

void Amplifier::tone(unsigned knob, unsigned position) {
    // 0x800095ec dispatches both passes. 0x80009618 iterates the tone records.
    ticks += 10 + 18 + 5;
    auto entry = rom(toneLists + 16 * controls[model] + 4 * knob);
    for (auto id = rom(entry, 1); id != 0xff; id = rom(entry, 1)) {
        const auto descriptor = rom(toneDescriptors + 4 * id);
        const auto coarse = interpolate(position, 32, 8, entry + 1, 1);
        const auto method = rom(descriptor + 8);
        const auto multiplier = rom(descriptor + 12, 2);
        const auto value = shape(coarse, rom(descriptor + 4), method) * multiplier;
        const auto stateAddress = rom(descriptor);
        const auto dspAddress = rom(descriptor + 16);
        ticks += 48 + (method ? 12 : 0) + (multiplier == 1 ? 0 : 6);
        if (stateAddress != missing) {
            ticks += 4;
            put(stateAddress, value);
        }
        if (dspAddress != missing) {
            ticks += 13;
            sendCoefficient(dspAddress, value);
        }
        ticks += 5;
        callback(rom(descriptor + 20));
        put(0x40000340, descriptor);
        entry += 10;
        ticks += 10;
    }
    put(0x4000033c, entry);
    ticks += 3 + 7;
    offsets(knob, position);
    ticks += 3;
}

void Amplifier::offsets(unsigned knob, unsigned position) {
    // 0x80009730 checks all four slots and applies those controlled by this knob.
    ticks += 10;
    for (unsigned index = 0; index < 4; ++index) {
        ticks += 26;
        const auto entry = rom(offsetLists + 16 * controls[model] + 4 * index);
        put(0x40000344, entry + 1);
        if (rom(entry, 1) != knob) {
            ticks += 5;
            continue;
        }
        const auto descriptor = rom(offsetDescriptors + 4 * index);
        put(0x40000348, descriptor);
        const auto coarse = interpolate(position, 32, 8, entry + 1, 1, true);
        const auto method = rom(descriptor + 8);
        ticks += 33 + (method ? 12 : 0);
        const auto value = method ? shape(static_cast<std::uint8_t>(coarse), rom(descriptor + 4), method)
                                  : static_cast<std::uint32_t>(coarse) & wordMask;
        const auto destination = rom(descriptor);
        if (destination != missing) {
            ticks += 4;
            put(destination, value);
        }
        callback(rom(descriptor + 12));
        ticks += 5; // The increment and next range check follow the callback.
    }
    ticks += 4;
}

void Amplifier::callback(std::uint32_t address) {
    if (address)
        ticks += 5;
    switch (address) {
    case 0: break;
    case 0x80009521: {
        // The post-shaper mix uses a 32-bit product and unsigned division.
        const auto product = get(0x40000324) * get(0x40000270);
        ticks += 13 + divisionTicks(product, 128);
        sendCoefficient(0x154, product / 128);
        ticks += 2;
        break;
    }
    case 0x8000954d: updatePreBoost(); break;
    case 0x80009801: updateDrive(); break;
    case 0x800099b1: secondary(0); break;
    case 0x80009a31: secondary(1); break;
    case 0x80009a89: secondary(2); break;
    case 0x80009ae1: secondary(3); break;
    default: throw std::runtime_error("Unknown preset amplifier callback");
    }
}

void Amplifier::secondary(unsigned index) {
    constexpr std::array<std::uint32_t, 4> tables{0x8001a4a8, 0x8001a580, 0x8001a5a4, 0x8001a5ec};
    constexpr std::array<std::uint32_t, 4> destinations{0x142, 0x149, 0x14c, 0x14b};
    const auto sum = static_cast<std::int16_t>(get(0x40000278 + index * 4) + get(0x40000288 + index * 4));
    auto position = std::clamp<int>(sum, 0, 127);
    if (index == 0) {
        const auto bounded = std::clamp<int>(sum, 1000, 15000);
        const auto scaled = bounded / 64 * 139;
        ticks += 38 + (sum < 1000 ? 3 : 5 + (sum >= 15001))
                 + signedDivisionTicks(bounded, 64) + signedDivisionTicks(scaled, 256);
        position = scaled / 256;
    } else {
        ticks += 25 + (sum < 0 ? 2 : 4 + (sum >= 128));
    }
    sendCoefficient(destinations[index], interpolate(position, 8, 16, tables[index], 2) * 256);
    ticks += 3;
}

void Amplifier::updateDrive() {
    ticks += 36;
    int amount = static_cast<std::int16_t>(get(0x40000274));
    if (controls[model] == 4) {
        const auto scaled = amount * controls[drive2];
        ticks += 14 + signedDivisionTicks(scaled, 2) + signedDivisionTicks(scaled / 2, 126);
        amount = scaled / 2 / 126;
    }
    if (controls[driveBoost] == 1) {
        ticks += 9;
        amount += static_cast<int>(rom(0x8001acd0 + controls[model], 1));
    }
    amount = static_cast<std::int16_t>(amount + (controls[wahEnabled] ? 10 : -2));
    ticks += !controls[wahEnabled] + (amount > 102);
    amount = std::min(amount, 102);
    ticks += amount < 0 ? 12 : (amount < 96 ? 27 : 29) + 3 * signedDivisionTicks(amount, 24);
    const auto bank = std::max(amount, 0) / 24;
    const auto target = amount < 0 ? rom(0x8001ad6c + 4 * (-amount - 1))
        : rom(0x8001acf0 + 4 * (amount % 24 + (bank == 4 ? 24 : 0)));
    put(0x40000330, target);
    put(0x40000334, rom(0x8001ad9c + bank, 1));
    put(0x40000338, rom(0x8001ada4 + bank, 1));
    if (write) {
        // The drive latch at 0x8000945c uploads its three words before setting X:$16.
        writeX(9, 0x17, target);
        writeX(4, 0x19, get(0x40000334));
        writeX(4, 0x1b, get(0x40000338));
        writeX(3, 0x16, 0x7fffff);
        ticks += 2;
    } else {
        ticks += suppressedWriteTicks;
    }
    ticks += 3;
}

void Amplifier::updatePresence() {
    const auto upper = get(0x40000328);
    const auto lower = get(0x4000032c);
    if (controls[presenceBoost] == 1) {
        ticks += 12;
        sendCoefficient(0x157, upper);
        ticks += 3;
    } else {
        const auto span = upper - lower;
        ticks += 25 + divisionTicks(span, 255);
        sendCoefficient(0x157, lower + controls[presence] * (span / 255));
        ticks += 2;
    }
}

void Amplifier::updatePreBoost() {
    const bool enabled = controls[preBoost] == 1;
    ticks += enabled ? 13 : 11;
    sendCoefficient(0x144, enabled ? get(0x40000268) : 0);
    ticks += 2;
}

void Amplifier::updateVolume() {
    ticks += 23;
    auto gain = interpolate(controls[volume], 32, 8, 0x8001adac, 1) * get(0x4000026c);
    if (!controls[volumeBoost]) {
        ticks += 7 + divisionTicks(gain * 160, 256);
        gain = gain * 160 / 256;
    }
    put(0x40000298, gain);
    if (write)
        writeX(34, 0xe2, gain); // 0x8000b748 checks for a transition before the live write.
    ticks += 4;
}

unsigned Amplifier::apply(const RecallAmplifierState::PresetFields& preset, bool wah) {
    // 0x80010584 and its control setters. The enabled flags take an extra branch.
    ticks += 151 + (preset[0] != 0) + (preset[1] != 0) + (preset[2] != 0) + (preset[7] != 0) + wah;
    controls[model] = preset[8];
    controls[presence] = preset[14];
    updatePresence();
    controls[drive] = preset[9];
    tone(0, controls[drive]);
    controls[drive2] = preset[10];
    updateDrive();
    controls[bass] = preset[11];
    tone(1, controls[bass]);
    controls[middle] = preset[12];
    tone(2, controls[middle]);
    controls[treble] = preset[13];
    tone(3, controls[treble]);
    controls[volume] = preset[15];
    updateVolume();
    controls[presenceBoost] = preset[2] != 0;
    updatePresence();
    controls[preBoost] = preset[7] != 0;
    updatePreBoost();
    controls[driveBoost] = preset[0] != 0;
    updateDrive();
    controls[volumeBoost] = preset[1] != 0;
    updateVolume();
    controls[wahEnabled] = wah;
    updateDrive();
    return ticks;
}

unsigned Amplifier::refresh() {
    // 0x800094a0 includes clearing the four tone offsets.
    ticks += 46;
    if (controls[model] != controls[lastModel]) {
        ticks += 9;
        loadModel();
    }
    for (unsigned i = 0; i < 4; ++i)
        put(0x40000288 + 4 * i, 0);
    tone(0, controls[drive]);
    tone(1, controls[bass]);
    tone(2, controls[middle]);
    tone(3, controls[treble]);
    updatePresence();
    updateVolume();
    updatePreBoost();
    controls[lastModel] = controls[model];
    return ticks;
}

unsigned Amplifier::moveControl(AmplifierControl control, std::uint8_t value) {
    using enum AmplifierControl;
    constexpr std::array cache{drive, bass, middle, treble, volume, drive2, presence,
                               driveBoost, volumeBoost, presenceBoost, preBoost};
    const auto index = static_cast<unsigned>(control);
    controls[cache[index]] = value;
    if (control <= Treble) {
        ticks += 7;
        tone(index, value);
    } else {
        ticks += control >= DriveBoost ? 5 : 4;
        switch (control) {
        case Volume: case VolumeBoost: updateVolume(); break;
        case Drive2: case DriveBoost: updateDrive(); break;
        case Presence: case PresenceBoost: updatePresence(); break;
        case PreBoost: updatePreBoost(); break;
        default: throw std::runtime_error("Unknown live amplifier control");
        }
    }
    return ticks + 2;
}

unsigned Amplifier::setWah(bool enabled) {
    controls[wahEnabled] = enabled;
    updateDrive();
    return ticks;
}

} // namespace

unsigned applyRecallAmplifierPreset(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                                    const RecallAmplifierState::PresetFields& preset, bool wah) {
    return Amplifier(image, state).apply(preset, wah);
}

unsigned refreshRecallAmplifier(std::span<const std::uint8_t> image, RecallAmplifierState& state) {
    return Amplifier(image, state).refresh();
}

unsigned applyLiveAmplifierControl(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                                   AmplifierControl control, std::uint8_t value, const AmplifierWrite& write) {
    return Amplifier(image, state, &write).moveControl(control, value);
}

unsigned applyLiveAmplifierWah(std::span<const std::uint8_t> image, RecallAmplifierState& state,
                              bool enabled, const AmplifierWrite& write) {
    return Amplifier(image, state, &write).setWah(enabled);
}

} // namespace pod
