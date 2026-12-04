#include "headless_arm.h"
#include "arm_parameter_timing.h"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>

namespace pod {
namespace {

constexpr std::uint32_t descriptors = 0x8001cd0c;
constexpr unsigned descriptorCount = 53;
constexpr std::uint32_t reportCount = 0x4000233f, servicedCount = 0x40002340, forceReport = 0x40002341;
constexpr std::uint32_t programValue = 0x40002343, programPending = 0x40002344, reportCursor = 0x40002345;
constexpr std::uint32_t preset = 0x40000a90;
constexpr std::uint32_t staging = 0x40001f94;
constexpr std::uint32_t midiToneScratch = 0x40002110;
constexpr std::array<std::uint8_t, 5> sysexPrefix{0xf0, 0, 1, 0x0c, 1};
constexpr unsigned portableSize = 71, nibbleCount = 2 * portableSize;
constexpr std::array<std::pair<unsigned, unsigned>, 5> halfScaleFields{{
    {0x12, 0x12}, {0x13, 0x13}, {0x14, 0x14}, {0x15, 0x16}, {0x16, 0x17},
}};
constexpr std::array<std::pair<unsigned, unsigned>, 4> copiedFields{{
    {0x17, 0x18}, {0x25, 0x26}, {0x27, 0x2c}, {0x28, 0x2e},
}};
constexpr std::array<std::pair<unsigned, unsigned>, 9> quarterScaleFields{{
    {0x19, 0x22}, {0x1a, 0x24}, {0x20, 0x27}, {0x21, 0x2a}, {0x22, 0x29},
    {0x23, 0x2b}, {0x24, 0x28}, {0x26, 0x2d}, {0x29, 0x2f},
}};

unsigned unpackPortablePreset(std::span<const std::uint8_t> record, RecallPreset& tone) {
    // 0x80014c60 overwrites the fields carried by the wire record. Scratch
    // fields belonging to other effect families survive the conversion.
    const auto copyLittleEndian = [&](unsigned target, unsigned source, unsigned width) {
        std::ranges::reverse_copy(record.subspan(source, width), tone.begin() + target);
    };
    std::copy_n(record.begin(), 9, tone.begin());
    for (unsigned offset = 9; offset < 16; ++offset)
        tone[offset] = record[offset] * 4;
    const auto depth = 255 * (96 - std::min<unsigned>(record[0x10], 96));
    tone[0x10] = depth / 96;
    tone[0x11] = record[0x11] * 4;
    for (const auto [target, source] : halfScaleFields)
        tone[target] = record[source] * 2;
    for (const auto [target, source] : copiedFields)
        tone[target] = record[source];
    for (const auto [target, source] : quarterScaleFields)
        tone[target] = record[source] * 4;
    tone[0x18] = tone[0x19];
    copyLittleEndian(0x1c, 0x1a, 4);
    switch (tone[0x28]) {
    case 2:
        tone[0x38] = record[0x30];
        copyLittleEndian(0x34, 0x31, 2);
        copyLittleEndian(0x36, 0x33, 2);
        break;
    case 5: case 9:
        copyLittleEndian(0x3e, 0x30, 2);
        tone[0x3c] = record[0x32] * 2;
        break;
    case 7: case 11:
        tone[0x32] = record[0x30] * 43;
        break;
    case 14:
        tone[0x39] = record[0x30] * 4;
        tone[0x3a] = tone[0x3b] = 1;
        break;
    case 6: case 10:
        break;
    default:
        copyLittleEndian(0x30, 0x30, 2);
        copyLittleEndian(0x2a, 0x32, 2);
        tone[0x2c] = record[0x34] * 2;
        copyLittleEndian(0x2e, 0x35, 2);
        break;
    }
    std::copy_n(record.begin() + 0x37, 16, tone.begin() + 0x40);
    constexpr std::array effectTicks{292u, 292u, 266u, 292u, 292u, 257u, 241u, 250u,
                                     292u, 263u, 247u, 256u, 292u, 292u, 263u, 292u};
    return effectTicks[tone[0x28]] + divisionTicks(depth, 96) + 2 * (record[0x10] <= 96);
}

unsigned encodeControl(unsigned converter, unsigned value) {
    switch (converter) {
    case 0: return value & 0x7f;
    case 0x80012648: return (value & 0xff) ? 127 : 0;
    case 0x80012678: return (value & 0xffff) / 2;
    case 0x80012684: return (value & 0xff) / 43 * 25;
    case 0x800126a0: return ((value / 6) >> 7) & 0x7f;
    case 0x800126b8: return (value / 6) & 0x7f;
    case 0x800126cc: return value < 16 ? value : 0;
    case 0x800126dc: return (value < 313 ? value : 312) * 104 / 256;
    case 0x800126fc: return (value & 0xffff) / 50;
    case 0x8001284c: return (value * 42 & 0xffff) >> 8;
    case 0x8001285c: return (int(value & 0xffff) - 100) / 22;
    case 0x80012874: return 127;
    case 0x80012878: return (value & 0xffff) / 25;
    default: throw std::runtime_error("Unsupported MIDI report converter");
    }
}

} // namespace

std::optional<MidiOutput> HeadlessArm::takeMidiStaging(bool dump) {
    const auto length = load(staging);
    if (load(staging + 4) >= length)
        return std::nullopt;
    const auto status = load(staging + 8, 1) & 0xf0;
    store(staging + 4, length, 4);
    if (dump ? length > MidiOutput::maxSize
             : !((status == 0xb0 && length == 3) || (status == 0xc0 && length == 2)))
        return std::nullopt;
    MidiOutput message{static_cast<std::uint8_t>(length), {}};
    readMemory(staging + 8, std::span{message.bytes}.first(length));
    return message;
}

std::optional<MidiOutput> HeadlessArm::nextMidiOutput() {
    if (serviceOutput)
        return std::exchange(serviceOutput, {});
    if (cpu && serviceActive())
        return takeMidiStaging(true);
    if (identityReply) {
        const auto reply = std::exchange(identityReply, {});
        return cpu ? takeMidiStaging(true) : reply;
    }
    if (midiDumpActive()) {
        if (cpu) {
            if (const auto prior = takeMidiStaging())
                return prior;
        }
        return nextMidiDump();
    }
    if (cpu) {
        // The original service stages one message. Consume it at the UART
        // boundary so foreground report generation shares the native clock.
        for (;;) {
            samplePanelRoutine(0x800129cc);
            if (load(staging + 4) >= load(staging))
                return std::nullopt;
            if (auto message = takeMidiStaging())
                return message;
        }
    }

    std::optional<MidiOutput> message;
    const auto channel = midiReceiveChannel() & 0xf;
    auto index = load(reportCursor, 1);
    if (!index) {
        if (load(programPending, 1)) {
            message = MidiOutput{2, {static_cast<std::uint8_t>(0xc0 | channel),
                                     static_cast<std::uint8_t>(load(programValue, 1) & 0x7f)}};
            store(programPending, 0, 1);
        }
        const auto pending = load(reportCount, 1);
        if (pending == load(servicedCount, 1))
            return message;
        store(servicedCount, pending, 1);
    }
    // 0x800129cc scans the descriptors in ROM order and parks at the next
    // pending CC while the single transmit staging slot is occupied.
    for (; index < descriptorCount; ++index) {
        const auto descriptor = load(descriptors + index * 4);
        const auto record = load(descriptor);
        if (!load(record, 1))
            continue;
        if (message) {
            // A collision at descriptor zero leaves the cursor at zero.
            // A fresh report then wakes the scan via the report counter.
            store(reportCursor, index, 1);
            return message;
        }
        message = MidiOutput{3, {static_cast<std::uint8_t>(0xb0 | channel),
                                 static_cast<std::uint8_t>(load(descriptor + 13, 1) & 0x7f),
                                 static_cast<std::uint8_t>(load(record + 1, 1) & 0x7f)}};
        store(record, 0, 1);
    }
    store(reportCursor, 0, 1);
    return message;
}

std::array<std::uint8_t, 71> HeadlessArm::portablePreset(const RecallPreset& tone, unsigned slot) {
    // 0x8001493c converts the live or saved 80-byte tone into the wire record.
    std::array<std::uint8_t, 71> record{};
    const auto copyBigEndian = [&](unsigned source, unsigned target, unsigned width) {
        const auto bytes = std::span{tone}.subspan(source, width);
        std::ranges::reverse_copy(bytes, record.begin() + target);
    };
    std::copy_n(tone.begin(), 9, record.begin());
    for (unsigned offset = 9; offset < 16; ++offset)
        record[offset] = tone[offset] / 4;
    record[0x10] = 96 - tone[0x10] * 96 / 255;
    record[0x11] = tone[0x11] / 4;
    for (const auto [source, target] : halfScaleFields)
        record[target] = tone[source] / 2;
    for (const auto [source, target] : copiedFields)
        record[target] = tone[source];
    for (const auto [source, target] : quarterScaleFields)
        record[target] = tone[source] / 4;
    copyBigEndian(0x1c, 0x1a, 4);
    switch (tone[0x28]) {
    case 2:
        record[0x30] = tone[0x38];
        copyBigEndian(0x34, 0x31, 2);
        copyBigEndian(0x36, 0x33, 2);
        break;
    case 5: case 9:
        copyBigEndian(0x3e, 0x30, 2);
        record[0x32] = tone[0x3c] / 2;
        break;
    case 7: case 11:
        record[0x30] = tone[0x32] / 43;
        break;
    case 14:
        record[0x30] = tone[0x39] / 4;
        break;
    case 6: case 10:
        break;
    default:
        copyBigEndian(0x30, 0x30, 2);
        copyBigEndian(0x2a, 0x32, 2);
        record[0x34] = tone[0x2c] / 2;
        copyBigEndian(0x2e, 0x35, 2);
        break;
    }
    std::copy_n(tone.begin() + 0x40, 16, record.begin() + 0x37);
    if (slot < programCount) {
        const auto row = 0x80023471 + 4 * slot;
        record[0x15] = load(row, 1);
        record[0x19] = slot == 0x11 || slot == 0x1d || slot == 0x20;
        const auto delay = load(0x8001d3fa + 2 * load(row + 1, 1), 2);
        record[0x20] = delay >> 8;
        record[0x21] = delay & 0xff;
        record[0x23] = load(row + 2, 1);
        record[0x25] = load(row + 3, 1);
    } else {
        std::copy_n(record.begin() + 0x1a, 4, record.begin() + 0x1e);
        record[0x23] = record[0x22];
        record[0x25] = record[0x24];
    }
    return record;
}

MidiOutput HeadlessArm::nextMidiDump() {
    const auto [kind, slot, reopenMenu] = *pendingDump;
    const bool bank = kind == DumpKind::Bank;
    const bool last = !bank || slot == programCount - 1;
    const bool indexed = kind == DumpKind::Indexed;
    const bool header = !bank || slot == 0;
    const auto expectedLength = nibbleCount + (header ? 8 + indexed : 0) + last;
    MidiOutput message{};
    if (cpu) {
        // This consumes the menu event on the first call and retries the same
        // callback on subsequent pulls. The callback reopens state 7 on completion.
        samplePanelRoutine(0x8001832c);
        const auto staged = takeMidiStaging(true);
        if (!staged || staged->size != expectedLength || midiMenuActive() != (last && reopenMenu))
            throw std::runtime_error("Unexpected original ARM MIDI dump staging");
        message = *staged;
        if (last && reopenMenu)
            samplePanelRoutine(0x8001826c);
    } else {
        RecallPreset tone;
        unsigned exportSlot = slot;
        if (bank || indexed) {
            tone = recallPresets->slots[slot].record;
            if (recallPresets->slots[slot].payload) {
                for (const auto offset : {0x1bu, 0x2du, 0x33u, 0x3du})
                    tone[offset] = load(midiToneScratch + offset, 1);
            }
        } else {
            readMemory(preset, tone);
            exportSlot = load(0x400023eb, 1); // Displayed slot used by 0x80015f04.
        }
        writeMemory(midiToneScratch, tone);
        const auto record = portablePreset(tone, exportSlot);
        if (header) {
            std::ranges::copy(sysexPrefix, message.bytes.begin());
            message.size = sysexPrefix.size();
            message.bytes[message.size++] = 1;
            message.bytes[message.size++] = bank ? 2 : indexed ? 0 : 1;
            if (indexed)
                message.bytes[message.size++] = slot;
            message.bytes[message.size++] = 0;
        }
        for (const auto byte : record) {
            message.bytes[message.size++] = byte >> 4;
            message.bytes[message.size++] = byte & 0xf;
        }
        if (last) {
            message.bytes[message.size++] = 0xf7;
            if (reopenMenu)
                enterMidiMenu(true);
        }
        midiDumpFilledEmptyStaging |= !load(staging);
        store(staging, message.size, 4);
        store(staging + 4, message.size, 4);
    }
    if (last)
        pendingDump.reset();
    else
        ++pendingDump->slot;
    return message;
}

void HeadlessArm::receiveOriginalExclusive(std::span<const std::uint8_t> message, bool presetOperation) {
    // The host supplies complete messages at the ingress boundary. Feed the
    // original receiver in the same 255-byte buffers used by its UART service.
    constexpr std::uint32_t event = 0x40003200;
    for (std::size_t offset = 0; offset < message.size(); offset += 255) {
        for (const auto byte : message.subspan(offset, std::min<std::size_t>(255, message.size() - offset)))
            samplePanelRoutine(0x80013db8, {byte});
        store(event + 4, 0, 4);
        samplePanelRoutine(0x8000bde0, {event});
        if (load(event + 4) == 6) {
            samplePanelRoutine(0x800132d4);
            if (presetOperation)
                samplePanelRoutine(0x80013ae0);
        }
    }
}

void HeadlessArm::receiveSystemExclusive(std::span<const std::uint8_t> message) {
    if (serviceActive()) {
        serviceExclusive(message);
        return;
    }
    if (midiDumpActive())
        return;
    if (load(0x400023ca, 1) == 4 && isServiceEntry(message)) {
        enterService(message);
        return;
    }
    constexpr std::array<std::uint8_t, 3> identitySuffix{6, 1, 0xf7};
    if (message.size() == 6 && message[0] == 0xf0 && message[1] == 0x7e &&
        std::ranges::equal(message.last(3), identitySuffix)) {
        const auto device = message[2];
        if (device > 0x7f || (!load(0x400023b5, 1) && device != midiReceiveChannel() && device != 0x7f))
            return;
        MidiOutput reply{17, {}};
        if (cpu) {
            receiveOriginalExclusive(message, false);
        } else {
            readMemory(0x80023458, std::span{reply.bytes}.first(reply.size));
            reply.bytes[2] = device;
            midiDumpFilledEmptyStaging |= !load(staging);
            store(staging, reply.size, 4);
            store(staging + 4, reply.size, 4);
        }
        identityReply = reply;
        return;
    }

    if (load(0x400023ca, 1) != 4 || message.size() < 8 ||
        !std::ranges::equal(message.first(sysexPrefix.size()), sysexPrefix) || message.back() != 0xf7)
        return;
    const auto command = message[5], scope = message[6];
    if (scope > 2 || command > 1)
        return;
    const bool indexed = scope == 0, bank = scope == 2;
    const auto slot = indexed ? message[7] : 0;
    if (indexed && slot >= programCount)
        return;
    const unsigned records = bank ? programCount : 1;
    std::array<std::uint8_t, programCount * portableSize> decoded;
    if (command == 0) {
        if (message.size() != 8 + unsigned(indexed))
            return;
    } else {
        const unsigned header = 8 + indexed;
        if (message.size() != header + records * nibbleCount + 1 || message[header - 1])
            return;
        const auto data = message.subspan(header, records * nibbleCount);
        if (std::ranges::any_of(data, [](auto byte) { return byte > 15; }))
            return;
        for (unsigned index = 0; index < records * portableSize; ++index)
            decoded[index] = (data[index * 2] << 4) | data[index * 2 + 1];
        for (unsigned index = 0; index < records; ++index)
            if (decoded[index * portableSize + 8] >= 32 || decoded[index * portableSize + 0x2e] >= 16)
                return;
    }

    if (cpu) {
        receiveOriginalExclusive(message, true);
        if (!load(0x4000034c))
            throw std::runtime_error("Original ARM did not queue the SysEx operation");
    }

    if (command == 0) {
        if (!cpu)
            advanceApplicationQueue(true);
        pendingDump = PendingDump{indexed ? DumpKind::Indexed : bank ? DumpKind::Bank : DumpKind::Current,
                                  unsigned(slot), false};
    } else if (cpu) {
        call(0x8001832c, {});
        if (bank)
            for (unsigned index = 0; index < programCount; ++index)
                call(0x8001832c, {});
        refreshScheduledPanel();
    } else {
        const auto queueTicks = advanceApplicationQueue(true);
        // The input boundary has already run the producer. Only the
        // consumer's wrap remains on the timed path.
        importSystemExclusive(std::span{decoded}.first(records * portableSize),
                              indexed ? std::optional<unsigned>(slot) : std::nullopt,
                              queueTicks - 3 * (load(0x40000354) == 0));
    }
}

void HeadlessArm::importSystemExclusive(std::span<const std::uint8_t> records, std::optional<unsigned> slot,
                                       unsigned queueTicks) {
    RecallPreset tone;
    readMemory(midiToneScratch, tone);
    if (records.size() != portableSize) {
        std::array<RecallPreset, programCount> bank;
        auto ticks = queueTicks;
        for (auto& entry : bank) {
            ticks += unpackPortablePreset(records.first(portableSize), tone);
            entry = tone;
            records = records.subspan(portableSize);
        }
        writeMemory(midiToneScratch, tone);
        storeImportedBank(bank, ticks);
        return;
    }
    const auto decodeTicks = unpackPortablePreset(records, tone);
    writeMemory(midiToneScratch, tone);
    applyImportedTone(tone, 702 + queueTicks + decodeTicks + 3 * slot.has_value());
    if (slot)
        importIndexedTone(*slot);
    advance(cycle + refreshNativeNormalDisplay());
}

unsigned HeadlessArm::ignoredMidiMenuTicks(const TimedControlEvent& event, bool omni) {
    // The dump handler at 0x80012528 returns one instruction earlier
    // than 0x800123b4 for an unhandled channel message.
    const auto adjustment = (omni ? 1u : 7u) - (load(0x400023ca, 1) == 7);
    if (event.kind == ControlEventKind::ProgramChange)
        return 564 + adjustment;
    unsigned index = 0;
    for (auto entry = 0x80022bc6u; const auto control = load(entry, 1); entry += 2, ++index)
        if (control == event.number)
            break;
    // Each nonmatching entry in the original CC normalizer takes nine ticks.
    return 673 + 9 * index + adjustment;
}

bool HeadlessArm::queueMidiCc(std::uint32_t descriptor, unsigned value) {
    const auto record = load(descriptor);
    const auto encoded = encodeControl(load(descriptor + 4) & ~1u, value) & 0xff;
    const bool changed = load(forceReport, 1) || encoded != load(record + 1, 1);
    if (changed)
        store(record, 1 | (encoded << 8), 2);
    store(reportCount, (load(reportCount, 1) + 1) & 0xff, 1);
    return changed;
}

bool HeadlessArm::reportPanelCc(unsigned control, unsigned value) {
    for (unsigned index = 0; index < descriptorCount; ++index) {
        const auto descriptor = load(descriptors + index * 4);
        if (load(descriptor + 13, 1) == control)
            return queueMidiCc(descriptor, value);
    }
    return false;
}

void HeadlessArm::reportProgram(unsigned program) {
    store(programValue, program, 1);
    store(programPending, 1, 1);
}

void HeadlessArm::reportAmplifierSettings(unsigned model) {
    // 0x80016354 forces this group, including identical values and the
    // Drive 2 report for model 4. The active preset holds the raw values.
    store(forceReport, 1, 1);
    reportPanelCc(12, model);
    if (model == 4)
        reportPanelCc(20, load(preset + 0x0a, 1));
    constexpr std::pair<unsigned, unsigned> controls[]{
        {13, 0x09}, {14, 0x0b}, {15, 0x0c}, {16, 0x0d}, {21, 0x0e}, {17, 0x0f},
        {24, 0x11}, {23, 0x10}, {73, 0x07}, {25, 0x00}, {26, 0x01}, {27, 0x02},
        {37, 0x25}, {38, 0x20}, {39, 0x24}, {40, 0x22}, {41, 0x21},
        {46, 0x16}, {47, 0x17}, {45, 0x14}, {44, 0x13}, {71, 0x27},
    };
    for (const auto [cc, offset] : controls)
        reportPanelCc(cc, load(preset + offset, 1));
    store(forceReport, 0, 1);
}

unsigned HeadlessArm::reportEffectSettings(unsigned slot) {
    // 0x80016560 forces the selector and groups used by this effect.
    // Delay and modulation enable reports use ordinary duplicate suppression.
    constexpr bool delay[]{false, false, false, false, true, true, true, true,
                           false, false, false, false, true, true, true, true};
    // Fixed instruction counts from 0x80016560 through the call's return.
    // Division and the two unforced enable reports add data-dependent ticks.
    constexpr std::array baseTicks{455u, 455u, 451u, 459u, 652u, 540u, 436u, 496u,
                                   469u, 357u, 261u, 311u, 667u, 667u, 499u, 671u};
    auto ticks = baseTicks[slot];
    const auto report = [&](unsigned cc, unsigned offset, unsigned width = 1) {
        const auto value = load(preset + offset, width);
        reportPanelCc(cc, value);
        return value;
    };
    store(forceReport, 1, 1);
    reportPanelCc(19, slot);
    switch (slot) {
    case 0: case 1: case 3: case 4: case 8: case 12: case 13: case 15:
        ticks += divisionTicks(report(51, 0x30, 2), 50, true);
        report(52, 0x2a);
        report(53, 0x2c);
        report(54, 0x2e, 2);
        break;
    case 2:
        ticks += !report(55, 0x38);
        ticks += divisionTicks(std::abs(int(report(56, 0x34, 2)) - 100), 22, true);
        ticks += divisionTicks(std::abs(int(report(57, 0x36, 2)) - 100), 22, true);
        report(1, 0x29);
        break;
    case 5: case 9:
        ticks += divisionTicks(report(58, 0x3e, 2), 25, true);
        report(59, 0x3c);
        break;
    case 7: case 11:
        ticks += divisionTicks(report(42, 0x32), 43, true);
        break;
    case 14:
        report(49, 0x39);
        break;
    }
    if (delay[slot]) {
        ticks += divisionTicks(report(30, 0x1c, 4), 6);
        ticks += divisionTicks(report(62, 0x1c, 4), 6);
        report(32, 0x19);
        report(34, 0x1a);
    }
    store(forceReport, 0, 1);
    ticks += 3 * reportPanelCc(28, load(preset + 0x03, 1));
    ticks += 3 * reportPanelCc(50, load(preset + 0x04, 1));
    return ticks;
}

} // namespace pod
