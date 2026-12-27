#include "headless_arm.h"
#include "arm_parameter_timing.h"
#include "controller_dsp.h"
#include "recall_amplifier.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>

namespace pod {
namespace {

constexpr std::uint32_t flashBase = 0x80000000, armBase = 0x80009000, armEnd = 0x80023aa0;
constexpr std::uint32_t sram = 0x40000000, normalReady = 0x80018498, txWait = 0x8001a140;
constexpr std::uint32_t callReturn = 0x40003d00, callStack = 0x40003f00;
constexpr std::uint32_t uart0 = 0xe000c000, uart1 = 0xe0010000, timer1Count = 0xe0008008;
constexpr std::uint32_t spiStatus = 0xe0020004, spiData = 0xe0020008, gpio = 0xe0028000;
constexpr std::uint32_t spiDivider = 0xe002000c, timer1Prescale = timer1Count + 4;
constexpr std::uint32_t spiPoll = 0x80015168, delaySubtract = 0x8000f9be;
constexpr std::uint32_t gainFade = 0x8000b638, gainFadeReturn = 0x8000b60f;
constexpr std::uint32_t shiTransfer = 0x8000ba34, shiEnabled = 0x400022d8;
constexpr std::uint32_t packedStream = 0x8000ad64;
constexpr std::array<std::uint32_t, 3> cabinetReturns{0x8000ae5d, 0x8000ae71, 0x8000ae79};
constexpr std::uint32_t amplifierApply = 0x80010584, amplifierApplyReturn = 0x80010787;
constexpr std::uint32_t amplifierRefresh = 0x800094a0, amplifierRefreshReturn = 0x80009ced;
constexpr std::uint32_t liveAmplifierSetup = 0x80010768, liveAmplifierUpload = 0x80009ce0;
constexpr std::uint32_t reverbApply = 0x800106f4, reverbApplyReturn = 0x8001078f;
constexpr std::uint32_t reverbRefresh = 0x80014890, reverbRefreshReturn = 0x800107bb;
constexpr std::uint32_t effectApply = 0x800108e4, effectApplyReturn = 0x80010a21;
constexpr std::uint32_t gateCache = 0x80010634, gateCacheReturn = 0x8001078b;
constexpr std::uint32_t gateApply = 0x8000f470, gateApplyReturn = 0x800107bf;
constexpr std::uint32_t pedalCache = 0x80010668, pedalCacheReturn = 0x80010793;
constexpr std::uint32_t pedalApply = 0x800144fc, pedalApplyReturn = 0x8001079b;
constexpr std::uint32_t delayOffsetApply = 0x8000e8f0, delayFeedbackApply = 0x8000e834, delayLevelApply = 0x8000e868;
constexpr std::uint32_t chorusApply = 0x8000e7bc, rotaryApply = 0x8000e984, tremoloApply = 0x8000eb34;
constexpr std::uint32_t compressorApply = 0x8000e810, swellApply = 0x8000eaa0;
constexpr std::uint32_t effectTransition = 0x400022d6, delayEnabled = 0x4000230f, modulationEnabled = 0x40002314;
constexpr std::uint32_t delayFeedbackControl = 0x40002310, delayLevelControl = 0x40002311;
constexpr std::uint32_t effectWriteGate = 0x4000231b, pendingEffectSlot = 0x40002312;
constexpr std::uint32_t activeEffectSlot = 0x40002313, activeEffectDescriptor = 0x40000a60;
constexpr std::uint32_t effectStreamCache = 0x40000a6c, swellEnabled = 0x40002318, stereoEffects = 0x40002317;
constexpr std::uint32_t directRoute = 0x40002325, stereoRoute = 0x40002326, cabinetBank = 0x4000050c;
constexpr std::uint32_t modulationWet = 0x40000a74, modulationDry = 0x40000a70;
constexpr std::uint32_t delayOffset = 0x40000a64, delayWet = 0x40000a68;
constexpr std::uint32_t delayStereoBit = 0x4000, modulationStereoBits = 0x808, modulationTypeBits = 0x460;
constexpr std::uint32_t swellBit = 0x100, effectTransitionBit = 0x10;
constexpr std::uint32_t rotaryFastPeriod = 0x400022a0, rotarySlowPeriod = 0x400022a2;
constexpr std::uint32_t rotaryTargetPeriod = 0x400022a4, rotaryFastSelected = 0x40002316;
constexpr std::uint32_t tremoloPeriod = 0x400022a8, tremoloMix = 0x4000231a;
constexpr std::uint32_t compressorRatio = 0x4000230e, swellRampControl = 0x40002319;
constexpr unsigned nineHalfwordTableTicks = 17 + 17 * 9;
enum class PresetEffectFamily { DelayOnly, Chorus, Rotary, Tremolo, Compressor, Swell };
struct PresetEffectRoute {
    unsigned dispatchTicks;
    PresetEffectFamily family;
    bool delayFirst;
};

// The Thumb dispatcher at 0x80010926 shares the delay routine with every effect family.
constexpr std::array<PresetEffectRoute, 16> presetEffectRoutes{{
    {5, PresetEffectFamily::Chorus, true}, {5, PresetEffectFamily::Chorus, true},
    {7, PresetEffectFamily::Rotary, true}, {9, PresetEffectFamily::Chorus, true},
    {11, PresetEffectFamily::Chorus, false}, {13, PresetEffectFamily::Tremolo, false},
    {29, PresetEffectFamily::DelayOnly, true}, {15, PresetEffectFamily::Compressor, false},
    {17, PresetEffectFamily::Chorus, true}, {19, PresetEffectFamily::Tremolo, true},
    {29, PresetEffectFamily::DelayOnly, true}, {21, PresetEffectFamily::Compressor, false},
    {24, PresetEffectFamily::Chorus, false}, {24, PresetEffectFamily::Chorus, false},
    {26, PresetEffectFamily::Swell, false}, {28, PresetEffectFamily::Chorus, false},
}};
constexpr PresetEffectRoute unrecognizedEffectRoute{29, PresetEffectFamily::DelayOnly, true};

bool usesChorusTempo(unsigned slot) {
    return slot == 0 || slot == 1 || slot == 3 || slot == 8;
}
constexpr std::uint32_t factoryPresets = 0x8001be70, livePreset = 0x40000a90;
constexpr std::uint32_t presetRead = 0x80012028, presetReadReturn = 0x800112b1;
constexpr std::uint32_t presetScratch = 0x40000dac, activePresetSnapshot = 0x40000470;
constexpr std::uint32_t presetEdited = 0x40000a79, manualMode = 0x40000a7a, activeChannel = 0x40000a7b;
constexpr std::uint32_t panelEdited = 0x400023e7, panelChannel = 0x400023eb, panelGate = 0x400023ed;
constexpr std::uint32_t panelTempo = 0x400022aa, lastTapTimestamp = 0x40000b70, delayMilliseconds = 0x40000b74;
constexpr std::uint32_t ledRecords = 0x400009d8;
constexpr std::uint32_t presetFlashBase = 0x80065000, globalFlashBase = 0x8007d000;
constexpr std::uint32_t modelFlashBase = 0x80079000, defaultsMenu = 0x400022ce;
constexpr std::uint32_t saveMode = 0x40002401, saveDestination = 0x4000217c;
constexpr std::uint32_t manualPreset = 0x40000ae0;
constexpr std::uint32_t liveSettings = 0x40000a78;
constexpr std::uint32_t initializeDsp = 0x80010a44, cabinetTuningHandler = 0x8000ab88, serviceHandler = 0x800196fc;
constexpr unsigned globalSnapshotSize = 512;
constexpr unsigned presetSnapshotSize = 0x4000, compactPresetSize = 112;
constexpr std::uint32_t featureShadow = 0x400005c4, reverbControls = 0x400023d8;
constexpr std::uint32_t applicationQueue = 0x4000034c;
constexpr std::uint32_t queueBatchThreshold = 0x40002178;
constexpr std::uint32_t midiCcSuppressed = 0x40002342;
constexpr std::uint32_t receiveMidiChannel = 0x400023b1, receiveMidiOmni = 0x400023b5;

struct LiveAmplifierControl {
    unsigned cc;
    AmplifierControl control;
    unsigned presetOffset, entryTicks, manualMidiEntryTicks, tailTicks;
    bool clearsOverlay;
};

// 0x80012914 searches the MIDI descriptors before invoking the setter. The
// entry counts end at the coefficient routine. Manual MIDI is injected at the
// decoded event boundary in 0x800182b8. The tails include panel dispatch.
constexpr std::array liveAmplifierControls{
    LiveAmplifierControl{13, AmplifierControl::Drive,         0x09, 1149, 1149, 335, true},
    LiveAmplifierControl{14, AmplifierControl::Bass,          0x0b,  986, 1121, 335, true},
    LiveAmplifierControl{15, AmplifierControl::Middle,        0x0c, 1257, 1203, 335, true},
    LiveAmplifierControl{16, AmplifierControl::Treble,        0x0d, 1518, 1293, 335, true},
    LiveAmplifierControl{17, AmplifierControl::Volume,        0x0f, 1060, 1177, 335, true},
    LiveAmplifierControl{20, AmplifierControl::Drive2,        0x0a, 1181, 1172, 151, false},
    LiveAmplifierControl{21, AmplifierControl::Presence,      0x0e, 1319, 1247, 150, false},
    LiveAmplifierControl{25, AmplifierControl::DriveBoost,    0x00, 1261, 1270, 336, true},
    LiveAmplifierControl{26, AmplifierControl::VolumeBoost,   0x01, 1412, 1394, 336, true},
    LiveAmplifierControl{27, AmplifierControl::PresenceBoost, 0x02, 1339, 1312, 336, true},
    LiveAmplifierControl{73, AmplifierControl::PreBoost,      0x07, 1085, 1211, 150, false},
};

constexpr std::uint32_t memMap = 0xe01fc040, pllStatus = 0xe01fc088, adcData = 0xe0034004;
constexpr std::uint32_t vicSelect = 0xfffff00c, vicEnable = 0xfffff010, vicEnableClear = 0xfffff014;
constexpr std::uint32_t vicVector = 0xfffff030, vicDefault = 0xfffff034;
constexpr std::uint32_t vicSlotVector = 0xfffff100, vicSlotControl = 0xfffff200;
constexpr std::uint32_t ready = 1 << 24, select = 1 << 10, reset = 1 << 16;
constexpr std::array<std::uint32_t, 12> mmioPages{
    0xe0000000, 0xe0004000, 0xe0008000, uart0, uart1,
    0xe0020000, gpio, 0xe002c000, 0xe0034000, 0xe01fc000, 0xffe00000, 0xfffff000,
};

[[noreturn]] void fail(const char* message, std::uint32_t value) {
    std::ostringstream error;
    error << message << " (0x" << std::hex << value << ')';
    throw std::runtime_error(error.str());
}

std::uint32_t littleWord(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return std::uint32_t(bytes[offset]) | (std::uint32_t(bytes[offset + 1]) << 8) |
           (std::uint32_t(bytes[offset + 2]) << 16) | (std::uint32_t(bytes[offset + 3]) << 24);
}

unsigned littleHalfword(const RecallPreset& preset, std::size_t offset) {
    return unsigned(preset[offset]) | (unsigned(preset[offset + 1]) << 8);
}

constexpr std::array<std::array<unsigned, 3>, 11> compactFields{{
    {0x08, 0x01, 13}, {0x15, 0x0f, 5}, {0x1a, 0x15, 1}, {0x1c, 0x17, 3},
    {0x20, 0x1e, 5}, {0x26, 0x24, 7}, {0x2e, 0x2b, 5}, {0x34, 0x30, 4},
    {0x39, 0x35, 1}, {0x3c, 0x38, 1}, {0x3e, 0x39, 18},
}};
constexpr std::array<std::array<unsigned, 2>, 4> compactFlags{{
    {0x25, 0x23}, {0x38, 0x34}, {0x3a, 0x36}, {0x3b, 0x37},
}};

void decodeCompactPreset(std::span<const std::uint8_t> payload, RecallPreset& preset) {
    // 0x80014e38 expands packed flags and updates only the encoded fields.
    for (unsigned index = 0; index < 8; ++index)
        preset[index] = (payload[0] >> (7 - index)) & 1;
    for (const auto [dest, source, count] : compactFields)
        std::copy_n(payload.begin() + source, count, preset.begin() + dest);
    preset[0x1f] = 0; // 0x8000a990 zero-extends the stored 24-bit delay offset.
    for (const auto [dest, source] : compactFlags)
        preset[dest] = payload[source] != 0;
}

unsigned compactBooleanCount(std::span<const std::uint8_t> payload) {
    return std::ranges::count_if(compactFlags, [payload](const auto& field) { return payload[field[1]] != 0; });
}

std::array<std::uint8_t, compactPresetSize> encodeCompactPreset(const RecallPreset& preset) {
    std::array<std::uint8_t, compactPresetSize> payload{};
    std::fill(payload.begin() + 0x4b, payload.end(), 0xff);
    for (unsigned index = 0; index < 8; ++index)
        payload[0] |= (preset[index] != 0) << (7 - index);
    for (const auto [source, dest, count] : compactFields)
        std::copy_n(preset.begin() + source, count, payload.begin() + dest);
    for (const auto [source, dest] : compactFlags)
        payload[dest] = preset[source] != 0;
    return payload;
}

void putWord(std::span<std::uint8_t> bytes, unsigned offset, std::uint32_t value) {
    for (unsigned index = 0; index < 4; ++index)
        bytes[offset + index] = value >> (8 * index);
}

constexpr unsigned modelRegionSize = 0x2000, modelRecordSize = 60;
struct ModelRegion {
    unsigned kind, offset, stride, slots, workSize;
    std::uint32_t state, descriptor, work, factory;
};
constexpr ModelRegion ampDefaults{0x41, 0, 0x800, 32, 22, 0x400003d8, 0x8001b2dc, 0x40000b30, 0x80023198};
constexpr ModelRegion effectDefaults{0x45, 0x2000, 0x400, 16, 24, 0x40000408, 0x8001b2f8, 0x40000b48, 0x8001bcf0};
constexpr std::array ampFields{
    0x23u, 0x1fu, 0x3fu, 0x27u, 0x18u, 0x21u, 0x19u, 0x22u, 0x1au, 0x24u, 0x29u,
    0x26u, 0x38u, 0x39u, 0x3au, 0x3cu, 0x3du, 0x25u, 0x2eu, 0x2fu, 0x2bu, 0x2cu,
};
constexpr std::array ampFlags{1u, 4u, 6u, 8u};

std::array<std::uint8_t, 22> decodeModelDefaults(bool effect, std::span<const std::uint8_t> payload) {
    std::array<std::uint8_t, 22> work{};
    if (effect) {
        std::copy_n(payload.begin(), 11, work.begin());
        std::copy_n(payload.begin() + 11, 10, work.begin() + 12);
        work[13] = work[13] != 0;
    } else {
        std::copy_n(payload.begin(), ampFields.size(), work.begin());
        for (const auto index : ampFlags)
            work[index] = work[index] != 0;
    }
    return work;
}

std::array<std::uint8_t, modelRecordSize> encodeModelDefaults(bool effect, std::span<const std::uint8_t> work) {
    std::array<std::uint8_t, modelRecordSize> payload;
    payload.fill(0xff);
    if (effect) {
        std::copy_n(work.begin(), 11, payload.begin());
        std::copy_n(work.begin() + 12, 10, payload.begin() + 11);
        payload[12] = payload[12] != 0;
    } else {
        std::copy_n(work.begin(), ampFields.size(), payload.begin());
        for (const auto index : ampFlags)
            payload[index] = payload[index] != 0;
    }
    return payload;
}

struct FlashSelection {
    unsigned offset = 0, scanTicks = 0;
};

FlashSelection scanFlashRegion(std::span<const std::uint8_t> region, unsigned stride) {
    // 0x8000a21c starts with the first snapshot and a generation threshold of zero.
    FlashSelection selected;
    unsigned generation = 0;
    for (unsigned offset = 0; offset < region.size(); offset += stride) {
        const auto snapshot = region.subspan(offset, stride);
        const auto header = littleWord(snapshot, 0);
        if (header == 0xffffffff)
            continue;
        selected.scanTicks += 5;
        if ((header >> 8) <= generation)
            continue;
        std::uint32_t sum = 0;
        for (unsigned word = 8; word < stride; word += 4)
            sum += littleWord(snapshot, word);
        selected.scanTicks += 7 + 8 * (stride / 4);
        if ((sum & 0xffffff) == (littleWord(snapshot, 4) >> 8)) {
            selected.offset = offset;
            generation = header >> 8;
            selected.scanTicks += 2;
        }
    }
    return selected;
}

unsigned commitFlashRecords(std::span<std::uint8_t> region, unsigned stride, unsigned kind,
                            unsigned slot, unsigned slots, unsigned width, std::span<const std::uint8_t> payload) {
    const auto [current, scanTicks] = scanFlashRegion(region, stride);
    const auto active = region.subspan(current, stride);
    const auto header = littleWord(active, 0);
    unsigned index = current, skipped = 0;
    bool erase = false;
    constexpr unsigned sectorSize = 0x1000;
    for (;;) {
        const auto candidate = region.subspan(index, stride);
        if (std::ranges::all_of(candidate, [](std::uint8_t byte) { return byte == 0xff; }))
            break;
        if (index / sectorSize != current / sectorSize) {
            erase = true;
            const auto sector = index - index % sectorSize;
            std::ranges::fill(region.subspan(sector, std::max(sectorSize, stride)), 0xff);
            break;
        }
        if (index != current)
            ++skipped;
        index = (index + stride) % region.size();
        if (index == current)
            fail("No writable flash snapshot", kind);
    }
    const auto target = region.subspan(index, stride);
    if (index != current)
        std::ranges::copy(active.subspan(8, slots * width), target.begin() + 8);
    std::ranges::copy(payload, target.begin() + 8 + slot * width);
    std::uint32_t sum = 0;
    for (unsigned offset = 8; offset < stride; offset += 4)
        sum += littleWord(target, offset);
    putWord(target, 4, (sum << 8) | kind);
    putWord(target, 0, header == 0xffffffff ? 0u : header + 0x100);

    // Counts through 0x8000a500 with the NOR bus operations handled by the
    // board model. They include the scan, slot copies and checksum, and
    // exclude wait states inside a physical NOR chip.
    const bool append = header != 0xffffffff;
    unsigned ticks;
    switch (kind) {
    case 0x41: ticks = append ? 17'898 : 10'637; break;
    case 0x45: ticks = append ? 9'406 : 5'825; break;
    case 0x47: ticks = append ? 3'628 : 3'497; break;
    case 0x53: ticks = append ? 111'842 : 78'746; break;
    default: fail("Unsupported timed flash region", kind);
    }
    // A bank append overwrites consecutive slots that a single-slot commit
    // would otherwise copy from the active snapshot.
    if (kind == 0x53 && append)
        ticks -= 230 * (payload.size() / width - 1);
    ticks += scanTicks + 35 * skipped + (index < current);
    if (erase)
        ticks = ticks - 11 * (stride / 4) + 209 + 11 * (std::max(sectorSize, stride) / sectorSize - 1);
    if (kind == 0x53 && erase)
        --ticks;
    return ticks;
}

unsigned commitFlashSlot(std::span<std::uint8_t> region, unsigned stride, unsigned kind,
                         unsigned slot, unsigned slots, std::span<const std::uint8_t> payload) {
    return commitFlashRecords(region, stride, kind, slot, slots, payload.size(), payload);
}

std::vector<std::uint8_t> copyArmImage(std::span<const std::uint8_t> image) {
    if (image.size() != armEnd - armBase)
        fail("Expected the extracted 2.54 ARM image, size", static_cast<std::uint32_t>(image.size()));
    return {image.begin(), image.end()};
}

std::vector<std::uint8_t> copyFlashRegion(std::span<const std::uint8_t> image, unsigned size) {
    if (image.empty())
        return std::vector<std::uint8_t>(size, 0xff);
    if (image.size() != size)
        fail("Unexpected persistent flash region size", image.size());
    return {image.begin(), image.end()};
}

} // namespace

HeadlessArm::HeadlessArm(NativeDspStartup, std::span<const std::uint8_t> image, ControllerDsp& dsp,
                         std::span<const std::uint8_t> presetFlash, std::span<const std::uint8_t> globalFlash,
                         std::span<const std::uint8_t> modelFlash)
    : dsp(dsp), romImage(copyArmImage(image)),
      nativeSram(std::make_unique<std::array<std::uint8_t, 0x4000>>()),
      nativePresetFlash(copyFlashRegion(presetFlash, presetFlashSize)),
      nativeGlobalFlash(copyFlashRegion(globalFlash, globalFlashSize)),
      nativeModelFlash(copyFlashRegion(modelFlash, modelFlashSize)) {}

HeadlessArm::HeadlessArm(std::unique_ptr<ReferenceCpu> reference, std::span<const std::uint8_t> image,
                         ControllerDsp& dsp, std::span<const std::uint8_t> presetFlash,
                         std::span<const std::uint8_t> globalFlash, std::span<const std::uint8_t> modelFlash)
    : dsp(dsp), romImage(copyArmImage(image)), cpu(std::move(reference)) {
    constexpr std::size_t flashSize = 0x80000;
    cpu->map(flashBase, flashSize);
    const std::vector<std::uint8_t> erased(flashSize, 0xff);
    cpu->write(flashBase, erased);
    cpu->write(armBase, image);
    if (!presetFlash.empty()) {
        if (presetFlash.size() != presetFlashSize)
            fail("Expected the region 0x53 preset flash size", static_cast<std::uint32_t>(presetFlash.size()));
        cpu->write(presetFlashBase, presetFlash);
    }
    if (!globalFlash.empty()) {
        if (globalFlash.size() != globalFlashSize)
            fail("Expected the region 0x47 global flash size", static_cast<std::uint32_t>(globalFlash.size()));
        hasGlobalSettings = littleWord(globalFlash, scanFlashRegion(globalFlash, globalSnapshotSize).offset) != 0xffffffff;
        cpu->write(globalFlashBase, globalFlash);
    }
    if (!modelFlash.empty()) {
        if (modelFlash.size() != modelFlashSize)
            fail("Expected the combined region 0x41 and 0x45 size", modelFlash.size());
        cpu->write(modelFlashBase, modelFlash);
    }
    // The resident boot block is absent. Supply its IRQ vector instruction.
    cpu->write(flashBase + 0x18, image.subspan(0x18, 4));
    cpu->protectFlash(flashBase, flashSize);
    cpu->map(sram, 0x4000);
    cpu->map(0, 0x1000);
    for (auto address : mmioPages)
        cpu->map(address, 0x1000);

    cpu->addHook(*this, ArmHook::Startup, normalReady, normalReady);
    cpu->addHook(*this, ArmHook::Startup, txWait, txWait);
    for (auto address : {0x8000dd78u, 0x8000dcc4u})
        cpu->addHook(*this, ArmHook::Startup, address, address);
    cpu->monitorMmio(*this, mmioPages.front(), 0xffffffff);
}

void HeadlessArm::readMemory(std::uint32_t address, std::span<std::uint8_t> bytes) {
    if (!nativeSram) {
        cpu->read(address, bytes);
        return;
    }
    const auto copy = [&](std::span<const std::uint8_t> region, std::uint32_t base) {
        const auto offset = address - base;
        if (offset > region.size() || bytes.size() > region.size() - offset)
            fail("Read outside native ARM memory", address);
        std::ranges::copy(region.subspan(offset, bytes.size()), bytes.begin());
    };
    if (address >= presetFlashBase && address < presetFlashBase + nativePresetFlash.size())
        copy(nativePresetFlash, presetFlashBase);
    else if (address >= armBase)
        copy(romImage, armBase);
    else
        copy(*nativeSram, sram);
}

void HeadlessArm::writeMemory(std::uint32_t address, std::span<const std::uint8_t> bytes) {
    if (!nativeSram) {
        cpu->write(address, bytes);
        return;
    }
    const auto offset = address - sram;
    if (offset > nativeSram->size() || bytes.size() > nativeSram->size() - offset)
        fail("Write outside native ARM memory", address);
    std::ranges::copy(bytes, nativeSram->begin() + offset);
}

void HeadlessArm::store(std::uint32_t address, std::uint32_t value, std::size_t size) {
    const std::array<std::uint8_t, 4> bytes{
        std::uint8_t(value), std::uint8_t(value >> 8), std::uint8_t(value >> 16), std::uint8_t(value >> 24),
    };
    if (size > bytes.size())
        fail("Unexpected ARM write width", static_cast<std::uint32_t>(size));
    writeMemory(address, std::span{bytes}.first(size));
}

std::uint32_t HeadlessArm::load(std::uint32_t address, std::size_t size) {
    std::array<std::uint8_t, 4> bytes{};
    if (size > bytes.size())
        fail("Unexpected ARM read width", static_cast<std::uint32_t>(size));
    readMemory(address, std::span{bytes}.first(size));
    return std::uint32_t(bytes[0]) | (std::uint32_t(bytes[1]) << 8) |
           (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
}

void HeadlessArm::boot() {
    if (!cpu || normalReached || clock)
        fail("Expected a fresh original ARM for boot", 0);
    setReg(ArmRegister::Cpsr, 0xd3);
    stepUntil(armBase, normalReady, 2'000'000);
    const std::vector<std::pair<std::size_t, bool>> expectedReset{{0, true}, {0, false}, {0, true}};
    const auto slot = load(activeChannel, 1);
    if (slot >= programCount)
        fail("Invalid startup preset slot", slot);
    const auto startup = prepareRecallPresets().slots[slot];
    if (!normalReached || selectStart || !uartIrqs || !spiBytes ||
        dspReset != expectedReset || load(0x400023ca, 1) != 4 || load(0x400005c8) != 1 ||
        load(0x4000050c) != 0x8001b3e0 || (!hasGlobalSettings && slot != 0))
        fail("Unexpected released-panel boot state", reg(ArmRegister::Pc));
    if (startup.payload && !hasGlobalSettings) {
        RecallPreset live;
        readMemory(livePreset, live);
        if (live[8] != startup.record[8] || live[0x27] != startup.record[0x27] ||
            !std::ranges::equal(std::span{live}.last<16>(), std::span{startup.record}.last<16>()))
            fail("Unexpected saved startup preset", livePreset);
    } else if (!hasGlobalSettings && (uartIrqs != 43 || spiBytes != 6219 || load(0x400005c4) != 0x2203)) {
        fail("Unexpected factory startup preset", livePreset);
    }
    dsp.verifyBoot(!hasGlobalSettings && !startup.payload);
    if (dsp.readX(0xc) != load(0x400005c4))
        fail("ARM and DSP feature words differ", dsp.readX(0xc));
}

void HeadlessArm::bootThroughDspInitialization(HeadlessArmClock& scheduler) {
    if (clock || normalReached)
        fail("DSP initialization requires a fresh board", initializeDsp);

    if (cpu) {
        setReg(ArmRegister::Cpsr, 0xd3);
        stepUntil(armBase, initializeDsp, 2'000'000);
    }
    attachStartupClock(scheduler);
    runStartupDsp();
}

void HeadlessArm::attachStartupClock(HeadlessArmClock& scheduler) {
    clock = &scheduler;
    if (cpu)
        cpu->addHook(*this, ArmHook::Clock, 1, 0);
}

void HeadlessArm::runStartupDsp() {
    constexpr auto dspMode = 0x400005c8u;
    const bool replacingImage = load(dspMode) != 0;
    if (cpu) {
        if ((!replacingImage && (spiBytes || !dspReset.empty())) || selectStart || load(spiDivider) != 24)
            fail("Unexpected state before original DSP initialization", initializeDsp);
        const auto resume = reg(ArmRegister::Lr) & ~1u;
        // Count PCLK ticks from entry to the first 0x80010a44 call at boot.
        stepUntil(initializeDsp | 1, resume, 2'000'000);
    } else {
        pins[0] |= select;
        advance(cycle + 92); // 0x80010a44 to the first high edge in 0x8000bad0.
        gpioWrite(gpio + 0x24, reset);
        clockedDspUpload(1, 180'447);
        initializeMode1Dsp();
        if (load(0x400023ce, 1)) {
            // 0x80014390 refreshes the already-open volume pedal gate on a live reload.
            const bool post = load(0x400023d1, 1);
            const auto volume = recallVolume(romImage, load(0x400023d0, 1), 255, post);
            clockedXWrite(327 + !post + volume.interpolationTicks, volume.address, volume.value);
            advance(cycle + 144);
        } else {
            advance(cycle + 155); // From the last SPI byte through the return from 0x80010a44.
        }
    }

    clock->synchronize(cycle);
    dsp.verifyBoot(false);
    if (load(dspMode) != 1 || dsp.readX(0xc) != load(featureShadow) || (!replacingImage && load(featureShadow) != 1))
        fail("Unexpected mode-1 initialization state", initializeDsp);
}

void HeadlessArm::bootWithSettings(HeadlessArmClock& scheduler, std::uint64_t startTick, unsigned panelAtPowerOn,
                                   const ProjectState* physicalPanel) {
    if (normalReached || clock)
        fail("Cold boot requires a fresh board", 0);

    const auto heldArrows = panelAtPowerOn & startupArrowMask;
    const bool factoryReset = heldArrows == startupArrowMask;
    const bool service = !factoryReset && (panelAtPowerOn & tapButtonMask);
    const bool cabinetTuning = !factoryReset && !service && (panelAtPowerOn & saveButtonMask);
    if (physicalPanel) {
        physicalPanelAtBoot = true;
        panelAdc = physicalPanel->panelAdc;
        panelSelectors = physicalPanel->panelSelectors;
        panelDigital = (physicalPanel->route & 6u) | (physicalPanel->guitarJack << 3);
    }
    const auto buttonMask = physicalPanel ? (panelDigitalMask & ~15u) : (startupArrowMask | saveButtonMask | tapButtonMask);
    panelDigital |= panelAtPowerOn & buttonMask;
    cycle = clockOrigin = startTick;
    if (!cpu) {
        if (factoryReset) {
            // 0x800140ce calls 0x8000a46c before the settings are read.
            std::ranges::fill(nativeModelFlash, 0xff);
            std::ranges::fill(nativeGlobalFlash, 0xff);
            std::ranges::fill(nativePresetFlash, 0xff);
        }
        initializeColdSettings(factoryReset);
        // The pre-DSP board model polls Timer 1 in 1 ms steps. The factory
        // branch shows InIt through startup phase 400. A held arrow also
        // changes the number of polls needed to reach the next mode.
        // A seeded timer adds a 10 ms deadline per 9 ms of lead at 0x80009f06.
        const unsigned startupMs = factoryReset || cabinetTuning || service ? 4021 : heldArrows ? 2030 : 2031;
        timer1 = 4 * (startupMs + 10 * (timer1 / 36));
    }
    if (cabinetTuning || service) {
        const auto handler = service ? serviceHandler : cabinetTuningHandler;
        if (cpu) {
            setReg(ArmRegister::Cpsr, 0xd3);
            stepUntil(armBase, handler, 2'000'000);
            if (cabinetTuning)
                call(handler, {reg(ArmRegister::R0)});
        } else {
            initializeStartupInputs(true, physicalPanel != nullptr);
            if (cabinetTuning)
                initializeCabinetTuning();
        }
        attachStartupClock(scheduler);
        if (service)
            initializeService();
        else
            clock->synchronize(cycle);
        return;
    }
    bootThroughDspInitialization(scheduler);
    finishNormalBoot(factoryReset, false, physicalPanel != nullptr);
}

void HeadlessArm::resumeNormalStartup() {
    if (cpu) {
        // Run the initializer from the normal callback to its stable checkpoint.
        // This path can revisit instructions already translated at cold boot.
        setReg(ArmRegister::R0, 0x40003240);
        setReg(ArmRegister::Sp, callStack);
        setReg(ArmRegister::Lr, callReturn | 1);
        setReg(ArmRegister::Pc, 0x80018478);
    } else {
        const auto channel = load(liveSettings + 4, 1);
        setNativeMidiChannel(channel);
        advance(cycle + (load(0x400023ce, 1) ? 148 : 157) + 7 * (channel != 0));
        runStartupDsp();
    }
    finishNormalBoot(false, true);
}

void HeadlessArm::finishNormalBoot(bool factoryReset, bool fromStartupMenu, bool settledPanel) {
    if (cpu) {
        // A live service return can apply two different tones after the DSP upload.
        stepUntil(reg(ArmRegister::Pc) | 1, normalReady, 4'000'000);
    } else {
        const bool returningFromLiveService = load(0x400023ce, 1);
        if (settledPanel)
            store(directRoute, panelAdc[7] >= 512, 1);
        initializeCabinetRoute(26); // Return from 0x80010a44 to the cabinet path at 0x80010a7c.
        RecallPreset tone;
        readMemory(livePreset, tone);
        applyNativePreset(tone, 321 + (returningFromLiveService && load(directRoute, 1)));

        if (!fromStartupMenu)
            initializeStartupInputs(factoryReset, settledPanel);
        if (returningFromLiveService)
            resetPanelRecall();
        const bool editedAtStartup = load(presetEdited, 1);
        const auto panelTicks = initializeStartupDisplay();
        unsigned entry, tail;
        // 0x80018234 refreshes the panel and dispatches through 0x8001117c.
        // The fixed counts exclude conditional panel work and flash slot reads.
        if (load(manualMode, 1)) {
            entry = 4780 + panelTicks + prepareManualTone(tone);
            if (returningFromLiveService)
                entry -= 9;
            tail = 271;
            store(presetEdited, 0, 1);
            store(0x40002320, 0, 1);
        } else {
            const auto slot = load(activeChannel, 1);
            const auto& prepared = recallPresets->slots[slot < programCount ? slot : 0];
            tone = loadPreparedPreset(prepared);
            tone[0x19] = tone[0x18];
            tone[0x3b] = tone[0x3a];
            writeMemory(livePreset, tone);
            entry = 4508 + panelTicks + prepared.extraReadTicks;
            // Erasing the regions already initialized the preset descriptor
            // at 0x8000a018, skipping its 26-instruction first-read setup.
            if (factoryReset)
                entry -= 26;
            // A live return has an initialized flash descriptor and live display caches.
            if (returningFromLiveService)
                entry -= 35 + 70 * editedAtStartup;
            tail = 303;
        }
        applyNativePreset(tone, entry);
        if (load(presetEdited, 1)) {
            store(presetEdited, 0, 1);
            store(0x40002320, 1, 1);
            tail += 5;
        }
        advance(cycle + tail + finishRecallPanel() - 3 * returningFromLiveService);
        normalReached = true;
    }

    clock->synchronize(cycle);
    dsp.verifyBoot(false);
    if (!normalReached || load(0x400023ca, 1) != 4 ||
        load(cabinetBank) != (load(directRoute, 1) ? 0x8001b360 : 0x8001b3e0) ||
        dsp.readX(0xc) != load(featureShadow))
        fail("Unexpected normal startup state", static_cast<std::uint32_t>(spiBytes));
}

void HeadlessArm::initializeColdSettings(bool factoryReset) {
    // Load the ROM-backed data section used by the panel, LED timing and pedals.
    constexpr std::uint32_t dataSection = 0x8001a388;
    const auto count = load(dataSection);
    const auto destination = load(dataSection + 4);
    const auto source = load(dataSection + 8);
    if (destination != 0x40000040 || count != 0xbd || source != 0x8001a3a0)
        fail("Unexpected factory startup data section", source);
    const auto data = std::span{romImage}.subspan(source - armBase, count);
    writeMemory(destination, data);

    if (factoryReset) {
        for (unsigned index = 0; index < 4; ++index)
            initializeFlashRegion(ampDefaults.state + index * 0x30, load(destination + index * 4));
    }
    recallPresets = prepareRecallPresets();
    const auto flash = std::span<const std::uint8_t>{nativeGlobalFlash};
    const auto selected = scanFlashRegion(flash, globalSnapshotSize).offset;
    const auto payload = flash.subspan(selected + 8, globalSnapshotSize - 8);
    const bool saved = littleWord(flash, selected) != 0xffffffff &&
        std::ranges::any_of(payload, [](std::uint8_t byte) { return byte != 0xff; });
    if (saved) {
        // 0x8000f4b4 expands the live and Manual tones and both work records.
        for (const auto [address, offset] : {std::pair{livePreset, 0u}, {manualPreset, compactPresetSize}}) {
            RecallPreset tone{};
            decodeCompactPreset(payload.subspan(offset, compactPresetSize), tone);
            writeMemory(address, tone);
        }
        writeMemory(ampDefaults.work, decodeModelDefaults(false, payload.subspan(0xe0, modelRecordSize)));
        writeMemory(effectDefaults.work, decodeModelDefaults(true, payload.subspan(0x11c, modelRecordSize)));
        store(liveSettings, payload[0x158], 1);
        store(manualMode, payload[0x159] != 0, 1);
        writeMemory(liveSettings + 3, payload.subspan(0x15a, 6));
        store(liveSettings + 0x0c, payload[0x162], 1);
        store(liveSettings + 0x10, 436 + payload[0x163], 4);
        store(liveSettings + 0x14, payload[0x164] != 0, 1);
    } else {
        // The fallback at 0x80011f34 forces the ROM tone and defaults.
        // Only the second tone application reads a user channel from flash.
        const auto tone = std::span{romImage}.subspan(factoryPresets - armBase, RecallPreset{}.size());
        writeMemory(livePreset, tone);
        writeMemory(manualPreset, tone);
        for (const auto& [settings, slot] : {std::pair{ampDefaults, tone[8]}, std::pair{effectDefaults, tone[0x28]}}) {
            const auto offset = settings.factory - armBase + slot * settings.workSize;
            writeMemory(settings.work, std::span{romImage}.subspan(offset, settings.workSize));
        }
        store(liveSettings + 5, 0x32af32af, 4);
        store(liveSettings + 0x0c, 128, 1);
        store(liveSettings + 0x10, 440, 4);
    }
    store(0x40002335, 1, 1);
    store(0x400000d6, 0xff, 1);
    setNativeMidiChannel(load(liveSettings + 4, 1));
}

void HeadlessArm::setNativeMidiChannel(unsigned channel) {
    const auto midiChannel = channel && channel <= 16 ? channel - 1 : 0;
    store(0x400023b3, midiChannel, 1);
    store(0x400023b4, channel == 0, 1);
    store(receiveMidiChannel, midiChannel, 1);
    store(receiveMidiOmni, channel == 0, 1);
}

ProjectState HeadlessArm::projectState() {
    if (!normalReached && !cabinetTuningActive() && !serviceActive())
        fail("Project capture requires a booted ARM", 0);
    ProjectState state;
    readMemory(liveSettings, state.settings);
    state.presetFlash = presetFlashImage();
    state.globalFlash = globalFlashImage();
    state.modelFlash = modelFlashImage();
    state.panelAdc = panelAdc;
    state.panelSelectors = panelSelectors;
    const bool direct = load(directRoute, 1);
    state.route = 4 | (stereoOutput() ? 2 : 0) | (direct ? 8 : 0);
    if ((state.panelAdc[7] >= 512) != direct)
        state.panelAdc[7] = direct ? 1023 : 0;
    state.guitarJack = (panelDigital >> 3) & 1;
    state.pedal = load(0x400000d6, 1);
    state.wah = load(0x40002328, 1);
    state.settingsDirty = load(0x40002320, 1) != 0;
    state.midiSettingsPending = midiSettingsPending;
    return state;
}

bool HeadlessArm::stereoOutput() { return load(stereoRoute, 1) != 0; }

int HeadlessArm::currentProgram() {
    // At 0x80012914, MIDI program 0 selects Manual and program 37 is the tuner.
    if (tunerActive())
        return 37;
    return load(manualMode, 1) ? 0 : static_cast<int>(load(activeChannel, 1)) + 1;
}

void HeadlessArm::restoreProjectState(const ProjectState& state) {
    if (!normalReached || (!cpu && !clock))
        fail("Project restore requires a booted board", 0);
    // Boot has prepared the peripherals and DSP firmware from the archived
    // flash. Replace the application settings before recreating the patch.
    writeMemory(liveSettings, state.settings);
    store(0x400000d6, state.pedal, 1);
    store(0x40002328, state.wah, 1);
    if (cpu) {
        call(0x8001349c, {state.settings[4]});
        call(0x800116a4, {state.route});
        call(0x800109c0, {3});
        call(0x80018108, {});
    } else {
        restoreNativeProjectTone(state);
    }
    restoreProjectPanel(state);
    store(0x40002320, state.settingsDirty, 1);
    midiSettingsPending = state.midiSettingsPending;
}

void HeadlessArm::restoreNativeProjectTone(const ProjectState& state) {
    setNativeMidiChannel(state.settings[4]);
    advance(cycle + 28 + 7 * (state.settings[4] != 0)); // 0x8001349c and its receive latch.
    const bool direct = state.route & 8, stereo = state.route & 2;
    const bool directChanged = static_cast<std::uint32_t>(direct) != load(directRoute, 1);
    const bool stereoChanged = static_cast<std::uint32_t>(stereo) != load(stereoRoute, 1);
    // Call 0x800116a4 directly, without posting the live panel routing event.
    const auto stereoTail = stereoChanged ? clockedStereoRouting(stereo, 30 + direct + stereo) : 0;
    if (directChanged) {
        store(directRoute, direct, 1);
        const auto routeEntry = stereoChanged ? stereoTail - 40 : 32 + direct + stereo;
        initializeCabinetRoute(routeEntry + 21);
    }
    RecallPreset tone;
    readMemory(livePreset, tone);
    const auto routeTail = directChanged ? 141 + direct : stereoChanged ? stereoTail - 39 : 33 + direct + stereo;
    applyNativePreset(tone, routeTail + 182); // The call to 0x800109c0 has no preset read or queue dispatch.

    advance(cycle + 174 + 13 + refreshNativeNormalDisplay());
}

unsigned HeadlessArm::refreshNativeNormalDisplay() {
    // The 0x80017fd0 refresh reapplies Tap when the mode changes and
    // then checks the cached tempo. In Manual it blanks all three characters.
    const bool manual = load(manualMode, 1);
    const bool edited = !manual && load(presetEdited, 1);
    unsigned displayTicks = 81;
    if (manual != bool(load(0x400023ea, 1))) {
        displayTicks += refreshPanelTap() + (manual ? 453 : 53 + 8 * edited);
        store(panelEdited, edited, 1);
        setPanelLed(1, edited);
        if (manual)
            setPanelCharacter(0, ' ');
    } else {
        displayTicks += 7 * edited + 7 * (edited && !load(panelEdited, 1));
    }
    return displayTicks + finishRecallPanel();
}

void HeadlessArm::stepUntil(std::uint32_t entry, std::uint32_t stop, std::size_t limit) {
    for (unsigned attempt = 0; attempt < 512; ++attempt) {
        waitingUart = 0;
        cpu->run(entry, stop == normalReady ? 0 : stop, limit, hookError);
        const auto pc = reg(ArmRegister::Pc);
        if (pc == stop)
            return;
        if (!waitingUart)
            fail("ARM halted before checkpoint", pc);
        entry = uartInterrupt(pc);
    }
    fail("ARM exceeded transmit IRQ limit", entry);
}

std::uint32_t HeadlessArm::uartInterrupt(std::uint32_t pc) {
    activeUart = waitingUart;
    const unsigned source = activeUart == uart0 ? 6 : 7;
    if (irqSource || !((enabledIrqs & ~load(vicSelect)) & (1u << source)))
        fail("ARM UART IRQ is unavailable", activeUart);
    irqSource = source;
    ++uartIrqs;
    const auto cpsr = reg(ArmRegister::Cpsr);
    setReg(ArmRegister::Cpsr, (cpsr & ~0x3f) | 0x92);
    setReg(ArmRegister::Spsr, cpsr);
    setReg(ArmRegister::Lr, pc + 4);
    return 0x18;
}

std::uint32_t HeadlessArm::call(std::uint32_t address, std::initializer_list<std::uint32_t> arguments,
                                std::size_t instructionLimit) {
    if (!cpu)
        fail("ARM execution after native recall handoff", address);
    constexpr std::array argumentRegs{ArmRegister::R0, ArmRegister::R1, ArmRegister::R2, ArmRegister::R3};
    if (arguments.size() > argumentRegs.size())
        fail("Too many ARM call arguments", address);
    const auto profile = profileLiveAmplifier
        ? std::optional{startAmplifierRoutine(address, callReturn)} : std::nullopt;
    cpu->saveContext();
    std::size_t index = 0;
    for (auto value : arguments)
        setReg(argumentRegs[index++], value);
    setReg(ArmRegister::Cpsr, 0x3f);
    setReg(ArmRegister::Sp, callStack);
    setReg(ArmRegister::Lr, callReturn | 1);
    stepUntil(address | 1, callReturn, instructionLimit);
    const auto result = reg(ArmRegister::R0);
    cpu->restoreContext();
    if (profile)
        finishAmplifierRoutine(*profile);
    return result;
}

void HeadlessArm::controlChange(std::uint8_t control, std::uint8_t value) {
    midiMessage({static_cast<std::uint8_t>(0xb0 | midiReceiveChannel()), control, value});
}

void HeadlessArm::programChange(std::uint8_t program) {
    midiMessage({static_cast<std::uint8_t>(0xc0 | midiReceiveChannel()), program});
}

std::uint8_t HeadlessArm::midiReceiveChannel() {
    return static_cast<std::uint8_t>(load(receiveMidiChannel, 1));
}

bool HeadlessArm::receiveMidi(const TimedControlEvent& event) {
    const auto status = static_cast<std::uint8_t>(std::uint8_t(event.kind) | event.midiChannel);
    if (event.kind == ControlEventKind::ProgramChange)
        return midiMessage({status, event.number});
    return midiMessage({status, event.number, static_cast<std::uint8_t>(event.value)});
}

bool HeadlessArm::midiMessage(std::initializer_list<std::uint8_t> message) {
    constexpr std::uint32_t event = 0x40003200;
    for (auto byte : message)
        call(0x80013db8, {byte});
    store(event + 4, 0, 4);
    call(0x8000bde0, {event});
    if (load(event + 4) != 6)
        return false;
    call(0x80014208, {event});
    return true;
}

void HeadlessArm::drainApplicationQueue() {
    for (unsigned index = 0; index < 16 && load(applicationQueue); ++index)
        call(0x8001832c, {0});
    if (load(applicationQueue))
        fail("Panel event queue did not drain", applicationQueue);
}

void HeadlessArm::panelEffectTweak(std::uint8_t position, bool tap, bool save) {
    panelControl(0x19, position, tap, save);
}

void HeadlessArm::panelControl(unsigned id, unsigned position, bool tap, bool save) {
    if (tunerActive() || midiMenuActive() || load(0x40002401, 1))
        return;
    if (cpu) {
        call(0x80015b74, {id, position, tap, save});
        drainApplicationQueue();
    } else {
        nativePanelControl(id, position, tap, save);
    }
}

void HeadlessArm::refreshScheduledPanel(bool panelInput) {
    if (cpu) {
        call(0x80017fd0, {});
    } else {
        const auto edited = load(presetEdited, 1);
        // The steady Manual branch at 0x800180a2 skips the Edited and
        // channel-display checks in 0x80017fd0. The direct panel input
        // schedules the entire 48-tick refresh here.
        const bool showingManual = load(manualMode, 1) && load(0x400023ea, 1);
        const auto refreshTicks = showingManual ? (panelInput ? 48 : 36)
            : 81 + 7 * edited + 7 * (edited && !load(panelEdited, 1));
        advance(cycle + refreshTicks + finishRecallPanel());
    }
}

void HeadlessArm::queueControl(TimedControlEvent event) {
    using enum ControlEventKind;
    const bool valid = (event.kind == ControlChange && event.number <= 127 && event.value <= 127) ||
                       (event.kind == ProgramChange && event.number <= 127 && !event.value) ||
                       (event.kind == EffectTweak && event.number <= 3 && event.value <= 255) ||
                       (event.kind == AudioRouting && !event.number && event.value <= 15) ||
                       (event.kind == PanelAdc && event.number < panelAdc.size() && event.value <= 1023) ||
                       ((event.kind == PanelWheel || event.kind == PanelTapPot) && event.number < 7 && event.value <= 1023) ||
                       (event.kind == PanelDigital && !event.number && event.value <= panelDigitalMask) ||
                       (event.kind == PanelDigitalBit && event.number < 12 && event.value <= 1) ||
                       (event.kind == PanelSelector && event.number < panelSelectors.size() && event.value < 16) ||
                       (event.kind == PanelMenuDetent && event.number < 4 && event.value < 16) ||
                       (event.kind == SystemExclusive && !event.sysex.empty() && event.sysex.size() <= sysexBankSize);
    if (!valid || event.midiChannel > 15)
        fail("Invalid clocked control event", static_cast<std::uint8_t>(event.kind));
    if (lastControlArrival && event.arrival < *lastControlArrival)
        fail("Control arrivals must be in timestamp order", event.number);
    lastControlArrival = event.arrival;
    pendingControls.push_back(std::move(event));
}

std::optional<ControlDispatch> HeadlessArm::dispatchControl(std::uint64_t pollBefore) {
    constexpr std::uint64_t panelPeriod = 480'000; // 48 MHz PCLK, 10 ms.
    const bool poll = nextPanelPoll && nextPanelPoll <= panelPollEnd && nextPanelPoll < pollBefore &&
                      (pendingControls.empty() || nextPanelPoll < pendingControls.front().arrival);
    if (!poll && pendingControls.empty())
        return std::nullopt;
    const auto event = poll ? TimedControlEvent{nextPanelPoll, ControlEventKind::PanelPoll, 0}
                            : pendingControls.front();
    const auto start = std::max(cycle, event.arrival);
    advance(start);
    // Each foreground handler completes before it hands control to the next message.
    // Events arriving meanwhile keep their original timestamp and FIFO order.
    using enum ControlEventKind;
    const bool midi = event.kind == ProgramChange || event.kind == ControlChange;
    const bool tuning = cabinetTuningActive();
    const bool normalControl = midi || event.kind == EffectTweak || event.kind == AudioRouting;
    if ((normalControl && (tuning || serviceActive())) || (tuning && event.kind == SystemExclusive)) {
        pendingControls.pop_front();
        return ControlDispatch{event, start, cycle, false};
    }
    const bool omni = midi && load(receiveMidiOmni, 1);
    const bool accepted = !midi || omni || event.midiChannel == midiReceiveChannel();
    const bool menuBlocksMidi = midi && midiMenuActive();
    const bool rawMidi = midi && (!accepted || menuBlocksMidi ||
        (!load(saveMode, 1) && !decodedPanelMidi() && !tunerActive() && !load(defaultsMenu, 1) &&
         (event.kind == ControlChange || event.number)));
    // 0x8000bde0 checks transmit staging via 0x80013ef4. A drained
    // dump still has a nonzero length and takes six more instructions.
    if (!cpu && midiDumpFilledEmptyStaging && rawMidi)
        advance(cycle + 6);
    if (!accepted || menuBlocksMidi) {
        if (cpu) {
            if (receiveMidi(event) != accepted)
                fail("Original ARM reported unexpected MIDI channel acceptance", event.midiChannel);
        } else if (accepted) {
            advance(cycle + ignoredMidiMenuTicks(event, omni));
        } else {
            // 0x80013db8 and 0x8000bde0 consume the complete message and
            // return before 0x80014208 when its channel is filtered.
            advance(cycle + (event.kind == ProgramChange ? 446 : 531));
        }
        pendingControls.pop_front();
        return ControlDispatch{event, start, cycle, false};
    }
    if (!cpu && midi)
        store(0x40000e90, load(livePreset + 0x1c), 4); // Delay passed to 0x80012914 on ingress.
    // The fixed-channel comparison at 0x800132a2 takes six extra instructions
    // on the raw receiver path. Modal panel fixtures inject at a later boundary.
    if (!cpu && rawMidi && !omni)
        advance(cycle + 6);
    switch (event.kind) {
    case PanelPoll:
        nextPanelPoll += panelPeriod;
        pollPanel();
        break;
    case PanelTapPot:
    case PanelWheel:
        selectPanelPot(event.number, event.value, event.kind == PanelTapPot);
        break;
    case PanelAdc:
        panelAdc[event.number] = event.value;
        break;
    case PanelDigital:
        panelDigital = event.value;
        break;
    case PanelDigitalBit:
        panelDigital = (panelDigital & ~(1u << event.number)) | (unsigned(event.value) << event.number);
        break;
    case PanelSelector:
        panelSelectors[event.number] = event.value;
        break;
    case PanelMenuDetent:
        selectPanelDetent(event.number & 1, event.value, (event.number & 2) != 0);
        break;
    case ProgramChange:
        panelProgram(event.number, false, 0, event.midiChannel);
        break;
    case ControlChange:
        if (tunerActive() || load(defaultsMenu, 1))
            break;
        if (cpu && (load(saveMode, 1) || decodedPanelMidi())) {
            originalPanelMidi(false, event.number, event.value);
        } else if (cpu) {
            if (!receiveMidi(event))
                fail("Original ARM rejected an enabled MIDI channel", event.midiChannel);
        } else if (load(saveMode, 1)) {
            changeSaveMode(false);
        } else {
            nativeControlChange(event.number, event.value);
        }
        break;
    case EffectTweak:
        if (tunerActive() || midiMenuActive())
            break;
        panelEffectTweak(static_cast<std::uint8_t>(event.value), event.number & 1, event.number & 2);
        // Refresh the display at the scheduled panel boundary, as for MIDI edits.
        refreshScheduledPanel(true);
        break;
    case AudioRouting:
        if (!tunerActive() && !midiMenuActive())
            panelAudioRouting(event.value);
        break;
    case SystemExclusive:
        receiveSystemExclusive(event.sysex);
        break;
    case Power:
        fail("The board clock handles power events", 0);
    }
    if (!poll)
        pendingControls.pop_front();
    return ControlDispatch{event, start, cycle, accepted};
}

void HeadlessArm::startPanelPolling(std::uint64_t until) {
    if (!clock || nextPanelPoll)
        fail("Expected an idle clocked panel", 0);
    nextPanelPoll = cycle + 480'000;
    panelPollEnd = until;
}

void HeadlessArm::panelAudioRouting(unsigned mask) {
    if (cpu) {
        call(0x80009fc4, {0x61, mask});
        drainApplicationQueue();
    } else {
        nativeAudioRouting(mask);
    }
}

void HeadlessArm::startClock(HeadlessArmClock& scheduler, ClockedArmPath path) {
    if (!cpu)
        fail("ARM unavailable after native recall handoff", 0);
    if (clock || !normalReached || selectStart || load(0xe01fc100) != 1 ||
        load(0xe01fc084) != 0x22 || load(0xe0020000) != 0x28 || load(spiDivider) != 24 ||
        load(timer1Count - 4) != 1 || load(timer1Prescale) != 11999)
        fail("Unexpected ARM state at clock startup", reg(ArmRegister::Pc));
    if (path != ClockedArmPath::Original) {
        const auto checkCode = [this](std::uint32_t pc, std::initializer_list<std::uint32_t> words) {
            for (auto word : words) {
                if (load(pc, 2) != word)
                    fail("Unexpected original ARM timing instruction", pc);
                pc += 2;
            }
        };
        checkCode(spiPoll, {0x4808, 0x7800, 0x21f8, 0x4208, 0xd0fa});
        checkCode(delaySubtract - 2, {0x46c0, 0x1e40, 0x2800, 0xd1fb});
        if (path >= ClockedArmPath::NativeLiveTransport) {
            checkCode(gainFade, {0xb500, 0xb081});
            checkCode(shiTransfer, {0xb5f2, 0x1c05});
            checkCode(packedStream, {0xb570, 0xb082});
        }
        if (path == ClockedArmPath::NativeLiveAmplifier || path == ClockedArmPath::NativeLiveTransport ||
            path >= ClockedArmPath::NativeRecallAmplifier) {
            checkCode(amplifierApply, {0xb500, 0x0600});
            checkCode(amplifierRefresh, {0xb500, 0x48a0});
        }
        if (path == ClockedArmPath::NativeRecallEffects) {
            checkCode(reverbApply, {0xb500, 0x4833});
            checkCode(reverbRefresh, {0xb500, 0x4807});
            checkCode(effectApply, {0xb510, 0x1c04});
        }
    }
    cpu->addHook(*this, ArmHook::Clock, 1, 0);
    clock = &scheduler;
    clockedPath = path;
}

void HeadlessArm::setTimer1StartMs(std::uint16_t milliseconds) {
    if (clock)
        fail("Timer 1 must be set before starting the board clock", timer1Count);
    timer1 = 4u * milliseconds;
}

void HeadlessArm::recordTranslations() {
    cpu->addHook(*this, ArmHook::Translation, armBase, armEnd - 1);
}

void HeadlessArm::warmTranslations(std::span<const TranslationEntry> entries) {
    constexpr std::uint32_t thumb = 0x20;
    for (const auto [pc, mode] : entries) {
        if (pc < armBase || pc >= armEnd || (mode && mode != thumb) || pc % (mode ? 2 : 4))
            fail("Unexpected ARM translation entry", pc);
    }
    const auto cpsr = reg(ArmRegister::Cpsr);
    for (const auto [pc, mode] : entries) {
        setReg(ArmRegister::Cpsr, (cpsr & ~thumb) | mode);
        cpu->prepareTranslation(pc);
    }
    setReg(ArmRegister::Cpsr, cpsr);
}

HeadlessArm::PreparedPresetBank HeadlessArm::prepareRecallPresets() {
    const auto originalFlash = cpu ? presetFlashImage() : std::vector<std::uint8_t>{};
    const std::span<const std::uint8_t> flash = cpu ? originalFlash : nativePresetFlash;
    const auto [offset, scanTicks] = scanFlashRegion(flash, presetSnapshotSize);
    const auto active = flash.subspan(offset, presetSnapshotSize);

    const bool hasSnapshot = littleWord(active, 0) != 0xffffffff;
    // 0x8000a4a0 locates the slot in a populated snapshot before 0x8000a1ec
    // scans each of its 28 erased words. A blank snapshot skips both calls.
    constexpr unsigned emptySlotTicks = 26 + 11 + 10 * (compactPresetSize / 4);
    PreparedPresetBank bank{};
    bank.snapshotAddress = presetFlashBase + offset;
    for (std::size_t slot = 0; slot < bank.slots.size(); ++slot) {
        auto& [preset, compact, extraReadTicks] = bank.slots[slot];
        const auto payload = active.subspan(8 + slot * compactPresetSize, compactPresetSize);
        const auto factory = std::span{romImage}.subspan(factoryPresets - armBase + slot * preset.size(), preset.size());
        unsigned firstUsedWord = 0;
        while (firstUsedWord < compactPresetSize / 4 && littleWord(payload, firstUsedWord * 4) == 0xffffffff)
            ++firstUsedWord;
        if (!hasSnapshot || firstUsedWord == compactPresetSize / 4) {
            std::ranges::copy(factory, preset.begin());
            extraReadTicks = scanTicks + (hasSnapshot ? emptySlotTicks : 0);
            continue;
        }
        std::ranges::copy(payload, compact.emplace().begin());
        decodeCompactPreset(payload, preset);
        // The first non-erased word terminates the scan. The flag readers
        // add an instruction per set bit or nonzero byte.
        const auto flags = compactBooleanCount(payload);
        extraReadTicks = scanTicks + 2123 + 10 * firstUsedWord + std::popcount(payload[0]) + flags;
    }
    return bank;
}

void HeadlessArm::startHybridRecall(HeadlessArmClock& scheduler) {
    startClock(scheduler, ClockedArmPath::NativeLiveTransport);
    recallPresets = prepareRecallPresets();
}

RecallPreset HeadlessArm::loadPreparedPreset(const PreparedPreset& prepared) {
    store(activePresetSnapshot, recallPresets->snapshotAddress, 4);
    ++presetReads[prepared.payload.has_value()];
    if (!prepared.payload)
        return prepared.record;

    const auto& compact = *prepared.payload;
    writeMemory(presetScratch, compact);
    store(0x400004fc, presetScratch, 4);
    store(0x40000500, presetScratch + 0x4b, 4);
    store(0x40000504, compact.size(), 4);
    store(0x400022c4, 0, 1);
    store(0x400022c5, compact[0], 1);

    // The decoder leaves the four padding bytes in the destination untouched.
    auto result = prepared.record;
    for (const auto offset : {0x1bu, 0x2du, 0x33u, 0x3du})
        result[offset] = static_cast<std::uint8_t>(load(livePreset + offset, 1));
    return result;
}

bool HeadlessArm::nativePresetRead() {
    if (reg(ArmRegister::Lr) != presetReadReturn || reg(ArmRegister::R0) != livePreset ||
        reg(ArmRegister::R1) >= programCount || reg(ArmRegister::R2) != 0)
        return false;
    const auto& prepared = recallPresets->slots[reg(ArmRegister::R1)];
    writeMemory(livePreset, loadPreparedPreset(prepared));
    // 530 instructions for the erased-region factory read. The caller
    // reloads its arguments and flags before applying the record.
    advance(cycle + 530 + prepared.extraReadTicks);
    setReg(ArmRegister::R0, presetReadReturn);
    setReg(ArmRegister::Pc, presetReadReturn);
    return true;
}

void HeadlessArm::startNativeRecall(HeadlessArmClock& scheduler) {
    startClock(scheduler, ClockedArmPath::NativeRecallEffects);
    const auto bank = load(0x4000050c);
    const bool amp = bank == 0x8001b3e0;
    const bool direct = bank == 0x8001b360;
    if ((!amp && !direct) || load(0x400022d6, 2) != 0x0600 || load(manualMode, 1) != load(0x400023ea, 1) ||
        load(0x40002324, 1) || load(0x40002327, 1) || load(0x400023e8, 1) ||
        load(0x400023ec, 1) || load(0x40000a4c) || !load(0x40000b8c))
        fail("Unexpected warmed native recall state", livePreset);
    recallPresets = prepareRecallPresets();
    nativePresetFlash = presetFlashImage();
    nativeGlobalFlash = globalFlashImage();
    nativeModelFlash = modelFlashImage();
    closeCpu();
}

std::vector<std::uint8_t> HeadlessArm::presetFlashImage() {
    if (!cpu)
        return nativePresetFlash;
    std::vector<std::uint8_t> image(presetFlashSize);
    readMemory(presetFlashBase, image);
    return image;
}

std::vector<std::uint8_t> HeadlessArm::globalFlashImage() {
    if (!cpu)
        return nativeGlobalFlash;
    std::vector<std::uint8_t> image(globalFlashSize);
    readMemory(globalFlashBase, image);
    return image;
}

std::vector<std::uint8_t> HeadlessArm::modelFlashImage() {
    if (!cpu)
        return nativeModelFlash;
    std::vector<std::uint8_t> image(modelFlashSize);
    readMemory(modelFlashBase, image);
    return image;
}

void HeadlessArm::closeCpu() {
    if (!cpu || pendingSpi || selectStart)
        fail("Cannot close ARM with an invalid or active SPI state", spiData);
    auto snapshot = std::make_unique<std::array<std::uint8_t, 0x4000>>();
    readMemory(sram, *snapshot);
    nativeSram = std::move(snapshot);
    cpu.reset();
}

void HeadlessArm::leaveManual() {
    if (!load(manualMode, 1))
        return;
    RecallPreset preset;
    readMemory(livePreset, preset);
    writeMemory(manualPreset, preset);
    store(manualMode, 0, 1);
    store(0x40002320, 1, 1);
}

void HeadlessArm::originalPanelMidi(bool program, unsigned number, unsigned value) {
    // The clocked panel fixture injects a decoded DAW event while a panel
    // workflow owns the foreground. It does not service MIDI TX or echo.
    constexpr auto parsed = 0x40000ea4u;
    const auto previous = load(parsed);
    store(parsed, (program ? 0xc0u : 0xb0u) | (number << 8) | (value << 16)
                  | ((program ? 2u : 1u) << 24), 4);
    if (load(saveMode, 1)) {
        originalSaveInput(program ? 10 : 0x80, 6, program ? 10 : 9, number);
    } else {
        // Preserve the three-byte receiver and dispatch prologue when
        // the fixture injects a decoded Control Change.
        if (!program)
            advance(cycle + 780);
        call(0x800182b8, {});
        drainApplicationQueue();
    }
    store(parsed, previous, 4);
    if (!load(saveMode, 1))
        refreshScheduledPanel();
}

bool HeadlessArm::decodedPanelMidi() {
    return load(manualMode, 1) || load(0x40002344, 1) || load(0x40002188);
}

void HeadlessArm::panelProgram(unsigned program, bool report, int arrow, std::optional<std::uint8_t> channel) {
    if (tunerActive()) {
        leaveTuner(program);
        return;
    }
    if (load(defaultsMenu, 1))
        return;
    if (cpu) {
        if (report) {
            call(0x80016550, {program - 1});
            refreshScheduledPanel();
        } else if (!program || load(saveMode, 1) || decodedPanelMidi()) {
            originalPanelMidi(true, program, 0);
        } else {
            const auto wireChannel = channel.value_or(midiReceiveChannel());
            if (!midiMessage({static_cast<std::uint8_t>(0xc0 | wireChannel), static_cast<std::uint8_t>(program)}))
                fail("Original ARM rejected an enabled MIDI channel", wireChannel);
        }
        return;
    }
    if (load(saveMode, 1)) {
        if (program && program <= programCount)
            selectSaveDestination(program - 1);
        else
            changeSaveMode(false);
        return;
    }
    if (program == programCount + 1) {
        enterTuner();
        return;
    }
    if (!program) {
        if (load(manualMode, 1)) {
            // Repeated PC 0 still passes through 0x800182b8 and the application queue.
            advance(cycle + 282 + advanceApplicationQueue());
            refreshScheduledPanel();
            return;
        }
        enterManual(false);
        return;
    }
    const bool leavingManual = load(manualMode, 1) != 0;
    int adjustment = 0, tail = 0;
    if (arrow) {
        adjustment = -721 + 348 * leavingManual;
        tail = -29 + 198 * leavingManual;
        const auto slot = load(activeChannel, 1);
        if (arrow > 0 || slot == 0)
            adjustment += 3;
    } else if (report) {
        adjustment = -768 + 354 * leavingManual;
    } else if (decodedPanelMidi()) {
        adjustment = -527 + 349 * leavingManual;
        // On leaving Manual, 0x80017fd0 refreshes Tap using the incoming tempo.
        tail = -40 - 81 * leavingManual;
    }
    recallNativePreset(program, 2013 + adjustment, 338 + tail, report ? std::optional{0u} : std::nullopt);
    if (report)
        reportProgram(program);
}

void HeadlessArm::enterManual(bool report) {
    if (load(manualMode, 1))
        return;
    if (cpu) {
        call(report ? 0x800167a8 : 0x80016784, {0});
        refreshScheduledPanel();
        return;
    }
    const auto queue = report ? 0 : advanceApplicationQueue();
    const bool unedited = !load(presetEdited, 1);
    const auto display = resetPanelRecall();
    store(manualMode, 1, 1);
    store(0x40002320, 1, 1);
    RecallPreset preset;
    const auto setup = prepareManualTone(preset);
    applyNativePreset(preset, (report ? 3662 : 3886) + queue + display + setup + 12 * unedited);
    store(presetEdited, 0, 1);
    if (report)
        reportProgram(0);
    refreshScheduledPanel();
    // Both entry paths return through the mode refresh and display callbacks.
    const auto returnTicks = (report ? 738 : 740) + 72 * unedited;
    advance(cycle + returnTicks - 73 * (preset[0x28] == 5));
}

unsigned HeadlessArm::prepareManualTone(RecallPreset& preset) {
    readMemory(manualPreset, preset);
    constexpr std::array offsets{0x09u, 0x0bu, 0x0cu, 0x0du, 0x0fu, 0x23u, 0x29u};
    for (unsigned index = 0; index < offsets.size(); ++index)
        preset[offsets[index]] = load(0x40000102 + index * 0x2c, 2) / 4;
    const auto model = load(0x4000057a, 1);
    const auto slot = load(0x80023511 + load(0x40000576, 1), 1);
    preset[8] = model;
    preset[0x0a] = preset[9];
    preset[0x28] = slot;
    preset[0x3b] = preset[0x3a];
    preset[5] = 1;
    preset[0x12] = load(0x40002309, 1);
    store(0x40002329, preset[0x12], 1);
    store(0x400000d6, load(0x400000d5, 1), 1);
    applyManualTweak(preset, slot);
    writeMemory(livePreset, preset);

    // 0x800111bc initializes the knob-dependent effect before selectors,
    // then sends the complete amplifier and effects state.
    const auto amplifierRead = nativeSelectAmplifier(model, 0, SelectionSource::ManualSetup);
    const auto effectRead = nativeSelectEffect(slot, 0, SelectionSource::ManualSetup);
    readMemory(livePreset, preset);
    // Instruction counts from 0x800111bc to 0x800109c0 with initialized,
    // erased defaults. Slot 5 runs the rate interpolation before selection.
    constexpr std::array setup{323u, 323u, 285u, 335u, 347u, 518u, 289u, 330u,
                               371u, 362u, 298u, 350u, 391u, 391u, 391u, 403u};
    auto entry = setup[slot] + !model + amplifierRead + effectRead;
    if (slot == 5) {
        constexpr auto rateTable = 0x8001bb0c;
        entry += effectTweakInterval(romImage, rateTable, preset[0x29]).ticks
               - effectTweakInterval(romImage, rateTable, 0).ticks;
    }
    return entry;
}

unsigned HeadlessArm::persistPanelSettings(bool countEncoderFlags) {
    if (!load(0x40002335, 1) || !load(0x40002320, 1))
        return 13;
    std::array<std::uint8_t, 504> payload;
    payload.fill(0xff);
    for (const auto [source, offset] : {std::pair{livePreset, 0u}, std::pair{manualPreset, 112u}}) {
        RecallPreset tone;
        readMemory(source, tone);
        std::ranges::copy(encodeCompactPreset(tone), payload.begin() + offset);
    }
    for (const auto [effect, offset] : {std::pair{false, 0xe0u}, {true, 0x11cu}}) {
        std::array<std::uint8_t, 22> work;
        readMemory(effect ? effectDefaults.work : ampDefaults.work, work);
        std::ranges::copy(encodeModelDefaults(effect, work), payload.begin() + offset);
    }
    constexpr std::uint32_t settings = 0x40000a78;
    payload[0x158] = load(settings, 1);
    payload[0x159] = load(manualMode, 1) != 0;
    readMemory(activeChannel, std::span{payload}.subspan(0x15a, 6));
    payload[0x162] = load(settings + 0x0c, 1);
    payload[0x163] = load(settings + 0x10) - 436;
    payload[0x164] = load(settings + 0x14, 1) != 0;
    payload[0x165] = 0;
    const auto ticks = commitFlashSlot(nativeGlobalFlash, globalSnapshotSize, 0x47, 0, 1, payload);
    store(0x40002320, 0, 1);
    const std::span<const std::uint8_t> compact = payload;
    // The stand-alone 0x800120b8 call uses two compact encodes. Each set
    // bit in their first byte takes the seven-instruction branch at 0x8000a866.
    const auto encodeTicks = countEncoderFlags
        ? 20'783 + 7 * (std::popcount(compact[0]) + std::popcount(compact[112])) : 20'847;
    return encodeTicks + compactBooleanCount(compact) + compactBooleanCount(compact.subspan(112)) + ticks;
}

std::pair<unsigned, unsigned> HeadlessArm::persistChannelTone(unsigned slot) {
    auto tone = RecallPreset{};
    readMemory(livePreset, tone);
    tone[0x18] = tone[0x19];
    tone[0x3a] = tone[0x3b];
    writeMemory(livePreset, tone);
    const auto compact = encodeCompactPreset(tone);
    const auto writeTicks = commitFlashSlot(nativePresetFlash, presetSnapshotSize, 0x53, slot, 144, compact);
    recallPresets = prepareRecallPresets();
    leaveManual();
    const auto old = load(activeChannel, 1);
    store(activeChannel, slot, 1);
    if (old != slot || load(presetEdited, 1))
        store(0x40002320, 1, 1);
    tone = loadPreparedPreset(recallPresets->slots[slot]);
    tone[0x19] = tone[0x18];
    tone[0x3b] = tone[0x3a];
    writeMemory(livePreset, tone);
    store(presetEdited, 0, 1);
    return {compactBooleanCount(compact) + writeTicks + recallPresets->slots[slot].extraReadTicks,
            std::popcount(compact[0])};
}

void HeadlessArm::saveChannel() {
    const auto slot = load(saveDestination);
    changeSaveMode(false);
    const auto queue = advanceApplicationQueue() / 2; // Modal input enqueues without advancing its acquisition clock.
    const bool leavingManual = load(manualMode, 1) != 0;
    const auto old = load(activeChannel, 1);
    const auto writeTicks = persistChannelTone(slot).first;
    const auto globalTicks = persistPanelSettings();
    const bool changed = old != slot;
    if (changed)
        reportProgram(slot + 1);
    // 0x800167fc adds the channel encoder, skip-upload recall and report
    // epilogue. The copy and normal display restoration add work after Manual.
    advance(cycle + 5'493 + queue + 680 * leavingManual + writeTicks + globalTicks - 19 * !changed);
    refreshScheduledPanel();
}

void HeadlessArm::applyImportedTone(RecallPreset tone, unsigned entryTicks) {
    const bool manual = load(manualMode, 1);
    leaveManual();
    tone[0x19] = tone[0x18];
    tone[0x3b] = tone[0x3a];
    writeMemory(livePreset, tone);
    applyNativePreset(tone, entryTicks + 349 * manual);
    advance(cycle + 213 + 5 * markPresetEdited());
}

unsigned HeadlessArm::blinkImportedPresetLed() {
    const auto led = ledRecords + 6 * 10;
    const auto ticks = setPanelLed(6, 3);
    store(led + 4, 0, 2);
    store(led + 6, 1000, 2);
    store(led + 9, 1, 1);
    return ticks;
}

void HeadlessArm::importIndexedTone(unsigned slot) {
    const auto ledTicks = blinkImportedPresetLed();
    const bool changed = slot != load(activeChannel, 1);
    const auto [writeTicks, flags] = persistChannelTone(slot);
    const auto globalTicks = persistPanelSettings(true);
    // Include the Save LED, skip-upload recall and global settings epilogue.
    advance(cycle + 5'308 + ledTicks + 7 * flags + 4 * changed + writeTicks + globalTicks);
}

void HeadlessArm::storeImportedBank(std::span<const RecallPreset> bank, unsigned decodeTicks) {
    const auto ledTicks = blinkImportedPresetLed();
    std::array<std::uint8_t, programCount * compactPresetSize> compact;
    auto output = compact.begin();
    unsigned encodeTicks = 0;
    for (const auto& preset : bank) {
        const auto record = encodeCompactPreset(preset);
        encodeTicks += 4'490 + 7 * std::popcount(record[0]) + compactBooleanCount(record);
        output = std::ranges::copy(record, output).out;
    }
    const auto writeTicks = commitFlashRecords(nativePresetFlash, presetSnapshotSize, 0x53, 0, 144, compactPresetSize, compact);
    recallPresets = prepareRecallPresets();
    // 0x80015f88 dispatches once per record and once after committing.
    advance(cycle + decodeTicks + encodeTicks + writeTicks + 1033 + ledTicks + 746 * (programCount - 1));
    // The final bank callback, 0x80015fc2, calls 0x80015d2c with slot zero.
    recallNativePreset(1, 1241 + 349 * (load(manualMode, 1) != 0), 215, 0, true);
}

void HeadlessArm::applyManualTweak(RecallPreset& preset, unsigned slot) {
    // 0x8000ff58(0) prepares the corresponding preset field without sending SPI.
    const auto position = preset[0x29];
    using enum PresetEffectFamily;
    switch (presetEffectRoutes[slot].family) {
    case Chorus:
        preset[4] = 1;
        if (slot == 1 || slot == 3 || slot == 13 || slot == 15)
            preset[0x2c] = position;
        else {
            preset[0x2a] = position;
            preset[0x2b] = 0;
        }
        break;
    case Rotary:
        preset[4] = 1;
        break;
    case Tremolo:
        preset[4] = 1;
        if (slot == 5) {
            const auto period = effectTweakInterval(romImage, 0x8001bb0c, position).value;
            preset[0x3e] = period;
            preset[0x3f] = period >> 8;
        } else {
            preset[0x3c] = position;
        }
        break;
    case DelayOnly:
        if (slot == 6) {
            preset[3] = 1;
            preset[0x1a] = position;
        }
        break;
    case Compressor:
        preset[0x32] = position;
        break;
    case Swell:
        preset[0x39] = position;
        break;
    }
}

unsigned HeadlessArm::resetPanelRecall() {
    // 0x80015cac cancels the panel overlays and resets LED modes before loading the slot.
    store(0x400023e1, 0, 1);
    store(0x400023e2, 0, 1);
    store(0x400020fc, 0, 4);
    store(0x40002100, 0, 4);
    store(0x40002104, 0, 4);
    unsigned overlayTicks = 2 * setPanelCharacter(0, ' '); // The two overlay helpers both blank digit 0.
    overlayTicks += setPanelLed(9, 0);
    overlayTicks += setPanelLed(10, 0);
    overlayTicks += setPanelLed(7, 2);

    return overlayTicks;
}

void HeadlessArm::recallNativePreset(std::uint8_t program, unsigned entryTicks, unsigned tailTicks,
                                     std::optional<unsigned> queuedTicks, bool bankImport) {
    if (!recallPresets || program < 1 || program > programCount)
        fail("Unsupported native Program Change", program);
    const auto decodedManualExit = !queuedTicks && load(manualMode, 1);
    const auto queueTicks = queuedTicks ? *queuedTicks : advanceApplicationQueue();
    leaveManual();
    const auto overlayTicks = resetPanelRecall();

    // 0x80011278 selects the slot and mirrors the two pedal fields after the lookup.
    const auto slot = program - 1;
    const bool changed = slot != load(activeChannel, 1);
    if (changed) {
        store(activeChannel, slot, 1);
        store(0x40002320, 1, 1);
    }
    const auto& prepared = recallPresets->slots[slot];
    auto preset = loadPreparedPreset(prepared);
    preset[0x3b] = preset[0x3a];
    preset[0x19] = preset[0x18];
    writeMemory(livePreset, preset);
    // Include the timing from the caller's entry point to the first SHI launch.
    applyNativePreset(preset, entryTicks + 5 * changed + queueTicks + overlayTicks + prepared.extraReadTicks);

    // 0x8000f698 marks the panel dirty only when the edited flag changes.
    const bool edited = load(presetEdited, 1) != 0;
    if (edited) {
        store(presetEdited, 0, 1);
        store(0x40002320, 1, 1);
    }
    const auto tapTicks = refreshPanelTap();
    // Fixed instructions after the last SHI byte, plus the conditional panel work.
    const auto displayTicks = (bankImport || decodedManualExit) ? refreshNativeNormalDisplay() : finishRecallPanel();
    advance(cycle + tailTicks + 5 * edited + tapTicks + displayTicks);
    ++nativeRecalls;
}

void HeadlessArm::applyNativePreset(const RecallPreset& preset, unsigned entryTicks) {
    // Request 3 at 0x800109c0 wraps both preset groups in the outer transition.
    store(0x400022d6, 1, 1);
    clockedXWrite(entryTicks, 0xb, 0x020000);
    applyPresetAmplifier(preset, 183);
    advance(cycle + 15);
    clockedEffectControls(preset);
    ++effectCounts[2];
    clockedXWrite(161, 0xb, 0x001800);
    store(0x400022d6, 0, 1);
    store(0x40002323, 1, 1);
}

void HeadlessArm::applyPresetAmplifier(const RecallPreset& preset, unsigned entryTicks) {
    // 0x80010768 suppresses the setters before calculating the amplifier and its related controls.
    const bool insidePreset = load(effectTransition, 1) & 1;
    store(0x400022bc, 0, 1);
    store(0x4000231f, 0, 1);
    store(0x400023ce, 0, 1);
    advance(cycle + entryTicks);
    clockedAmplifier(true);
    advance(cycle + 1);
    cacheRecallGate(preset);
    advance(cycle + 1);
    cacheRecallReverb(preset);
    advance(cycle + 1);
    cacheRecallPedal(preset);
    advance(cycle + 6);
    clockedAmplifier(false);
    clockedAmplifierUpload(insidePreset);
    advance(cycle + (insidePreset ? 194 : 144));
    applyRecallPedal();
    clockedCabinet(preset[0x27], 6, insidePreset);

    // DIRECT takes the ROM interpolation path in 0x8000aea0 before the SHI write.
    const bool direct = load(0x4000050c) == 0x8001b360;
    store(0x400022ca, preset[0x26], 1);
    const auto air = direct ? recallAirGain(romImage, preset[0x26]) : RecallEffectWrite{0xd9, 0, 0};
    clockedXWrite((direct ? 488 : 307) + air.interpolationTicks + !insidePreset, air.address, air.value);
    advance(cycle + (direct ? 137 : 136));
    refreshRecallReverb();
    ++effectCounts[1];
    advance(cycle + 1);
    applyRecallGate();
}

void HeadlessArm::clockedAmplifierUpload(bool insidePreset) {
    // 0x80009ce0 enters the amplifier subtransition and uploads the
    // calculated cache after 0x8000b600 fades and requests the DSP reset.
    store(0x400022bc, 1, 1);
    clockedXWrite(171, 0xb, 0x020000);
    clockedAmplifierFade();
    clockedShiWord(cycle + 301, 4);
    clockedShiWord(cycle + 267, 34);
    clockedShiWord(cycle + 265, 0x140);
    for (unsigned index = 0; index < 34; ++index)
        clockedShiWord(cycle + (index ? 275 : 273), load(0x4000029c + 4 * index));
    clockedXWrite(300, 0x17, load(0x40000330));
    clockedXWrite(282, 0x19, load(0x40000334));
    clockedXWrite(282, 0x1b, load(0x40000338));
    clockedXWrite(281, 0x16, 0x7fffff);
    clockedXWrite(292, 0xb, 0x001800);
    if (insidePreset)
        store(0x400022d7, 4, 1); // The cabinet exit releases the shared fade.
    else
        clockedAmplifierRestore(338);
}

void HeadlessArm::clockedAmplifierFade() {
    advance(cycle + 165);
    clockedGainFade();
    clockedFeatureWrite(164, 0, 1);
    clockedXWrite(284, 0x32, 1);
}

void HeadlessArm::clockedAmplifierRestore(unsigned gap) {
    clockedFeatureWrite(gap, 1);
    clockedXWrite(286, 0xe4, 0x7fffff);
    clockedXWrite(285, 0xe2, load(0x40000298));
}

void HeadlessArm::clockedCabinet(unsigned cabinet, unsigned entryTicks, bool insidePreset) {
    // 0x8000ade0 selects a bank if the routing callback invalidated it.
    // Cabinet gain, reconstruction and the remaining filters are separate ROM streams.
    const bool clamp = cabinet >= 16;
    cabinet = clamp ? 0 : cabinet;
    auto bank = load(cabinetBank);
    const bool sameCabinet = cabinet == load(0x400022cc, 1);
    if (!sameCabinet || !bank) {
        clockedXWrite(entryTicks + 178 + clamp + 4 * sameCabinet, 0xb, 0x020000);
        if (!insidePreset)
            clockedAmplifierFade();
        unsigned bankTicks = 0;
        if (!bank) {
            if (load(0x400022cd, 1) == 1) {
                constexpr std::array alternateBanks{0x8001b3e0u, 0x8001b3a0u, 0x8001b460u, 0x8001b420u};
                const auto choice = load(0x400022cb, 1);
                bank = alternateBanks[choice <= 3 ? choice : 0];
                bankTicks = choice == 1 ? 14 : choice == 2 ? 16 : 18;
            } else {
                bank = 0x8001b360;
                bankTicks = 7;
            }
            store(cabinetBank, bank, 4);
        }
        advance(cycle + (insidePreset ? 179 : 148) + bankTicks);
        const auto selector = clockedCabinetStream(load(bank + 4 * cabinet)).first;
        const auto reconstruction = load(0x8001b350 + 4 * load(selector, 1));
        advance(cycle + 9);
        clockedCabinetStream(reconstruction);
        advance(cycle + 3);
        clockedCabinetStream(selector + 1);
        clockedXWrite(157, 0xb, 0x001800);
    } else {
        clockedXWrite(entryTicks + 171 + clamp, 0xb, 0x001800);
    }
    store(0x400022cc, cabinet, 1);
    store(0x400022d7, 6, 1);
    clockedAmplifierRestore(insidePreset ? 374 : 338);
}

unsigned HeadlessArm::setPanelCharacter(unsigned index, unsigned character) {
    // 0x8000e530 remembers the base display while a temporary overlay is visible.
    store(0x4000230a + index, character, 1);
    return load(0x40000a4c) ? 0 : setVisiblePanelCharacter(index, character);
}

unsigned HeadlessArm::setVisiblePanelCharacter(unsigned index, unsigned character) {
    // 0x80011c24 and 0x80011d0c cache the visible character, glyph and GPIO mask.
    const auto first = load(0x40000ba0), last = load(0x40000b9c);
    const auto glyph = character >= first && character <= last ? load(load(0x40000bb0) + character - first, 1) : 0;
    store(0x4000232d + index, character, 1);
    store(0x40002330 + index, glyph, 1);
    std::uint32_t segments = 0;
    for (unsigned bit = 0; bit < 7; ++bit)
        segments |= ((glyph >> bit) & 1) << (23 - bit);
    const auto mask = 0x40000b90 + 4 * index;
    store(mask, (load(mask) & ~0xfe0000u) | segments, 4);
    return 4 * std::popcount(glyph);
}

unsigned HeadlessArm::setPanelLed(unsigned index, unsigned mode) {
    const auto led = ledRecords + 10 * index;
    if (index == 7)
        tapLedChangedAt = cycle;
    const auto on = load(led + 6, 2);
    store(led + 1, mode, 1);
    store(led + 2, on ? on : load(0x400000ce, 2), 2);
    store(led + 8, 1, 1);
    store(led + 9, 0, 1);
    return on ? 0 : 3; // 0x8000df58 falls back to the default on duration when it is zero.
}

unsigned HeadlessArm::refreshPanelTap() {
    // 0x80015ccc keeps Tap steady for short delays and configures the two blink intervals otherwise.
    const auto tempo = load(delayMilliseconds, 2);
    const bool blink = tempo >= 150;
    store(0x400023f2, blink, 1);
    if (blink) {
        store(0x40002160, tempo - 100, 4);
        store(0x40002164, 100, 4);
        store(ledRecords + 70 + 4, std::min(tempo - 100, 30'000u), 2);
        store(ledRecords + 70 + 6, 100, 2);
    }
    return (blink ? 145 + 2 * (tempo > 30'100) : 72) + setPanelLed(7, blink ? 2 : 1);
}

unsigned HeadlessArm::finishRecallPanel() {
    // 0x80017fd0 updates each visible cache only when its source changed.
    unsigned ticks = 0;
    const bool gate = load(livePreset + 6, 1) != 0;
    if (static_cast<std::uint32_t>(gate) != load(panelGate, 1)) {
        store(panelGate, gate, 1);
        ticks += 66 + gate + setPanelLed(5, gate);
    }
    const bool manual = load(manualMode, 1) != 0;
    const bool edited = !manual && load(presetEdited, 1) != 0;
    if (static_cast<std::uint32_t>(edited) != load(panelEdited, 1)) {
        store(panelEdited, edited, 1);
        ticks += 74 + edited + setPanelLed(1, edited);
    }
    if (manual != bool(load(0x400023ea, 1))) {
        store(0x400023ea, manual, 1);
        ticks += setPanelLed(2, manual) + 74;
        if (manual) {
            ticks += setPanelCharacter(1, ' ') + setPanelCharacter(2, ' ');
        } else {
            store(panelChannel, 0xff, 1);
        }
    }
    const auto slot = load(activeChannel, 1);
    if (!manual && !load(saveMode, 1) && slot != load(panelChannel, 1)) {
        store(panelChannel, slot, 1);
        ticks += 283 + 2 * divisionTicks(slot, 4);
        ticks += setPanelCharacter(1, '1' + slot / 4);
        ticks += setPanelCharacter(2, 'A' + slot % 4);
    }
    const auto tempo = load(delayMilliseconds, 2);
    if (tempo != load(panelTempo, 2)) {
        store(panelTempo, tempo, 2);
        ticks += 9 + refreshPanelTap();
    }
    return ticks;
}

unsigned HeadlessArm::advanceApplicationQueue(bool batchedConsumer) {
    // An accepted control enqueues and consumes one normal application event.
    // 0x80009fc4 and 0x80009f78 execute three extra instructions per cursor wrap.
    if (load(applicationQueue) != 0)
        fail("Expected an empty ARM application event queue", applicationQueue);
    unsigned ticks = 0;
    // The consumer at 0x8001832c lazily caches half the ring capacity.
    if (batchedConsumer && !load(queueBatchThreshold)) {
        store(queueBatchThreshold, 8, 4);
        ticks += 46;
    }
    for (const auto offset : {4u, 8u}) {
        const auto next = load(applicationQueue + offset) + 1;
        if (next > 16)
            fail("Invalid ARM application event cursor", next);
        store(applicationQueue + offset, next % 16, 4);
        if (next == 16)
            ticks += 3;
    }
    return ticks;
}

std::optional<unsigned> HeadlessArm::acquirePanelPot(unsigned descriptor, unsigned position,
                                                     unsigned pickupReturnTicks) {
    constexpr std::uint32_t panelBaseline = 0x400020f8, activePot = 0x400020fc, potTimer = 0x40002100;
    if (load(activePot) != descriptor) {
        store(activePot, descriptor, 4);
        store(panelBaseline, position, 4);
        store(potTimer, 0, 4);
        advance(cycle + pickupReturnTicks);
        return std::nullopt;
    }
    unsigned pickupTicks = 0;
    if (!load(potTimer)) {
        const auto difference = int(position) - int(load(panelBaseline));
        if (std::abs(difference) < 5) {
            advance(cycle + pickupReturnTicks + 18 + (difference < 0));
            return std::nullopt;
        }
        pickupTicks = 22 + (difference < 0);
    }
    store(potTimer, 200, 4);
    return pickupTicks;
}

unsigned HeadlessArm::panelComparison(unsigned position, unsigned stored, bool stepped, bool alternateAmp) {
    auto ticks = setPanelCharacter(0, '>');
    ticks += setPanelLed(9, position == stored || (!stepped && position < stored));
    ticks += setPanelLed(10, position == stored || (!stepped && position > stored));
    ticks += setPanelLed(7, alternateAmp);
    return ticks;
}

void HeadlessArm::nativePanelControl(unsigned id, unsigned position, bool tap, bool save) {
    struct Route {
        unsigned id, cc, tapCc, offset, tapOffset, manualPickupReturnTicks;
        int entryAdjustment, tapEntryAdjustment;
    };
    // Descriptor order at 0x8001d180. Offsets are relative to the unpacked tone.
    constexpr std::array routes{
        Route{0x11, 12, 12, 0x08, 0x08,  0,  -955,  -938},
        Route{0x04, 14, 32, 0x0b, 0x19, 40,  -688, -1372},
        Route{0x05, 17, 26, 0x0f, 0x01, 42,  -752,  -929},
        Route{0x08, 13, 25, 0x09, 0x00, 44,  -795,  -888},
        Route{0x09, 19, 71, 0x28, 0x27,  0, -1337, -1282},
        Route{0x0e, 15, 34, 0x0c, 0x1a, 48,  -881, -1367},
        Route{0x13, 18, 38, 0x23, 0x20, 52, -1256, -1047},
        Route{0x17, 16, 27, 0x0d, 0x02, 54, -1058,  -938},
    };
    store(0x400023e4, tap, 1);
    store(0x400023e5, save, 1);
    if (id == 0x19) {
        nativeEffectTweak(position, tap, save);
        return;
    }
    const auto route = std::ranges::find(routes, id, &Route::id);
    const auto descriptor = 0x8001d180 + 16 * (route - routes.begin());
    const bool selector = id == 0x11 || id == 9;
    unsigned pickupTicks = 0;
    if (selector) {
        store(0x400020fc, 0, 4);
        store(0x40002100, 0, 4);
    } else {
        const auto pickup = acquirePanelPot(descriptor, position,
                                            load(manualMode, 1) ? route->manualPickupReturnTicks : 56);
        if (!pickup)
            return;
        pickupTicks = *pickup;
    }
    const auto cc = tap ? route->tapCc : route->cc;
    const bool boost = cc >= 25 && cc <= 27;
    if (id == 0x11 && tap)
        position = load(0x80023501 + position, 1);
    else if (id == 9)
        position = tap ? (position + 15) % 16 : load(0x80023511 + position, 1);
    else if (boost)
        position = position >= 128;

    if (save) {
        const auto queue = advanceApplicationQueue();
        const auto stored = load(livePreset + (tap ? route->tapOffset : route->offset), 1);
        const auto scale = selector || boost ? 1u : 4u;
        const bool alternateAmp = id == 0x11 && stored >= 16;
        if (alternateAmp && position < 16)
            position += 16;
        const auto displayTicks = panelComparison(position / scale, stored / scale, selector, alternateAmp);
        advance(cycle + 680 + displayTicks + pickupTicks + queue);
        return;
    }
    const int adjustment = (tap ? route->tapEntryAdjustment : route->entryAdjustment) + int(pickupTicks);
    if (selector) {
        const int entry = int(advanceApplicationQueue()) + adjustment;
        if (cc == 12) {
            nativeSelectAmplifier(position, entry, SelectionSource::Panel);
            reportAmplifierSettings(position);
            // 0x80016354 adds 50 instructions for model 4's Drive 2 report.
            advance(cycle + (tap ? 1087 : 1091) + 50 * (position == 4) + 6 * (tap && load(manualMode, 1)));
        } else if (cc == 19) {
            nativeSelectEffect(position, entry, SelectionSource::Panel);
            const auto reportTicks = reportEffectSettings(position);
            constexpr std::array reports{391u, 391u, 412u, 398u, 720u, 573u, 447u, 538u,
                                         408u, 281u, 143u, 221u, 738u, 738u, 516u, 745u};
            advance(cycle + (load(manualMode, 1) ? reportTicks : reports[position]));
        } else {
            nativeSelectCabinet(position, entry);
        }
    } else if (cc == 18 || cc == 38) {
        nativeReverbControl(cc, position, adjustment, true);
    } else if (cc == 32 || cc == 34) {
        nativeDelayControl(cc, position, adjustment, true);
    } else {
        nativeAmplifierControl(cc, position, adjustment, true);
    }
}

void HeadlessArm::nativeEffectTweak(unsigned position, bool tap, bool save) {
    const auto pickup = acquirePanelPot(0x8001d200, position, 56);
    if (!pickup)
        return;
    const auto pickupTicks = *pickup;
    if ((load(0x40000a54) & 0x30) || !load(effectWriteGate, 1))
        fail("Native Effect Tweak requires the normal panel mode and open effect gate", 0x54);
    if (save) {
        // Both modifier combinations select event 0x12 and compare six-bit readings.
        const auto queueTicks = advanceApplicationQueue();
        const auto physical = position / 4;
        const auto stored = load(livePreset + 0x29, 1) / 4;
        const auto displayTicks = panelComparison(physical, stored, false, false);
        advance(cycle + (physical < stored ? 679 : physical == stored ? 681 : 685)
                + displayTicks + pickupTicks + queueTicks + tap);
        return;
    }
    const auto slot = load(livePreset + 0x28, 1);
    if (slot >= presetEffectRoutes.size())
        fail("Unexpected Effect Tweak selector", slot);
    const bool manual = load(manualMode, 1);
    const auto manualEditTicks = 6 * (manual && !load(presetEdited, 1));
    if (tap) {
        const auto queueTicks = advanceApplicationQueue();
        const bool firstEdit = !manual && markPresetEdited();
        const auto descriptor = load(activeEffectDescriptor);
        const auto interval = effectTweakInterval(romImage, load(descriptor + 28), position);
        const auto entry = 370 + nineHalfwordTableTicks + interval.ticks + pickupTicks + queueTicks
                         + 28 * firstEdit + manualEditTicks;
        const auto tail = clockedTapInterval(interval.value, entry);
        store(0x40002104, 0, 4);
        const auto displayTicks = setPanelCharacter(0, ' ');
        advance(cycle + tail + 53 + displayTicks);
        return;
    }
    const bool flangerUp = slot == 1 || slot == 13;
    const bool flangerDown = slot == 3 || slot == 15;
    const auto mapTicks = flangerUp || flangerDown ? divisionTicks(position, 2, true) : 0;
    if (flangerUp)
        position = 128 + position / 2;
    if (flangerDown)
        position = 127 - position / 2;

    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = !manual && markPresetEdited();
    store(livePreset + 0x29, position, 1);
    const auto descriptor = load(activeEffectDescriptor);
    const auto mask = load(descriptor + 4);
    const bool stereo = load(stereoEffects, 1) != 0;
    // Entry counts from the panel adapter to each call inside 0x8000ff58.
    constexpr std::array entries{429u, 430u, 428u, 435u, 437u, 454u, 437u, 443u,
                                 445u, 445u, 0u, 449u, 451u, 456u, 451u, 461u};
    advance(cycle + entries[slot] + pickupTicks + mapTicks + queueTicks + 28 * firstEdit + manualEditTicks);
    using enum PresetEffectFamily;
    const auto family = presetEffectRoutes[slot].family;
    if (family == Chorus || family == Rotary || family == Tremolo) {
        store(livePreset + 4, 1, 1);
        store(modulationEnabled, 1, 1);
        if (slot == 5) {
            const auto period = effectTweakInterval(romImage, 0x8001bb0c, position);
            store(livePreset + 0x3e, period.value, 2);
            advance(cycle + nineHalfwordTableTicks + period.ticks);
        }
        restoreModulation(mask, stereo);
    }

    unsigned tail = 400;
    switch (family) {
    case Chorus:
        if (flangerUp || flangerDown) {
            store(livePreset + 0x2c, position, 1);
            store(0x4000230d, position, 1);
            const auto feedback = modulationFeedback(position);
            clockedXWrite(180 + feedback.interpolationTicks, feedback.address, feedback.value);
            tail = 401;
        } else {
            store(livePreset + 0x2a, position, 2);
            const auto depth = chorusFlangerDepth(romImage, slot, position, load(0x4000229c, 2));
            store(depth.address, depth.value, 2);
            clockedXWrite(161 + depth.interpolationTicks, 0x101, depth.value << 14);
            tail = 402;
        }
        break;
    case Rotary: {
        store(0x40002315, position, 1);
        const auto depth = rotaryDepth(romImage, load(0x4000229e, 2), position);
        clockedXWrite(417 + depth.interpolationTicks, depth.address, depth.value);
        tail = 402;
        break;
    }
    case Tremolo:
        if (slot == 5) {
            const auto period = load(livePreset + 0x3e, 2);
            const auto cacheTicks = cacheModulationPeriod(tremoloPeriod, period, 25, load(descriptor + 24, 1));
            const auto rate = oscillatorRate(period);
            clockedXWrite(163 + cacheTicks + rate.interpolationTicks, rate.address, rate.value);
            tail = 401;
        } else {
            store(livePreset + 0x3c, position, 1);
            store(tremoloMix, position, 1);
            advance(cycle + 14);
            clockedTremoloMix();
            tail -= 135;
        }
        break;
    case DelayOnly:
        if (slot == 6) {
            store(livePreset + 3, 1, 1);
            store(livePreset + 0x1a, position, 1);
            store(delayEnabled, 1, 1);
            restoreDelay(mask, stereo);
            store(delayLevelControl, position, 1);
            advance(cycle + 14);
            clockedDelayLevel();
            tail -= 135;
        } else {
            tail = 696; // Bypass only stores the knob and updates the panel and report state.
        }
        break;
    case Compressor:
        store(livePreset + 0x32, position, 1);
        store(compressorRatio, position / 43, 1);
        advance(cycle + divisionTicks(position, 43, true));
        clockedCompressorRatio();
        tail = 407 - 142;
        break;
    case Swell:
        store(livePreset + 0x39, position, 1);
        store(swellRampControl, position, 1);
        clockedSwellRamp();
        tail -= 136;
        break;
    }

    store(0x40002104, 0, 4);
    const auto displayTicks = setPanelCharacter(0, ' ');
    // The physical knob calls 0x80012e88 and queues its converted CC 1 report.
    const bool send = queueMidiCc(0x8001cc7c, position);
    advance(cycle + tail + displayTicks + 3 * send);
}

void HeadlessArm::nativeAudioRouting(unsigned mask) {
    const auto queueTicks = advanceApplicationQueue();
    const bool headphones = mask & 1;
    const bool direct = headphones || (mask & 8);
    const bool stereo = headphones || (mask & 6) == 6;
    const auto entry = queueTicks + (headphones ? 0 : 6 + direct + stereo);
    const bool stereoChanged = static_cast<std::uint32_t>(stereo) != load(stereoRoute, 1);
    const auto stereoTail = stereoChanged ? clockedStereoRouting(stereo, entry + 315) : 0;
    if (static_cast<std::uint32_t>(direct) == load(directRoute, 1)) {
        advance(cycle + (stereoChanged ? stereoTail : 357 + entry));
        return;
    }

    // 0x80010a7c invalidates the bank, reloads the same cabinet slot, and restores A.I.R. Room.
    store(directRoute, direct, 1);
    store(0x400022cd, !direct, 1);
    store(cabinetBank, 0, 4);
    // With a cabinet reload, the loader is entered 19 ticks before the stereo-only return point.
    clockedCabinet(load(livePreset + 0x27, 1), stereoChanged ? stereoTail - 19 : 338 + entry, false);
    const auto room = load(livePreset + 0x26, 1);
    store(0x400022ca, room, 1);
    const auto gain = direct ? recallAirGain(romImage, room) : RecallEffectWrite{0xd9, 0, 0};
    clockedXWrite(308 + 181 * direct + gain.interpolationTicks, gain.address, gain.value);
    advance(cycle + 180 + direct);
}

unsigned HeadlessArm::clockedStereoRouting(bool stereo, unsigned entry) {
    store(stereoRoute, stereo, 1);
    store(stereoEffects, stereo, 1);
    if (!load(effectWriteGate, 1))
        fail("Native audio routing requires the open effect write gate", effectWriteGate);
    if (!stereo) {
        clockedFeatureWrite(174 + entry, 0, modulationStereoBits);
        clockedFeatureWrite(305, 0, delayStereoBit);
        return 189;
    }

    const auto mask = load(load(activeEffectDescriptor) + 4);
    const bool delay = load(delayEnabled, 1) != 0;
    if (!(mask & delayStereoBit))
        fail("Unexpected long-delay routing mask", mask);
    unsigned gap = 198 + entry;
    if (!load(modulationEnabled, 1)) {
        clockedFeatureWrite(178 + entry, 0, modulationStereoBits);
        gap = 309;
    } else {
        if (mask & 0x800) {
            clockedFeatureWrite(184 + entry, 0x800);
            gap = 315;
        }
        if (mask & 8) {
            clockedFeatureWrite(mask & 0x800 ? 305 : 188 + entry, 8);
            gap = 310;
        }
    }
    clockedFeatureWrite(gap + 5 * delay, delay ? delayStereoBit : 0, delay ? 0 : delayStereoBit);
    return 190 + delay;
}

void HeadlessArm::nativeControlChange(std::uint8_t control, std::uint8_t value) {
    if (!recallPresets)
        fail("Unsupported native MIDI Control Change", control);
    store(midiCcSuppressed, 0, 1);
    const bool manual = load(manualMode, 1);
    if (control == 12) {
        if (value >= 32) {
            // 0x80012714 rejects out-of-range values before the application queue.
            store(midiCcSuppressed, 1, 1);
            advance(cycle + (manual ? 943 : 1202 + 7 * load(presetEdited, 1)));
            return;
        }
        nativeSelectAmplifier(value, advanceApplicationQueue(), SelectionSource::Midi);
        return;
    }
    if (control == 71) {
        if (value >= 16) {
            // 0x80012730 rejects out-of-range values before the application queue.
            store(midiCcSuppressed, 1, 1);
            advance(cycle + (manual ? 1267 : 1535 + 7 * load(presetEdited, 1)));
            return;
        }
        nativeSelectCabinet(value, advanceApplicationQueue(), true);
        return;
    }
    if (control == 19) {
        if (value >= 16) {
            // 0x800127e8 suppresses invalid selectors before the application queue.
            store(midiCcSuppressed, 1, 1);
            advance(cycle + 1596 + 7 * load(presetEdited, 1));
            return;
        }
        const auto slot = load(0x400000d7 + value, 1);
        nativeSelectEffect(slot, advanceApplicationQueue(), SelectionSource::Midi);
        return;
    }
    if (control == 28 || control == 32 || control == 34) {
        nativeDelayControl(control, value * 2);
        return;
    }
    if (control == 30 || control == 62) {
        nativeDelayTime(control, value);
        return;
    }
    if (control == 42 || control == 48 || control == 49) {
        nativeDynamicsControl(control, value);
        return;
    }
    if (control >= 22 && control <= 24) {
        nativeGateControl(control, value);
        return;
    }
    if (control == 4 || control == 7 || (control >= 43 && control <= 47)) {
        nativePedalControl(control, value);
        return;
    }
    if (control == 1) {
        nativeRotarySpread(2 * value);
        return;
    }
    if (control == 72) {
        nativeAirRoom(2 * value);
        return;
    }
    if (control >= 50 && control <= 59) {
        nativeModulationControl(control, value);
        return;
    }
    if (control == 64) {
        nativeTap(value);
        return;
    }
    if (control == 18 || (control >= 36 && control <= 41)) {
        nativeReverbControl(control, value * 2);
        return;
    }

    const auto amp = std::ranges::find(liveAmplifierControls, control, &LiveAmplifierControl::cc);
    if (amp == liveAmplifierControls.end())
        fail("Unsupported native MIDI Control Change", control);
    const bool boost = amp->control >= AmplifierControl::DriveBoost;
    nativeAmplifierControl(control, boost ? value >= 64 : value * 2, 0, false);
}

void HeadlessArm::nativeAmplifierControl(unsigned control, unsigned position, int adjustment, bool panel) {
    const auto amp = std::ranges::find(liveAmplifierControls, control, &LiveAmplifierControl::cc);
    if (amp == liveAmplifierControls.end())
        fail("Unsupported native MIDI Control Change", control);

    const bool boost = amp->control >= AmplifierControl::DriveBoost;
    if (amp->clearsOverlay && (load(0x40000a54) & (boost ? 0xc0 : 0x30)))
        fail("Unsupported amplifier control overlay", control);
    const auto queueTicks = advanceApplicationQueue();
    const bool manual = load(manualMode, 1);
    const bool manualMidi = manual && !panel;
    if (control == 20 && load(livePreset + 8, 1) != 4) {
        // 0x80016bb0 consumes Drive 2 but calls its setter only for model 4.
        advance(cycle + (manualMidi ? 1217 : 1299 + 7 * load(presetEdited, 1)) + queueTicks);
        return;
    }
    // 0x8000fb28 tests Manual when the Edited byte is clear. That branch
    // skips the dirty-state setter after six extra instructions.
    const bool uneditedManual = manual && !load(presetEdited, 1);
    const bool firstEdit = !manual && markPresetEdited();
    const auto eventTicks = queueTicks + 28 * firstEdit + 6 * uneditedManual;
    const bool enabledBoost = boost && position;
    store(livePreset + amp->presetOffset, position, 1);
    const auto entry = manualMidi ? amp->manualMidiEntryTicks : amp->entryTicks;
    advance(cycle + entry + adjustment + eventTicks + enabledBoost);
    RecallAmplifierState state;
    readMemory(state.wordsAddress, state.words);
    readMemory(state.controlsAddress, state.controls);
    const auto tail = applyLiveAmplifierControl(romImage, state, amp->control, position,
        [this](auto gap, auto address, auto word) { clockedXWrite(gap, address, word); });
    writeMemory(state.wordsAddress, state.words);
    writeMemory(state.controlsAddress, state.controls);
    if (amp->clearsOverlay) {
        store(0x40002104, 0, 4);
        setPanelCharacter(0, ' ');
    }
    const bool report = panel && reportPanelCc(control, position);
    // The decoded MIDI path refreshes through 0x80017fd0 after consumption.
    // In Manual it skips the normal channel and Edited display checks.
    const auto returnAdjustment = manualMidi ? 80 : panel ? (boost ? 60 : 74) : 0;
    // At 0x8001289c a suppressed duplicate skips three instructions.
    const auto reportTicks = manual && panel ? (boost ? 1 + enabledBoost : 0) - 3 * !report : 0;
    advance(cycle + tail + amp->tailTicks + enabledBoost - returnAdjustment + reportTicks);
    if (firstEdit)
        advance(cycle + 7 + finishRecallPanel());
}

bool HeadlessArm::markPresetEdited() {
    if (load(presetEdited, 1))
        return false;
    store(presetEdited, 1, 1);
    store(0x40002320, 1, 1);
    return true;
}

unsigned HeadlessArm::readModelDefaults(bool effect, unsigned slot) {
    const auto& settings = effect ? effectDefaults : ampDefaults;
    const auto flashState = settings.state;
    // 0x8000a018 lazily constructs the descriptor on the first read of a region.
    const bool firstRead = !load(flashState);
    if (firstRead)
        initializeFlashRegion(flashState, settings.descriptor);
    const auto region = std::span<const std::uint8_t>{nativeModelFlash}.subspan(settings.offset, modelRegionSize);
    const auto [active, scanTicks] = scanFlashRegion(region, settings.stride);
    store(flashState + 8, modelFlashBase + settings.offset + active, 4);
    const auto payload = region.subspan(active + 8 + slot * modelRecordSize, modelRecordSize);
    unsigned leadingErased = 0;
    while (leadingErased < modelRecordSize / 4 && littleWord(payload, leadingErased * 4) == 0xffffffff)
        ++leadingErased;
    const bool populated = littleWord(region, active) != 0xffffffff;
    if (!populated || leadingErased == modelRecordSize / 4) {
        std::array<std::uint8_t, 24> work{};
        auto bytes = std::span{work}.first(settings.workSize);
        readMemory(settings.factory + slot * settings.workSize, bytes);
        writeMemory(settings.work, bytes);
        return 26 * firstRead + scanTicks + (populated ? 187 : 0);
    }

    writeMemory(0x40000bb4, payload);
    const auto work = decodeModelDefaults(effect, payload);
    writeMemory(settings.work, work);
    const unsigned flags = effect ? work[13] : work[1] + work[4] + work[6] + work[8];
    return 26 * firstRead + scanTicks + 10 * leadingErased + (effect ? 671 : 612) + flags;
}

void HeadlessArm::initializeFlashRegion(std::uint32_t state, std::uint32_t descriptor) {
    store(state, load(descriptor + 8), 4);
    store(state + 4, flashBase + 0x1000 * load(descriptor + 4), 4);
    store(state + 0x10, load(descriptor + 1, 1), 1);
    store(state + 0x14, load(descriptor + 0x14), 4);
    store(state + 0x1c, load(descriptor + 0x0c), 4);
    store(state + 0x20, load(descriptor + 0x18), 4);
    store(state + 0x28, load(descriptor + 0x10), 4);
}

void HeadlessArm::saveModelDefaults(bool effect, unsigned queueTicks) {
    const auto& settings = effect ? effectDefaults : ampDefaults;
    const auto slot = load(livePreset + (effect ? 0x28 : 8), 1);
    if (effect && slot == 10) {
        advance(cycle + 239 + queueTicks);
        return;
    }

    std::array<std::uint8_t, 24> work{};
    const auto bytes = std::span{work}.first(settings.workSize);
    if (!effect) {
        for (unsigned i = 0; i < ampFields.size(); ++i)
            work[i] = load(livePreset - 0x18 + ampFields[i], 1);
    } else {
        readMemory(settings.work, bytes);
        const auto copy = [&](unsigned dest, unsigned source, unsigned size) {
            readMemory(livePreset + source - 0x18, bytes.subspan(dest, size));
        };
        const auto family = presetEffectRoutes[slot].family;
        if (family == PresetEffectFamily::Chorus) {
            copy(0, 0x42, 2);
            copy(2, 0x46, 4);
            copy(6, 0x44, 1);
        }
        if ((slot >= 4 && slot <= 7) || slot >= 12) {
            copy(7, 0x31, 1);
            copy(8, 0x34, 4);
            copy(12, 0x32, 1);
        }
        switch (family) {
        case PresetEffectFamily::Rotary:
            copy(13, 0x50, 1);
            copy(14, 0x4c, 4);
            copy(21, 0x41, 1);
            break;
        case PresetEffectFamily::Tremolo:
            copy(18, 0x56, 2);
            copy(20, 0x54, 1);
            break;
        case PresetEffectFamily::Compressor:
            copy(21, 0x4a, 1);
            break;
        case PresetEffectFamily::Swell:
            copy(21, 0x51, 1);
            break;
        default:
            break;
        }
    }
    writeMemory(settings.work, bytes);
    const auto payload = encodeModelDefaults(effect, bytes);
    writeMemory(0x40000bb4, payload);
    const auto region = std::span{nativeModelFlash}.subspan(settings.offset, modelRegionSize);
    const auto ticks = commitFlashSlot(region, settings.stride, settings.kind, slot, settings.slots, payload);
    // The indexed save dispatch copies the active group and encodes its
    // 60-byte payload before entering the common writer at 0x8000a500.
    constexpr std::array effectDispatch{
        2780u, 2780u, 2782u, 2784u, 2804u, 2794u, 2782u, 2792u,
        2794u, 2784u, 0u, 2782u, 2821u, 2821u, 2786u, 2825u,
    };
    advance(cycle + ticks + queueTicks + (effect ? effectDispatch[slot] + !!payload[12] : 2773));
}

unsigned HeadlessArm::nativeSelectAmplifier(unsigned model, int eventTicks, SelectionSource source) {
    if (load(0x40000a54) & 1)
        fail("Unsupported amp name overlay", model);
    const auto readTicks = readModelDefaults(false, model);

    // 0x80011138 selects normal-mode defaults through 0x8001020c and 0x80010504.
    const bool manual = load(manualMode, 1);
    const bool apply = source != SelectionSource::ManualSetup;
    const bool manualMidi = manual && source == SelectionSource::Midi;
    const bool uneditedManual = manual && apply && !load(presetEdited, 1);
    const bool firstEdit = !(manual && apply) && markPresetEdited();
    RecallPreset preset;
    readMemory(livePreset, preset);
    std::array<std::uint8_t, ampFields.size()> defaults;
    readMemory(ampDefaults.work, defaults);
    if (manual) {
        for (const auto offset : {0x20, 0x21, 0x22, 0x24})
            preset[offset] = 0x80;
        preset[0x0e] = preset[0x16] = 0;
        preset[0x13] = 0x42;
        preset[0x14] = 0xf2;
    } else {
        for (unsigned i = 0; i < defaults.size(); ++i)
            preset[ampFields[i] - 0x18] = defaults[i];
    }
    preset[8] = model;
    preset[0x26] = model ? 128 : 0;
    const auto modelDefaults = 0x8001bbc8 + 8 * model;
    if (apply) {
        preset[7] = 1;
        preset[0x10] = load(modelDefaults + 4, 1);
        if (manual) {
            for (const auto [offset, field] : {std::pair{0x27u, 0u}, {0x25u, 1u}, {0x17u, 2u}, {0x11u, 3u}})
                preset[offset] = load(modelDefaults + field, 1);
        }
    }
    writeMemory(livePreset, preset);
    if (!apply)
        return readTicks;
    const auto defaultTicks = model ? 1765 + 2 * model : 1828;
    // The decoded ingress and Manual setup avoid the ordinary channel-model path.
    const auto entryTicks = int(defaultTicks) + eventTicks + 28 * firstEdit + 6 * uneditedManual
                            - (manualMidi ? 255 : manual ? 84 : 0);
    applyPresetAmplifier(preset, entryTicks + readTicks);
    store(0x40002323, 1, 1);
    store(0x40002104, 0, 4);
    const auto displayTicks = setPanelCharacter(0, ' ') + finishRecallPanel();
    advance(cycle + 334 + displayTicks + 7 * firstEdit - 80 * manualMidi);
    return readTicks;
}
void HeadlessArm::nativeSelectCabinet(unsigned cabinet, int eventTicks, bool fromMidi) {
    if (load(0x40000a54) & 2)
        fail("Unsupported cabinet name overlay", cabinet);
    // 0x8001115c applies the cabinet before setting the edited flag.
    const bool manual = load(manualMode, 1);
    const bool manualMidi = fromMidi && manual;
    clockedCabinet(cabinet, 1554 + eventTicks - 180 * manualMidi, false);
    store(livePreset + 0x27, cabinet, 1);
    const bool uneditedManual = manual && !load(presetEdited, 1);
    const bool firstEdit = !manual && markPresetEdited();
    store(0x40002104, 0, 4);
    const auto displayTicks = setPanelCharacter(0, ' ');
    const bool report = !fromMidi && reportPanelCc(71, cabinet);
    const auto returnAdjustment = manualMidi ? 80 : manual ? 85 + 3 * !report : 0;
    advance(cycle + 458 + displayTicks + 35 * firstEdit + 6 * uneditedManual
            - returnAdjustment + finishRecallPanel());
}

unsigned HeadlessArm::nativeSelectEffect(unsigned slot, int eventTicks, SelectionSource source) {
    if (slot >= presetEffectRoutes.size() || (load(0x40000a54) & 0xc))
        fail("Unsupported live effect selector or name overlay", slot);
    const auto readTicks = readModelDefaults(true, slot);
    const bool manual = source == SelectionSource::Panel && load(manualMode, 1);
    const bool uneditedManual = manual && !load(presetEdited, 1);
    const bool firstEdit = !manual && markPresetEdited();

    // 0x800100cc initializes the live preset from the indexed work record.
    std::array<std::uint8_t, 24> defaults;
    readMemory(effectDefaults.work, defaults);
    RecallPreset preset;
    readMemory(livePreset, preset);
    const auto family = presetEffectRoutes[slot].family;
    const bool delay = (slot >= 4 && slot <= 7) || slot >= 12;
    const bool modulation = family == PresetEffectFamily::Chorus || family == PresetEffectFamily::Rotary ||
                            family == PresetEffectFamily::Tremolo;
    preset[0x28] = slot;
    preset[3] = delay;
    preset[4] = modulation;

    constexpr std::uint32_t commonDelay = 0x8001bb68;
    const auto feedback = delay ? defaults[7] : load(commonDelay, 1);
    const auto samples = delay ? littleWord(defaults, 8) : load(commonDelay + 4);
    preset[0x18] = preset[0x19] = feedback;
    preset[0x1a] = delay ? defaults[12] : load(commonDelay + 1, 1);
    for (unsigned i = 0; i < 4; ++i)
        preset[0x1c + i] = samples >> (8 * i);

    if (load(manualMode, 1)) {
        constexpr std::array manualChorus{
            0x8001bb90u, 0x8001bba8u, 0u, 0x8001bbb0u, 0x8001bb88u, 0u, 0u, 0u,
            0x8001bb98u, 0u, 0u, 0u, 0x8001bba0u, 0x8001bbb8u, 0u, 0x8001bbc0u,
        };
        if (family == PresetEffectFamily::Chorus) {
            const auto table = manualChorus[slot];
            readMemory(table, std::span{preset}.subspan(0x2a, 3));
            readMemory(table + 4, std::span{preset}.subspan(0x2e, 4));
            applyManualTweak(preset, slot);
        } else if (family == PresetEffectFamily::Rotary) {
            std::copy_n(defaults.begin() + 14, 4, preset.begin() + 0x34);
            preset[0x38] = defaults[13];
        } else if (slot == 5) {
            preset[0x3c] = load(0x8001bb80, 1);
            preset[0x3e] = load(0x8001bb82, 1);
            preset[0x3f] = load(0x8001bb83, 1);
        } else if (slot != 6) {
            if (slot == 14)
                preset[0x3b] = 1;
            applyManualTweak(preset, slot);
        }
    } else switch (family) {
    case PresetEffectFamily::Chorus:
        std::copy_n(defaults.begin(), 2, preset.begin() + 0x2a);
        preset[0x2c] = defaults[6];
        std::copy_n(defaults.begin() + 2, 4, preset.begin() + 0x2e);
        break;
    case PresetEffectFamily::Rotary:
        preset[0x29] = defaults[21];
        std::copy_n(defaults.begin() + 14, 4, preset.begin() + 0x34);
        preset[0x38] = defaults[13];
        break;
    case PresetEffectFamily::Tremolo:
        preset[0x3c] = defaults[20];
        std::copy_n(defaults.begin() + 18, 2, preset.begin() + 0x3e);
        break;
    case PresetEffectFamily::Compressor:
        preset[0x29] = preset[0x32] = defaults[21];
        break;
    case PresetEffectFamily::Swell:
        preset[0x29] = preset[0x39] = defaults[21];
        preset[0x3b] = 1;
        break;
    case PresetEffectFamily::DelayOnly:
        break;
    }
    writeMemory(livePreset, preset);

    if (source == SelectionSource::ManualSetup)
        return readTicks;

    // Entry at 0x800108e4 after the default reader and all sixteen initialization paths.
    constexpr std::array entryTicks{2095u, 2097u, 2097u, 2101u, 2125u, 2115u, 2102u, 2150u,
                                    2111u, 2100u, 2082u, 2142u, 2141u, 2143u, 2182u, 2147u};
    constexpr std::array manualEntryTicks{2121u, 2122u, 2085u, 2130u, 2137u, 2106u, 2080u, 2122u,
                                          2153u, 2145u, 2082u, 2136u, 2167u, 2168u, 2170u, 2176u};
    const auto entry = manual ? manualEntryTicks[slot] : entryTicks[slot];
    advance(cycle + entry + eventTicks + 28 * firstEdit + 6 * uneditedManual + readTicks);
    clockedEffectControls(preset);
    store(0x40002323, 1, 1);
    store(0x40002104, 0, 4);
    // The Manual panel call returns to 0x80016700 for MIDI reporting.
    // The scheduled display refresh then updates the cached Tap period.
    const auto displayTicks = setPanelCharacter(0, ' ') + (manual ? 0 : finishRecallPanel());
    advance(cycle + (manual ? 189 : 310) + displayTicks + 7 * firstEdit);
    return readTicks;
}
void HeadlessArm::nativeReverbControl(std::uint8_t control, unsigned position, int adjustment, bool panel) {
    if (!load(reverbControls + 7, 1))
        fail("Native MIDI reverb controls require the open write gate", reverbControls);
    const auto overlayMask = control == 18 ? 0x30u : control == 38 ? 0xc0u : 0u;
    if (overlayMask && (load(0x40000a54) & overlayMask))
        fail("Unsupported reverb value overlay", control);
    const bool manual = panel && load(manualMode, 1);
    const auto manualEditTicks = 6 * (manual && !load(presetEdited, 1));
    const bool firstEdit = !manual && markPresetEdited();
    const auto eventTicks = int(advanceApplicationQueue()) + 28 * firstEdit + manualEditTicks + adjustment;
    const bool spring = load(reverbControls + 6, 1) != 0;
    const bool enabled = load(reverbControls, 1) != 0;
    if (control == 18) {
        // 0x80016ebc calls the enable setter before forwarding the new level.
        auto writeGap = 1897 + eventTicks;
        if (!load(livePreset + 5, 1)) {
            store(livePreset + 5, 1, 1);
            if (panel)
                reportPanelCc(36, 1);
            store(reverbControls, 1, 1);
            if (!enabled) {
                clockedReverbParameter(ReverbParameter::Level, spring, 1910 + eventTicks - spring);
                writeGap = 390 + 64 * panel + manualEditTicks;
            } else {
                writeGap += 49 + manualEditTicks;
            }
        }
        store(livePreset + 0x23, position, 1);
        store(reverbControls + 4, position, 1);
        clockedReverbParameter(ReverbParameter::Level, spring, writeGap - spring);
        const bool report = panel && reportPanelCc(control, position);
        advance(cycle + 486 - 77 * panel - 3 * (manual && !report));
        store(0x40002104, 0, 4);
        setPanelCharacter(0, ' ');
    } else if (control == 36) {
        const bool requested = position >= 128;
        store(livePreset + 5, requested, 1);
        store(reverbControls, requested, 1);
        if (requested != enabled) {
            if (requested) {
                clockedReverbParameter(ReverbParameter::Level, spring, 1697 + eventTicks - spring);
                advance(cycle + 302);
            } else {
                clockedXWrite(1641 + eventTicks, 0x96, 0);
                advance(cycle + 294);
            }
        } else {
            advance(cycle + 1643 + 2 * requested + eventTicks);
        }
    } else if (control == 37) {
        const bool room = position >= 128;
        store(livePreset + 0x25, room, 1);
        clockedReverbMode(!room, 1521 + eventTicks);
        advance(cycle + 150 + room);
    } else {
        // CC 38–41 reach 0x80014684, 0x80014754, 0x80014704 and 0x800146cc.
        // These setters update the coefficients even while the wet send is muted.
        constexpr std::array setters{
            std::pair{ReverbParameter::Decay, 1626u}, std::pair{ReverbParameter::Tone, 1701u},
            std::pair{ReverbParameter::Diffusion, 1674u}, std::pair{ReverbParameter::Density, 1673u},
        };
        const auto [parameter, firstLaunch] = setters[control - 38];
        const auto offset = static_cast<unsigned>(parameter);
        store(livePreset + 0x20 + offset, position, 1);
        store(reverbControls + 1 + offset, position, 1);
        clockedReverbParameter(parameter, spring, firstLaunch + eventTicks);
        const bool decay = parameter == ReverbParameter::Decay;
        if (decay) {
            store(0x40002104, 0, 4);
            setPanelCharacter(0, ' ');
        }
        const bool report = panel && reportPanelCc(control, position);
        advance(cycle + (decay ? 475 : 290) - spring - 74 * panel - 3 * (manual && !report));
    }
    if (firstEdit)
        advance(cycle + 7 + finishRecallPanel());
}

void HeadlessArm::clockedReverbParameter(ReverbParameter parameter, bool spring, unsigned gap) {
    const auto position = load(reverbControls + 1 + static_cast<unsigned>(parameter), 1);
    const auto [first, second] = reverbParameterWrites(romImage, parameter, position, spring);
    clockedXWrite(gap + first.interpolationTicks, first.address, first.value);
    if (second)
        clockedXWrite(298 + second->interpolationTicks, second->address, second->value);
}

void HeadlessArm::nativeDelayControl(std::uint8_t control, unsigned position, int adjustment, bool panel) {
    if (!load(effectWriteGate, 1))
        fail("Native MIDI delay controls require the open effect write gate", effectWriteGate);
    if (control != 28 && (load(0x40000a54) & 0xf0))
        fail("Unsupported delay value overlay", control);

    const auto queueTicks = advanceApplicationQueue();
    const bool enabled = load(livePreset + 3, 1) != 0;
    const bool requested = control == 28 ? position >= 128 : control == 32 || position != 0;
    if (control == 28 && requested == enabled) {
        advance(cycle + 1774 + requested + 7 * load(presetEdited, 1) + queueTicks);
        return;
    }

    const bool manual = panel && load(manualMode, 1);
    const auto manualEditTicks = 6 * (manual && !load(presetEdited, 1));
    const bool firstEdit = !manual && markPresetEdited();
    const auto eventTicks = int(queueTicks) + 28 * firstEdit + manualEditTicks + adjustment;
    // 0x800169a4 applies the enable change before the feedback or level setter.
    if (requested != enabled) {
        store(livePreset + 3, requested, 1);
        store(delayEnabled, requested, 1);
        if (panel)
            reportPanelCc(28, requested);
        if (requested) {
            constexpr unsigned enableEntry = 1673, feedbackEnableEntry = 1731, levelEnableEntry = 1755;
            const auto entry = control == 28 ? enableEntry : control == 32 ? feedbackEnableEntry : levelEnableEntry;
            advance(cycle + entry + eventTicks);
            restoreDelay(load(load(activeEffectDescriptor) + 4), load(stereoEffects, 1) != 0);
        } else {
            advance(cycle + (control == 28 ? 1672 : 1754) + eventTicks);
            disableDelay();
        }
    }
    if (control == 28) {
        advance(cycle + 163 + requested);
    } else {
        if (control == 32) {
            store(livePreset + 0x19, position, 1);
            store(delayFeedbackControl, position, 1);
            advance(cycle + (enabled ? 1722 + eventTicks : 44 + 64 * panel + manualEditTicks));
            clockedDelayFeedback();
        } else {
            store(livePreset + 0x1a, position, 1);
            store(delayLevelControl, position, 1);
            advance(cycle + (requested == enabled ? 1737 + eventTicks : 43 + 64 * panel + manualEditTicks) + requested);
            clockedDelayLevel();
        }
        store(0x40002104, 0, 4);
        setPanelCharacter(0, ' ');
        const bool report = panel && reportPanelCc(control, position);
        advance(cycle + 344 - 77 * panel - 3 * (manual && !report));
    }
    if (firstEdit)
        advance(cycle + 7 + finishRecallPanel());
}

void HeadlessArm::nativeDelayTime(std::uint8_t control, std::uint8_t value) {
    if (!load(effectWriteGate, 1))
        fail("Native MIDI delay time requires the open effect write gate", effectWriteGate);
    // The converter at 0x80012794 or 0x800127bc reads the count latched on MIDI ingress.
    const auto previous = load(0x40000e90);
    const auto units = previous / 6;
    const bool high = control == 30;
    const auto combined = high ? (unsigned(value) << 7) | (units & 0x7f) : (units & 0x3f80) | value;
    const auto samples = 6 * combined;
    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = markPresetEdited();
    store(livePreset + 0x1c, samples, 4);
    const auto displayMode = load(load(activeEffectDescriptor) + 24, 1);
    const auto offsetTicks = cacheDelayOffset(samples, displayMode);
    // Event 0x4a writes the offset with the effect gate open, even while the wet send is off.
    advance(cycle + (high ? 1685 : 1716) + divisionTicks(previous, 6) + queueTicks + 28 * firstEdit + offsetTicks);
    clockedDelayOffset();
    advance(cycle + 154);
    if (firstEdit)
        advance(cycle + 7 + finishRecallPanel());
}

void HeadlessArm::nativeDynamicsControl(std::uint8_t control, std::uint8_t value) {
    if (!load(effectWriteGate, 1))
        fail("Native MIDI dynamics controls require the open effect write gate", effectWriteGate);
    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = markPresetEdited();
    const auto eventTicks = queueTicks + 28 * firstEdit;
    unsigned tail = 152;
    switch (control) {
    case 42: {
        // The ratio setter uploads a coefficient stream without altering the feature flags.
        const auto position = unsigned(value) * 2;
        store(livePreset + 0x32, position, 1);
        store(compressorRatio, position / 43, 1);
        advance(cycle + 1457 + eventTicks + divisionTicks(position, 43, true));
        clockedCompressorRatio();
        break;
    }
    case 48: {
        const bool enabled = value >= 64;
        store(livePreset + 0x3b, enabled, 1);
        store(swellEnabled, enabled, 1);
        advance(cycle + 1991 + eventTicks + enabled);
        clockedSwellEnable(enabled);
        tail += enabled;
        break;
    }
    case 49: {
        const auto position = unsigned(value) * 2;
        store(livePreset + 0x39, position, 1);
        store(swellRampControl, position, 1);
        advance(cycle + 1978 + eventTicks);
        clockedSwellRamp();
        break;
    }
    default:
        fail("Unsupported native dynamics control", control);
    }
    advance(cycle + tail + 7 * firstEdit + finishRecallPanel());
}

void HeadlessArm::nativeGateControl(std::uint8_t control, std::uint8_t value, bool fromPanel) {
    if (!load(0x4000231f, 1))
        fail("Native MIDI gate controls require the open write gate", 0x4000231f);
    const auto queueTicks = fromPanel ? 0 : advanceApplicationQueue();
    const bool manual = fromPanel && load(manualMode, 1);
    const auto manualEditTicks = 6 * (manual && !load(presetEdited, 1));
    const bool firstEdit = !manual && markPresetEdited();
    const auto entry = queueTicks + 28 * firstEdit + manualEditTicks;
    unsigned tail = 285;
    if (control == 22) {
        const bool enabled = value >= 64;
        store(livePreset + 6, enabled, 1);
        store(0x4000231d, enabled, 1);
        clockedFeatureWrite(entry + (fromPanel ? 215 : 1755) + enabled, enabled ? 2 : 0, enabled ? 0 : 2);
        if (fromPanel) {
            reportPanelCc(22, enabled);
            advance(cycle + 214 + 5 * enabled + 12 * manual);
            return;
        }
        tail += 6 + enabled;
    } else {
        const bool isThreshold = control == 23;
        const auto position = 2 * value;
        store(livePreset + (isThreshold ? 0x10 : 0x11), position, 1);
        store(isThreshold ? 0x4000231e : 0x4000231c, position, 1);
        const auto write = isThreshold ? gateThreshold(romImage, position) : gateDecay(romImage, position);
        clockedXWrite(entry + (isThreshold ? 1485 : 1456) + write.interpolationTicks, write.address, write.value);
    }
    advance(cycle + tail + 7 * firstEdit + finishRecallPanel());
}

void HeadlessArm::nativePedalControl(std::uint8_t control, std::uint8_t value) {
    if (!load(0x400023ce, 1))
        fail("Native MIDI pedal controls require the open write gate", 0x400023ce);
    if (control == 43) {
        nativeWahEnable(value >= 64);
        return;
    }
    const bool edit = control != 4 && control != 7;
    const bool firstEdit = edit && markPresetEdited();
    const auto entry = advanceApplicationQueue() + 28 * firstEdit;
    const auto position = 2 * value;
    unsigned gap = 0;
    unsigned tail = edit ? 289 : 281 + 7 * load(presetEdited, 1);
    switch (control) {
    case 4:
        store(livePreset + 0x12, position, 1);
        store(0x40002329, position, 1);
        store(0x400023d4, position, 1);
        gap = 2061;
        break;
    case 44:
        store(livePreset + 0x13, position, 1);
        store(0x400023d3, position, 1);
        gap = 2021;
        break;
    case 45:
        store(livePreset + 0x14, position, 1);
        store(0x400023d6, position, 1);
        gap = 2046;
        break;
    case 7:
        store(0x400000d6, position, 1);
        store(0x400023cf, position, 1);
        gap = 1924;
        break;
    case 46:
        store(livePreset + 0x16, position, 1);
        store(0x400023d0, position, 1);
        gap = 1969;
        break;
    case 47:
        store(livePreset + 0x17, value >= 64, 1);
        store(0x400023d1, value >= 64, 1);
        break;
    default:
        fail("Unsupported native MIDI pedal control", control);
    }
    if (control == 4 || control == 44 || control == 45) {
        const auto wah = recallWah(romImage, load(0x400023d3, 1), load(0x400023d6, 1), load(0x400023d4, 1));
        clockedXWrite(entry + gap + wah.interpolationTicks, wah.address, wah.value);
    } else {
        const bool post = load(0x400023d1, 1) != 0;
        const auto volume = recallVolume(romImage, load(0x400023d0, 1), load(0x400023cf, 1), post);
        if (control == 47) {
            // 0x800143d8 and 0x8001440c clear one location before setting the other.
            clockedFeatureWrite(entry + 1963, 0, post ? 0x1000 : 0x2000);
            clockedFeatureWrite(301, post ? 0x2000 : 0x1000);
            clockedXWrite((post ? 318 : 319) + volume.interpolationTicks, volume.address, volume.value);
            tail += post;
        } else {
            clockedXWrite(entry + gap + !post + volume.interpolationTicks, volume.address, volume.value);
        }
    }
    advance(cycle + tail + 7 * firstEdit + finishRecallPanel());
}

void HeadlessArm::nativeWahEnable(bool enabled) {
    const auto queueTicks = advanceApplicationQueue();
    const auto edited = load(presetEdited, 1);
    if (static_cast<std::uint32_t>(enabled) == load(0x40002328, 1)) {
        advance(cycle + 1998 + queueTicks + enabled + 7 * edited);
        return;
    }
    if (load(0x400022fd, 1) || load(0x400022fe, 1))
        fail("Native MIDI wah requires the disconnected FBV state", 0x400022fd);
    // 0x80011ac0 reapplies the Drive curve before changing the wah feature bit.
    store(0x40002328, enabled, 1);
    RecallAmplifierState state;
    readMemory(state.wordsAddress, state.words);
    readMemory(state.controlsAddress, state.controls);
    advance(cycle + 1876 + queueTicks + 2 * enabled);
    const auto driveTail = applyLiveAmplifierWah(romImage, state, enabled,
        [this](auto gap, auto address, auto word) { clockedXWrite(gap, address, word); });
    writeMemory(state.wordsAddress, state.words);
    writeMemory(state.controlsAddress, state.controls);
    store(0x400023d5, enabled, 1);
    clockedFeatureWrite(driveTail + 175, enabled ? 4 : 0, enabled ? 0 : 4);
    // With FBV disconnected, 0x8000dbd8 only runs its notification path on enable.
    const bool notify = static_cast<std::uint32_t>(enabled) != load(0x40002308, 1);
    unsigned mirrorTicks = 0;
    if (notify) {
        // 0x8000d5c8 mirrors the disconnected expression-position byte.
        const auto fbvPosition = load(0x400000d5, 1);
        if (fbvPosition != load(0x400022ff, 1)) {
            mirrorTicks = 7; // 0x8000d608 skips seven instructions when the mirror already matches.
            store(0x400022ff, fbvPosition, 1);
            store(0x400022f7, 1, 1);
        }
    }
    // The panel check at 0x80010c44 costs seven extra ticks on an edited
    // preset, independently of the expression mirror branch at 0x8000d608.
    const auto tail = notify ? 1254 + mirrorTicks : 307;
    advance(cycle + tail + 7 * edited + finishRecallPanel());
}

void HeadlessArm::nativeRotarySpread(unsigned position) {
    if (!load(effectWriteGate, 1))
        fail("Native MIDI Rotary spread requires the open effect write gate", effectWriteGate);
    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = markPresetEdited();
    // The first CC 1 descriptor calls 0x8000e918 without consulting the active effect.
    store(livePreset + 0x29, position, 1);
    store(0x40002315, position, 1);
    const auto depth = rotaryDepth(romImage, load(0x4000229e, 2), position);
    clockedXWrite(2386 + queueTicks + 28 * firstEdit + depth.interpolationTicks, depth.address, depth.value);
    advance(cycle + 289 + 7 * firstEdit + finishRecallPanel());
}

void HeadlessArm::nativeAirRoom(unsigned position) {
    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = markPresetEdited();
    const bool direct = load(0x4000050c) == 0x8001b360;
    store(livePreset + 0x26, position, 1);
    store(0x400022ca, position, 1);
    const auto write = direct ? recallAirGain(romImage, position) : RecallEffectWrite{0xd9, 0, 0};
    clockedXWrite(1429 + queueTicks + 28 * firstEdit + 181 * direct + write.interpolationTicks,
                  write.address, write.value);
    advance(cycle + 285 + direct + 7 * firstEdit + finishRecallPanel());
}

void HeadlessArm::nativeModulationControl(std::uint8_t control, std::uint8_t value) {
    if (!load(effectWriteGate, 1))
        fail("Native MIDI modulation controls require the open effect write gate", effectWriteGate);
    const auto queueTicks = advanceApplicationQueue();
    const bool firstEdit = markPresetEdited();
    const auto eventTicks = queueTicks + 28 * firstEdit;
    unsigned tail;
    switch (control) {
    case 50: {
        // 0x800119f0 applies the enable callback even if the previous value was the same.
        const bool enabled = value >= 64;
        store(livePreset + 4, enabled, 1);
        store(modulationEnabled, enabled, 1);
        advance(cycle + 1448 + eventTicks + enabled);
        if (enabled)
            restoreModulation(load(load(activeEffectDescriptor) + 4), load(stereoEffects, 1) != 0);
        else
            disableModulation();
        tail = 152 + enabled;
        break;
    }
    case 51: {
        const auto period = 50 * std::max(1u, unsigned(value));
        store(livePreset + 0x30, period, 2);
        const auto displayMode = load(load(activeEffectDescriptor) + 24, 1);
        const auto cacheTicks = cacheModulationPeriod(0x4000229c, period, 50, displayMode);
        const auto rate = oscillatorRate(period);
        clockedXWrite(1622 + eventTicks + (value == 0) + cacheTicks + rate.interpolationTicks,
                      rate.address, rate.value);
        tail = 302;
        const auto slot = load(livePreset + 0x28, 1);
        if (usesChorusTempo(slot)) {
            store(delayMilliseconds, load(0x400022a6, 2), 4);
            tail += slot == 8 ? 8 : slot == 3 ? 6 : 4;
        }
        break;
    }
    case 52: {
        // The MIDI converter returns a halfword, but event 0x3a takes its low byte.
        const auto numerator = unsigned(value) << 8;
        const auto depth = static_cast<std::uint8_t>(numerator / 104);
        store(livePreset + 0x2a, depth, 2);
        const auto target = chorusFlangerDepth(romImage, load(pendingEffectSlot, 1), depth, load(0x4000229c, 2));
        store(target.address, target.value, 2);
        clockedXWrite(1604 + eventTicks + divisionTicks(numerator, 104, true) + target.interpolationTicks,
                      0x101, target.value << 14);
        tail = 289;
        break;
    }
    case 53: {
        const auto position = unsigned(value) * 2;
        store(livePreset + 0x2c, position, 1);
        store(0x4000230d, position, 1);
        const auto feedback = modulationFeedback(position);
        clockedXWrite(1639 + eventTicks + feedback.interpolationTicks, feedback.address, feedback.value);
        tail = 288;
        break;
    }
    case 54: {
        const auto numerator = unsigned(value) << 8;
        const auto offset = numerator / 42;
        store(livePreset + 0x2e, offset, 2);
        store(0x4000229a, offset, 2);
        clockedXWrite(1662 + eventTicks + divisionTicks(numerator, 42, true), 0xde, offset);
        tail = 287;
        break;
    }
    case 55:
    case 56:
    case 57:
        tail = clockedLiveRotary(control, value, eventTicks);
        break;
    case 58: {
        const auto period = 25 * std::max(1u, unsigned(value));
        store(livePreset + 0x3e, period, 2);
        const auto displayMode = load(load(activeEffectDescriptor) + 24, 1);
        const auto cacheTicks = cacheModulationPeriod(tremoloPeriod, period, 25, displayMode);
        const auto rate = oscillatorRate(period);
        clockedXWrite(2050 + eventTicks + (value == 0) + cacheTicks + rate.interpolationTicks,
                      rate.address, rate.value);
        // 0x80011a14 sets the panel tempo to the raw period in every slot.
        store(delayMilliseconds, period, 4);
        tail = 292;
        break;
    }
    case 59:
        store(livePreset + 0x3c, value * 2, 1);
        store(tremoloMix, value * 2, 1);
        advance(cycle + 1897 + eventTicks);
        clockedTremoloMix();
        tail = 152;
        break;
    default:
        fail("Unsupported native modulation control", control);
    }
    advance(cycle + tail + 7 * firstEdit + finishRecallPanel());
}

unsigned HeadlessArm::clockedLiveRotary(std::uint8_t control, std::uint8_t value, unsigned eventTicks) {
    const bool rotarySelected = load(livePreset + 0x28, 1) == 2;
    if (control == 55) {
        const bool fast = value >= 64;
        store(livePreset + 0x38, fast, 1);
        store(rotaryFastSelected, fast, 1);
        cacheRotaryTarget();
        clockedRotaryRate(1888 + eventTicks);
        if (rotarySelected)
            store(delayMilliseconds, load(livePreset + (fast ? 0x34 : 0x36), 2), 4);
        return 293 + (rotarySelected ? 11 + fast : 0);
    }

    const auto period = 100u + 22u * value;
    const bool settingFast = control == 56;
    const bool fastSelected = load(rotaryFastSelected, 1) != 0;
    const auto opposite = load(livePreset + (settingFast ? 0x36 : 0x34), 2);
    const auto setEndpoint = [&](bool fast, unsigned ticks) {
        store(livePreset + (fast ? 0x34 : 0x36), period, 2);
        store(fast ? rotaryFastPeriod : rotarySlowPeriod, period, 2);
        cacheRotaryTarget();
        clockedRotaryRate(ticks);
        const bool updatesTempo = rotarySelected && fast == (load(livePreset + 0x38, 1) != 0);
        if (updatesTempo)
            store(delayMilliseconds, period, 4);
        return 5 * rotarySelected + 4 * updatesTempo;
    };
    const auto firstTail = setEndpoint(settingFast, (settingFast ? 1884 : 1909) + eventTicks + !fastSelected);
    // The MIDI callback applies the requested endpoint before correcting the paired value.
    if (settingFast ? opposite < period : opposite > period)
        return 303 + setEndpoint(!settingFast, 214 + !fastSelected + firstTail);
    return 312 + firstTail;
}

void HeadlessArm::cacheRotaryTarget() {
    const bool fast = load(rotaryFastSelected, 1) != 0;
    const auto target = load(fast ? rotaryFastPeriod : rotarySlowPeriod, 2);
    store(rotaryTargetPeriod, target, 2);
    store(0x400022a6, target, 2);
}

void HeadlessArm::nativeTap(std::uint8_t value) {
    // 0x80019930 reads Timer 1 after MIDI dispatch. The zero converter path adds three ticks.
    const auto readTick = cycle + 1669 + 3 * (value == 0);
    const auto timerCount = timer1 + static_cast<std::uint32_t>((readTick - clockOrigin) / 12'000);
    const auto timerTicks = divisionTicks(timerCount, 4);
    if (!value) {
        store(midiCcSuppressed, 1, 1);
        advance(cycle + 1877 + timerTicks + 7 * load(presetEdited, 1) + finishRecallPanel());
        return;
    }
    const auto timestamp = (timerCount / 4) & 0xffff;
    const auto elapsed = timestamp - load(lastTapTimestamp);
    const auto queueTicks = advanceApplicationQueue();
    store(lastTapTimestamp, timestamp, 4);
    if (elapsed >= 3500) {
        advance(cycle + 2257 + timerTicks + queueTicks + 7 * load(presetEdited, 1) + finishRecallPanel());
        return;
    }

    const auto milliseconds = std::clamp(elapsed, 50u, 3150u);
    const bool firstEdit = markPresetEdited();
    const auto entry = 2119 + timerTicks + queueTicks + (elapsed < 50) + 28 * firstEdit;
    const auto tail = clockedTapInterval(milliseconds, entry);
    advance(cycle + tail + 7 * firstEdit + finishRecallPanel());
}

unsigned HeadlessArm::clockedTapInterval(unsigned milliseconds, unsigned entry) {
    const auto slot = load(livePreset + 0x28, 1);
    if (!load(effectWriteGate, 1) || slot >= 16)
        fail("Native Tap requires an active effect descriptor and open gate", slot);
    const auto displayMode = load(load(activeEffectDescriptor) + 24, 1);
    store(delayMilliseconds, milliseconds, 4);
    unsigned tail = 295;

    if (usesChorusTempo(slot)) {
        // 0x80011974 applies the rate before recomputing depth from the stored knob value.
        const auto period = 2 * milliseconds;
        store(livePreset + 0x30, period, 2);
        const auto cacheTicks = cacheModulationPeriod(0x4000229c, period, 50, displayMode);
        const auto rate = oscillatorRate(period);
        const auto rateBase = slot == 8 ? 225 : slot == 3 ? 220 : 216;
        clockedXWrite(entry + rateBase + cacheTicks + rate.interpolationTicks, rate.address, rate.value);
        const auto depth = chorusFlangerDepth(romImage, slot, load(livePreset + 0x2a, 2), period);
        store(depth.address, depth.value, 2);
        clockedXWrite(302 + depth.interpolationTicks, 0x101, depth.value << 14);
    } else if (slot == 2) {
        // 0x8000ec5c compares the tap interval with the midpoint of the cached endpoints.
        const auto fastPeriod = load(rotaryFastPeriod, 2), slowPeriod = load(rotarySlowPeriod, 2);
        const auto difference = static_cast<int>(slowPeriod) - static_cast<int>(fastPeriod);
        const bool fast = static_cast<int>(milliseconds) < static_cast<int>(fastPeriod) + difference / 2;
        store(livePreset + 0x38, fast, 1);
        store(rotaryFastSelected, fast, 1);
        cacheRotaryTarget();
        store(delayMilliseconds, load(livePreset + (fast ? 0x34 : 0x36), 2), 4);
        store(0x40002315, load(livePreset + 0x29, 1), 1);
        advance(cycle + entry + 109 - fast + divisionTicks(std::abs(difference), 2, true));
        clockedRotary(574 + fast);
        tail -= 139;
    } else if (slot == 9) {
        store(livePreset + 0x3e, milliseconds, 2);
        const auto cacheTicks = cacheModulationPeriod(tremoloPeriod, milliseconds, 25, displayMode);
        const auto rate = oscillatorRate(milliseconds);
        clockedXWrite(entry + 201 + cacheTicks + rate.interpolationTicks, rate.address, rate.value);
        tail += 6;
    } else {
        const auto numerator = milliseconds * 31'250;
        const auto samples = numerator / 1000;
        store(livePreset + 0x1c, samples, 4);
        const auto cacheTicks = cacheDelayOffset(samples, displayMode);
        advance(cycle + entry + (slot < 8 ? 95 : 102) + divisionTicks(numerator, 1000, true) + cacheTicks);
        clockedDelayOffset();
        tail -= 135;
    }
    return tail;
}

void HeadlessArm::advance(std::uint64_t until) {
    if (!clock)
        fail("Board clock has not started", 0);
    if (until < cycle)
        fail("Board clock moved backwards", static_cast<std::uint32_t>(until));
    if (pendingSpi && pendingSpi->first <= until) {
        const auto [finish, byte] = *pendingSpi;
        clock->drainSlots(finish);
        spiResult = clock->finishByte(finish, byte);
        ++spiBytes;
        pendingSpi.reset();
    }
    clock->drainSlots(until);
    cycle = until;
}

void HeadlessArm::onClock(std::uint32_t address) {
    if (samplingPanel)
        return;
    if (profileLiveAmplifier)
        profileAmplifierInstruction(address);
    if (recallPresets && nativePresetStage(address))
        return;
    if (clockedPath == ClockedArmPath::NativeRecallEffects &&
        (address == reverbApply || address == reverbRefresh || address == effectApply) &&
        nativeRecallEffects(address))
        return;
    if (clockedPath >= ClockedArmPath::NativeRecallAmplifier &&
        (address == amplifierApply || address == amplifierRefresh) && nativeRecallAmplifier(address))
        return;
    if ((clockedPath == ClockedArmPath::NativeLiveAmplifier || clockedPath == ClockedArmPath::NativeLiveTransport) &&
        (address == amplifierApply || address == amplifierRefresh) && nativeLiveAmplifier(address))
        return;
    if (clockedPath >= ClockedArmPath::NativeLiveTransport) {
        if (address == gainFade && reg(ArmRegister::Lr) == gainFadeReturn && load(shiEnabled, 1)) {
            nativeGainFade();
            return;
        }
        if (address == packedStream) {
            const auto caller = reg(ArmRegister::Lr);
            const auto cursor = reg(ArmRegister::R0);
            if ((caller == cabinetReturns[0] || caller == cabinetReturns[1] || caller == cabinetReturns[2]) &&
                cursor >= armBase && cursor < armEnd && load(cursor, 1) && load(shiEnabled, 1)) {
                nativeCabinetStream(cursor);
                return;
            }
        }
        if (address == shiTransfer && load(shiEnabled, 1)) {
            nativeShiTransfer();
            return;
        }
    }
    auto until = cycle + 1;
    if (clockedPath != ClockedArmPath::Original) {
        // The status read follows this address by one instruction. Charge
        // every failed five-instruction poll and execute the successful one.
        if (address == spiPoll && pendingSpi && pendingSpi->first > until + 1) {
            const auto delta = pendingSpi->first - (until + 1);
            const auto skipped = 5 * ((delta + 4) / 5);
            until += skipped;
            waitTicks[0] += skipped;
        } else if (address == delaySubtract && reg(ArmRegister::R0) == 10) {
            // Leave the last SUBS/CMP/branch to preserve the return flags.
            // The failed HREQ sample and its next retry still run in Unicorn.
            constexpr unsigned skipped = 4 * (10 - 1);
            setReg(ArmRegister::R0, 1);
            until += skipped;
            waitTicks[1] += skipped;
        }
        if (until < clock->nextSlotTick() && (!pendingSpi || until < pendingSpi->first)) {
            cycle = until;
            return;
        }
    }
    advance(until);
}

void HeadlessArm::profileAmplifierInstruction(std::uint32_t address) {
    if (!activeAmplifierRoutines.empty() && activeAmplifierRoutines.back().returnAddress == address) {
        finishAmplifierRoutine(activeAmplifierRoutines.back());
        activeAmplifierRoutines.pop_back();
    }
    switch (address) {
    case 0x80016490: // Normal-state amplifier event.
    case 0x80011138: // Apply the amplifier selection.
    case liveAmplifierSetup:
    case amplifierApply:
    case liveAmplifierUpload:
    case amplifierRefresh:
    case gainFade:
    case 0x8000ade0: // cabinet transition
        activeAmplifierRoutines.push_back(startAmplifierRoutine(address, reg(ArmRegister::Lr) & ~1u));
        break;
    }
}

HeadlessArm::AmplifierRoutine HeadlessArm::startAmplifierRoutine(std::uint32_t entry,
                                                               std::uint32_t returnAddress) const {
    return {entry, returnAddress, cycle, clock->submittedEventNs(), std::chrono::steady_clock::now()};
}

void HeadlessArm::finishAmplifierRoutine(const AmplifierRoutine& routine) {
    const auto elapsed = std::chrono::steady_clock::now() - routine.start;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    amplifierProfile.push_back({routine.entry, routine.tick, cycle, static_cast<std::uint64_t>(ns),
                                clock->submittedEventNs() - routine.eventNs});
}

bool HeadlessArm::nativeLiveAmplifier(std::uint32_t address) {
    const bool apply = address == amplifierApply;
    const auto caller = reg(ArmRegister::Lr);
    if (caller != (apply ? amplifierApplyReturn : amplifierRefreshReturn) || pendingSpi ||
        selectStart || load(0x400022bc, 1))
        return false;

    const auto selected = load(livePreset + 8, 1);
    const auto model = apply ? reg(ArmRegister::R0) : load(RecallAmplifierState::controlsAddress, 1);
    if (model >= 32 || model != selected)
        return false;

    // The two continuation sites overwrite the call-clobbered argument registers.
    clockedAmplifier(apply);
    setReg(ArmRegister::R0, caller);
    setReg(ArmRegister::Lr, apply ? 0x80009905 : 0x8000956b);
    setReg(ArmRegister::Cpsr, (reg(ArmRegister::Cpsr) & 0x0fffffff) | 0x60000000);
    setReg(ArmRegister::Pc, caller);
    return true;
}

bool HeadlessArm::nativeRecallAmplifier(std::uint32_t address) {
    const auto caller = reg(ArmRegister::Lr);
    const bool apply = address == amplifierApply;
    if (caller != (apply ? amplifierApplyReturn : amplifierRefreshReturn))
        return false;
    // The clock model is verified for the warmed, unedited factory fixtures.
    const auto slot = load(0x40000a7b, 1);
    const auto wah = load(0x40002328, 1);
    if ((slot != 7 && slot != 14) || wah || load(0x400022bc, 1))
        return false;
    RecallAmplifierState state;
    RecallAmplifierState::PresetFields preset{};
    readMemory(state.presetFieldsAddress, preset);
    const auto factory = std::span{romImage}.subspan(factoryPresets - armBase + slot * 80, preset.size());
    if (!std::ranges::equal(factory, preset) || preset[8] != (slot == 7 ? 4 : 11))
        return false;
    readMemory(state.controlsAddress, state.controls);
    const auto current = apply ? reg(ArmRegister::R0) : state.controls.front();
    if (current != preset[8])
        return false;
    const auto previous = state.controls[0x400022b8 - state.controlsAddress];
    if (!(slot == 7 ? (previous == 13 || previous == 11) : previous == 4))
        return false;
    clockedAmplifier(apply);
    setReg(ArmRegister::R0, caller);
    setReg(ArmRegister::Cpsr, (reg(ArmRegister::Cpsr) & 0x0fffffff) | 0x60000000);
    setReg(ArmRegister::Pc, caller);
    return true;
}

void HeadlessArm::clockedAmplifier(bool apply) {
    RecallAmplifierState state;
    readMemory(state.wordsAddress, state.words);
    readMemory(state.controlsAddress, state.controls);
    unsigned ticks;
    if (apply) {
        RecallAmplifierState::PresetFields preset;
        readMemory(state.presetFieldsAddress, preset);
        ticks = applyRecallAmplifierPreset(romImage, state, preset, load(0x40002328, 1) != 0);
    } else {
        ticks = refreshRecallAmplifier(romImage, state);
    }
    writeMemory(state.wordsAddress, state.words);
    writeMemory(state.controlsAddress, state.controls);
    ++amplifierCounts[apply ? 0 : 1];
    // Charge the original instruction count and service intervening slots.
    advance(cycle + ticks);
}

bool HeadlessArm::nativeRecallEffects(std::uint32_t address) {
    const auto caller = reg(ArmRegister::Lr);
    const auto expectedCaller = address == reverbApply ? reverbApplyReturn
        : address == reverbRefresh ? reverbRefreshReturn : effectApplyReturn;
    if (caller != expectedCaller)
        return false;
    const auto slot = load(0x40000a7b, 1);
    if (slot != 7 && slot != 14)
        return false;
    RecallPreset preset;
    readMemory(livePreset, preset);
    const auto fields = std::span{preset}.first<0x40>();
    const auto factory = std::span{romImage}.subspan(factoryPresets - armBase + slot * preset.size(), fields.size());
    const bool layer = slot == 7;
    if (!std::ranges::equal(fields, factory) || preset[0x28] != (layer ? 12 : 13) ||
        preset[5] || !preset[0x25] || load(0x400022d6, 2) != 0x0601)
        return false;

    if (address != effectApply)
        return nativePresetReverb(address);

    const auto previous = load(0x40002313, 1);
    if (reg(ArmRegister::R0) != preset[0x28] || load(0x40002317, 1) ||
        (previous != 12 && previous != 13) || (previous == 13 && !layer) ||
        load(0x40000a6c) != 0x8002304c)
        return false;
    clockedEffectControls(preset);
    ++effectCounts[2];
    setReg(ArmRegister::R0, caller);
    setReg(ArmRegister::Cpsr, reg(ArmRegister::Cpsr) & 0x0fffffff);
    setReg(ArmRegister::Pc, caller);
    return true;
}

bool HeadlessArm::nativePresetReverb(std::uint32_t address) {
    const bool apply = address == reverbApply;
    const auto caller = reg(ArmRegister::Lr);
    if (caller != (apply ? reverbApplyReturn : reverbRefreshReturn) || load(reverbControls + 7, 1))
        return false;
    if (apply) {
        RecallPreset preset;
        readMemory(livePreset, preset);
        cacheRecallReverb(preset);
    } else {
        refreshRecallReverb();
        ++effectCounts[1];
    }
    setReg(ArmRegister::R0, caller);
    // NZCV on the successful return of the suppressed reverb control loads.
    setReg(ArmRegister::Cpsr, (reg(ArmRegister::Cpsr) & 0x0fffffff) | (apply ? 0x60000000 : 0));
    setReg(ArmRegister::Pc, caller);
    return true;
}

bool HeadlessArm::nativePresetStage(std::uint32_t address) {
    switch (address) {
    case presetRead:
        return nativePresetRead();
    case reverbApply:
    case reverbRefresh:
        return nativePresetReverb(address);
    case effectApply:
        return nativePresetEffectApply();
    case gateCache:
    case pedalCache: {
        const bool pedal = address == pedalCache;
        if (reg(ArmRegister::Lr) != (pedal ? pedalCacheReturn : gateCacheReturn) ||
            load(pedal ? 0x400023ce : 0x4000231f, 1))
            return false;
        RecallPreset preset;
        readMemory(livePreset, preset);
        if (pedal)
            cacheRecallPedal(preset);
        else
            cacheRecallGate(preset);
        break;
    }
    case gateApply:
        if (reg(ArmRegister::Lr) != gateApplyReturn || load(0x4000231f, 1) || !load(shiEnabled, 1))
            return false;
        applyRecallGate();
        break;
    case pedalApply:
        if (reg(ArmRegister::Lr) != pedalApplyReturn || load(0x400023ce, 1) ||
            !load(0x400023d2, 1) || !load(0x400023d7, 1) || !load(shiEnabled, 1))
            return false;
        applyRecallPedal();
        break;
    default:
        return false;
    }
    // These preset continuations reload the arguments before using the next routine.
    const auto caller = reg(ArmRegister::Lr);
    setReg(ArmRegister::R0, caller);
    setReg(ArmRegister::Pc, caller);
    return true;
}

void HeadlessArm::cacheRecallGate(const RecallPreset& preset) {
    const bool enabled = preset[6] != 0;
    store(0x4000231c, preset[0x11], 1);
    store(0x4000231d, enabled, 1);
    store(0x4000231e, preset[0x10], 1);
    advance(cycle + 48 + enabled);
    ++presetStageCounts[0];
}

void HeadlessArm::applyRecallGate() {
    const bool enabled = load(0x4000231d, 1) != 0;
    const auto decay = gateDecay(romImage, load(0x4000231c, 1));
    const auto threshold = gateThreshold(romImage, load(0x4000231e, 1));
    store(0x4000231f, 1, 1);
    clockedFeatureWrite(170, 0, 2);
    clockedXWrite(306 + decay.interpolationTicks, decay.address, decay.value);
    clockedXWrite(303 + threshold.interpolationTicks, threshold.address, threshold.value);
    if (enabled)
        clockedFeatureWrite(305, 2);
    advance(cycle + (enabled ? 140 : 141));
    ++presetStageCounts[1];
}

void HeadlessArm::cacheRecallPedal(const RecallPreset& preset) {
    const auto pedalPosition = load(0x400000d6, 1);
    const bool post = preset[0x17] != 0;
    const bool wah = load(0x40002328, 1) != 0;
    const auto wahPosition = wah ? preset[0x12] : 0;
    const std::array<std::uint8_t, 9> controls{
        static_cast<std::uint8_t>(pedalPosition), preset[0x16], post, 1,
        preset[0x13], static_cast<std::uint8_t>(wahPosition), wah, preset[0x14], 1,
    };
    writeMemory(0x400023cf, controls);
    store(0x40002329, wahPosition, 1);
    advance(cycle + 131 + post + (wah ? 3 : 0));
    ++presetStageCounts[2];
}

void HeadlessArm::applyRecallPedal() {
    const bool post = load(0x400023d1, 1) != 0;
    const bool wah = load(0x400023d5, 1) != 0;
    const auto volume = recallVolume(romImage, load(0x400023d0, 1), load(0x400023cf, 1), post);
    const auto wahGain = recallWah(romImage, load(0x400023d3, 1), load(0x400023d6, 1), load(0x400023d4, 1));
    store(0x400023ce, 1, 1);
    clockedFeatureWrite(189, 0, post ? 0x1000 : 0x2000);
    clockedFeatureWrite(301, post ? 0x2000 : 0x1000);
    clockedXWrite((post ? 318 : 319) + volume.interpolationTicks, volume.address, volume.value);
    clockedFeatureWrite(post ? 316 : 317, 0, 4);
    clockedXWrite(320 + wahGain.interpolationTicks, wahGain.address, wahGain.value);
    if (wah)
        clockedFeatureWrite(313, 4);
    store(0x400023d2, 0, 1);
    store(0x400023d7, 0, 1);
    advance(cycle + (wah ? 149 : 150));
    ++presetStageCounts[3];
}

bool HeadlessArm::nativePresetEffectApply() {
    const auto caller = reg(ArmRegister::Lr);
    if (caller != effectApplyReturn || !(load(effectTransition, 1) & 1) ||
        load(0x400005c8) != 1 || !load(shiEnabled, 1))
        return false;

    RecallPreset preset;
    readMemory(livePreset, preset);
    clockedEffectControls(preset);
    ++effectCounts[2];
    setReg(ArmRegister::R0, caller);
    setReg(ArmRegister::Pc, caller);
    return true;
}

void HeadlessArm::clockedEffectControls(const RecallPreset& preset) {
    // 0x800108e4 stages the selector and effect controls with the write gate closed.
    const auto slot = preset[0x28];
    store(effectWriteGate, 0, 1);
    advance(cycle + 11);
    clockedEffectSelect(slot);
    const bool delay = preset[3] != 0, modulation = preset[4] != 0;
    store(delayEnabled, delay, 1);
    store(modulationEnabled, modulation, 1);
    if (slot != 14)
        store(swellEnabled, 0, 1);
    const auto displayMode = load(load(activeEffectDescriptor) + 24, 1);
    const auto controlTicks = cachePresetEffectControls(preset, displayMode);
    advance(cycle + 30 + delay + modulation + (slot == 14 ? 4 : 15) + controlTicks);

    // 0x8000f298 opens the gate and applies the prepared controls to the DSP.
    store(effectWriteGate, 1, 1);
    advance(cycle + 10);
    clockedEffectSelect(load(pendingEffectSlot, 1));
    store(0x40000b74, load(0x400022a6, 2), 4);
    advance(cycle + 13);
}

unsigned HeadlessArm::cachePresetEffectControls(const RecallPreset& preset, unsigned displayMode) {
    const auto slot = preset[0x28];
    const auto& route = slot < presetEffectRoutes.size() ? presetEffectRoutes[slot] : unrecognizedEffectRoute;
    unsigned ticks = route.dispatchTicks + (route.family == PresetEffectFamily::DelayOnly ? 1 : 3);
    if (route.delayFirst)
        ticks += cachePresetDelay(preset, displayMode);

    switch (route.family) {
    case PresetEffectFamily::DelayOnly:
        break;
    case PresetEffectFamily::Chorus: {
        const auto period = littleHalfword(preset, 0x30);
        ticks += cacheModulationPeriod(0x4000229c, period, 50, displayMode);
        const auto depth = chorusFlangerDepth(romImage, slot, littleHalfword(preset, 0x2a), std::max(50u, period));
        store(depth.address, depth.value, 2);
        store(0x4000229a, littleHalfword(preset, 0x2e), 2);
        store(0x4000230d, preset[0x2c], 1);
        // Includes the extra modeled tick at the page-crossing BL at 0x800107fe.
        ticks += 46 + depth.interpolationTicks;
        break;
    }
    case PresetEffectFamily::Compressor:
        store(compressorRatio, preset[0x32] / 43, 1);
        ticks += 23 + divisionTicks(preset[0x32], 43, true);
        break;
    case PresetEffectFamily::Rotary: {
        const auto fast = littleHalfword(preset, 0x34), slow = littleHalfword(preset, 0x36);
        const bool fastSelected = preset[0x38] != 0;
        store(rotaryFastPeriod, fast, 2);
        store(rotarySlowPeriod, slow, 2);
        store(0x40002315, preset[0x29], 1);
        store(rotaryFastSelected, fastSelected, 1);
        cacheRotaryTarget();
        ticks += 79;
        break;
    }
    case PresetEffectFamily::Tremolo:
        store(tremoloMix, preset[0x3c], 1);
        ticks += 24 + cacheModulationPeriod(tremoloPeriod, littleHalfword(preset, 0x3e), 25, displayMode);
        break;
    case PresetEffectFamily::Swell: {
        const bool enabled = preset[0x3b] != 0;
        store(swellEnabled, enabled, 1);
        store(swellRampControl, preset[0x39], 1);
        ticks += 34 + enabled;
        break;
    }
    }
    if (!route.delayFirst)
        ticks += cachePresetDelay(preset, displayMode);
    return ticks;
}

unsigned HeadlessArm::cachePresetDelay(const RecallPreset& preset, unsigned displayMode) {
    const auto ticks = cacheDelayOffset(littleWord(preset, 0x1c), displayMode);
    store(delayFeedbackControl, preset[0x19], 1);
    store(delayLevelControl, preset[0x1a], 1);
    return 63 + ticks;
}

unsigned HeadlessArm::cacheDelayOffset(unsigned samples, unsigned displayMode) {
    const auto numerator = samples * 1000;
    store(delayOffset, std::max(1u, samples), 4);
    return divisionTicks(numerator, 31'250) + cacheEffectDisplayPeriod(numerator / 31'250, displayMode);
}

unsigned HeadlessArm::cacheEffectDisplayPeriod(unsigned period, unsigned mode) {
    // The descriptor selects the period conversion in 0x8000e64c.
    unsigned ticks = 13;
    if (mode == 1) {
        ticks = 14 + divisionTicks(period, 2);
        period /= 2;
    } else if (mode == 2) {
        ticks = 14;
        period *= 2;
    }
    store(0x400022a6, period & 0xffff, 2);
    return ticks;
}

unsigned HeadlessArm::cacheModulationPeriod(std::uint32_t address, unsigned period, unsigned minimum,
                                           unsigned displayMode) {
    const auto clamped = std::max(minimum, period);
    store(address, clamped, 2);
    return 15 + (period < minimum) + cacheEffectDisplayPeriod(clamped, displayMode);
}

void HeadlessArm::clockedEffectSelect(unsigned selector) {
    const bool outOfRange = selector >= 16;
    if (outOfRange)
        selector = 0;
    const auto descriptor = load(0x8001ba6c + 4 * selector);
    store(pendingEffectSlot, selector, 1);
    store(activeEffectDescriptor, descriptor, 4);
    advance(cycle + 19 + outOfRange);
    if (!load(effectWriteGate, 1)) {
        advance(cycle + 2);
        ++effectSelectionCounts[0];
        return;
    }

    advance(cycle + 6);
    if (selector != load(activeEffectSlot, 1)) {
        advance(cycle + 2);
        beginEffectTransition();
        advance(cycle + 7);
        const auto stream = load(descriptor + 8);
        if (stream != load(effectStreamCache)) {
            clockedEffectStream(stream, 4);
            store(effectStreamCache, stream, 4);
            advance(cycle + 6);
            ++presetStageCounts[4];
            ++effectSelectionCounts[3];
        } else {
            ++effectSelectionCounts[2];
        }
    } else {
        // Each disabled group follows its original setter before the new targets are loaded.
        advance(cycle + 4);
        if (!load(modulationEnabled, 1)) {
            advance(cycle + 10);
            disableModulation();
            advance(cycle + 2);
        }
        advance(cycle + 4);
        if (!load(delayEnabled, 1)) {
            advance(cycle + 10);
            disableDelay();
            advance(cycle + 2);
        }
        advance(cycle + 4);
        if (!load(swellEnabled, 1)) {
            advance(cycle + 10);
            clockedSwellEnable(false);
            advance(cycle + 2);
        }
        ++effectSelectionCounts[1];
    }

    const auto wet = load(descriptor + 12), dry = load(descriptor + 16);
    if (wet != 0xffffff)
        store(modulationWet, wet, 4);
    if (dry != 0xffffff)
        store(modulationDry, dry, 4);
    advance(cycle + 13 + 5 * (wet != 0xffffff) + 5 * (dry != 0xffffff));
    clockedEffectRefresh(delayOffsetApply);
    advance(cycle + 1);
    clockedEffectRefresh(delayFeedbackApply);
    advance(cycle + 1);
    clockedEffectRefresh(delayLevelApply);
    const auto callback = load(descriptor + 20);
    advance(cycle + 5);
    if (callback) {
        advance(cycle + 5);
        clockedEffectRefresh(callback & ~1u);
    }
    advance(cycle + 2);
    endEffectTransition(load(descriptor + 4));
    store(activeEffectSlot, selector, 1);
    advance(cycle + 6);
}

void HeadlessArm::beginEffectTransition() {
    store(effectTransition, load(effectTransition, 1) | effectTransitionBit, 1);
    clockedXWrite(166, 0xb, 0x020000);
    advance(cycle + 153);
    disableDelay();
    advance(cycle + 1);
    disableModulation();
    advance(cycle + 1);
    clockedSwellEnable(false);
    clockedFeatureWrite(164, 0, 0x4fe8);
    advance(cycle + 141);
}

void HeadlessArm::disableDelay() {
    clockedXWrite(149, 0xee, 0);
    clockedFeatureWrite(300, 0, delayStereoBit);
    advance(cycle + 140);
}

void HeadlessArm::disableModulation() {
    clockedXWrite(149, 0xf2, 0);
    clockedXWrite(281, 0xf0, 0x7fffff);
    clockedFeatureWrite(298, 0, modulationTypeBits);
    clockedFeatureWrite(302, 0, modulationStereoBits);
    advance(cycle + 140);
}

void HeadlessArm::clockedSwellEnable(bool enabled) {
    clockedFeatureWrite(enabled ? 170 : 166, enabled ? swellBit : 0, enabled ? 0 : swellBit);
    advance(cycle + 138);
}

void HeadlessArm::endEffectTransition(std::uint32_t mask) {
    // The firmware sends the exit command even when the descriptor has stayed the same.
    clockedXWrite(155, 0xb, 0x001800);
    const auto flags = load(effectTransition, 1) & ~effectTransitionBit;
    store(effectTransition, flags, 1);
    clockedFeatureWrite((flags & 1 ? 358 : 343), mask & 0x280);
    const bool stereo = load(stereoEffects, 1) != 0;
    advance(cycle + 137);
    restoreDelay(mask, stereo);
    advance(cycle + 1);
    restoreModulation(mask, stereo);
    advance(cycle + 1);
    if (load(swellEnabled, 1)) {
        clockedSwellEnable(true);
    } else {
        advance(cycle + 7);
    }
    advance(cycle + 6);
}

void HeadlessArm::restoreDelay(std::uint32_t mask, bool stereo) {
    if (!load(delayEnabled, 1)) {
        advance(cycle + 7);
        return;
    }
    if (!stereo) {
        clockedFeatureWrite(176, 0, delayStereoBit);
        advance(cycle + 138);
    } else if (mask & delayStereoBit) {
        clockedFeatureWrite(181, delayStereoBit);
        advance(cycle + 139);
    } else {
        advance(cycle + 19);
    }
    clockedXWrite(149, 0xee, load(delayWet));
    advance(cycle + 135);
}

void HeadlessArm::restoreModulation(std::uint32_t mask, bool stereo) {
    if (!load(modulationEnabled, 1)) {
        advance(cycle + 7);
        return;
    }
    if (!stereo) {
        clockedFeatureWrite(175, 0, modulationStereoBits);
        advance(cycle + 138);
    } else {
        advance(cycle + 10);
        if (mask & 0x800) {
            clockedFeatureWrite(171, 0x800);
            advance(cycle + 136);
        } else {
            advance(cycle + 6);
        }
        if (mask & 8) {
            clockedFeatureWrite(169, 8);
            advance(cycle + 136);
        } else {
            advance(cycle + 5);
        }
        advance(cycle + 3);
    }
    clockedXWrite(149, 0xf2, load(modulationWet));
    clockedXWrite(282, 0xf0, load(modulationDry));
    clockedFeatureWrite(302, mask & modulationTypeBits);
    advance(cycle + 138);
}

void HeadlessArm::clockedEffectStream(std::uint32_t cursor, unsigned entryTicks) {
    // 0x8000e69c returns zero for index zero and otherwise reads a big-endian dictionary word.
    const auto word = [this](unsigned index) {
        if (!index)
            return 0u;
        constexpr std::uint32_t dictionary = 0x80022d90;
        const auto address = dictionary + 3 * (index - 1);
        return (load(address, 1) << 16) | (load(address + 1, 1) << 8) | load(address + 2, 1);
    };
    constexpr unsigned firstWrite = 248, followingWrite = 377, zeroIndexSavings = 27;
    unsigned gap = firstWrite + entryTicks;
    while (const auto destination = load(cursor, 1)) {
        const auto value = load(cursor + 1, 1);
        clockedXWrite(gap - (value ? 0 : zeroIndexSavings), word(destination), word(value));
        gap = followingWrite;
        cursor += 2;
    }
    advance(cycle + (gap == followingWrite ? 140 : 11 + entryTicks));
}

void HeadlessArm::clockedEffectRefresh(std::uint32_t address) {
    switch (address) {
    case delayOffsetApply:
        clockedDelayOffset();
        ++effectRefreshCounts[0];
        break;
    case delayFeedbackApply:
        clockedDelayFeedback();
        ++effectRefreshCounts[1];
        break;
    case delayLevelApply:
        clockedDelayLevel();
        ++effectRefreshCounts[2];
        break;
    case chorusApply:
        clockedChorus();
        ++effectRefreshCounts[3];
        break;
    case rotaryApply:
        clockedRotary();
        ++effectRefreshCounts[4];
        break;
    case tremoloApply:
        clockedTremolo();
        ++effectRefreshCounts[5];
        break;
    case compressorApply:
        clockedCompressorRatio();
        ++effectRefreshCounts[6];
        break;
    case swellApply:
        clockedSwellRamp();
        ++effectRefreshCounts[7];
        break;
    default:
        fail("Unexpected effect recalculation callback", address);
    }
}

void HeadlessArm::clockedCompressorRatio() {
    const auto ratio = load(compressorRatio, 1);
    clockedEffectStream(load(0x8001baac + 4 * ratio), 10);
    advance(cycle + 2);
}

void HeadlessArm::clockedSwellRamp() {
    const auto ramp = swellRamp(romImage, load(swellRampControl, 1));
    clockedXWrite(159 + nineHalfwordTableTicks + ramp.interpolationTicks, ramp.address, ramp.value);
    advance(cycle + 136);
}

std::pair<bool, unsigned> HeadlessArm::effectGroupHold() {
    // 0x8000b748 tests bit 4 for transition group 4. Bit 0 selects its longer path.
    const auto flags = load(effectTransition, 1);
    return {(flags & 0x10) != 0, (flags & 1) ? 42 : 27};
}

void HeadlessArm::clockedDelayOffset() {
    clockedXWrite(150, 0xdc, load(delayOffset));
    advance(cycle + 135);
}

void HeadlessArm::clockedDelayFeedback() {
    const auto feedback = delayFeedback(romImage, load(delayFeedbackControl, 1));
    clockedXWrite(161 + nineHalfwordTableTicks + feedback.interpolationTicks, feedback.address, feedback.value);
    advance(cycle + 136);
}

void HeadlessArm::clockedDelayLevel() {
    const auto level = delayLevel(romImage, load(delayLevelControl, 1));
    const auto [held, holdTicks] = effectGroupHold();
    store(delayWet, level.value, 4);
    // The ARM refreshes the cached target even when it defers the SHI write.
    const auto ticks = 22 + nineHalfwordTableTicks + level.interpolationTicks + holdTicks;
    if (!held && load(delayEnabled, 1)) {
        clockedXWrite(ticks + 153, level.address, level.value);
        advance(cycle + 135);
    } else {
        advance(cycle + ticks + (held ? 2 : 6));
    }
}

void HeadlessArm::clockedChorus() {
    const auto rate = oscillatorRate(load(0x4000229c, 2));
    const auto feedback = modulationFeedback(load(0x4000230d, 1));
    // The selector has already updated the depth, offset and period caches.
    clockedXWrite(154, 0xde, load(0x4000229a, 2));
    clockedXWrite(292 + rate.interpolationTicks, rate.address, rate.value);
    clockedXWrite(294, 0x101, load(0x40002298, 2) << 14);
    clockedXWrite(303 + feedback.interpolationTicks, feedback.address, feedback.value);
    advance(cycle + 138);
}

void HeadlessArm::clockedRotary(unsigned depthGap) {
    const auto period = clockedRotaryRate(2);
    const auto depth = rotaryDepth(romImage, period, load(0x40002315, 1));
    clockedXWrite(depthGap + depth.interpolationTicks, depth.address, depth.value);
    advance(cycle + 139);
}

void HeadlessArm::periodicRotary() {
    if (load(load(activeEffectDescriptor), 2) != 0x4000 ||
        !load(effectWriteGate, 1) || !load(modulationEnabled, 1))
        return;
    if (cpu) {
        call(0x8000f23c, {});
    } else {
        advance(cycle + 17);
        clockedRotary();
        advance(cycle + 2);
    }
}

unsigned HeadlessArm::clockedRotaryRate(unsigned entryTicks) {
    // 0x8000e994 advances to the rate write. The caller budgets the return path.
    constexpr std::uint32_t activePeriod = 0x4000229e;
    auto period = load(activePeriod, 2);
    const auto target = load(rotaryTargetPeriod, 2);
    unsigned ticks = 174;
    // The current period approaches the target by different increments in each direction.
    if (period < target) {
        const auto difference = 2 * (target - period);
        period += difference / 256 + 1;
        ticks = (period < target ? 200 : 199) + divisionTicks(difference, 256, true);
        period = std::min(period, target);
    } else if (period > target) {
        const auto difference = 10 * (period - target);
        period -= difference / 256 + 1;
        ticks = (period > target ? 205 : 204) + divisionTicks(difference, 256, true);
        period = std::max(period, target);
    }
    if (period == 0) {
        period = 1;
        ticks += 3;
    }
    store(activePeriod, period, 2);
    const auto rate = oscillatorRate(2 * period);
    clockedXWrite(entryTicks + ticks + rate.interpolationTicks, rate.address, rate.value);
    return period;
}

void HeadlessArm::clockedTremolo() {
    advance(cycle + 2);
    clockedTremoloMix();
    const auto rate = oscillatorRate(load(tremoloPeriod, 2));
    clockedXWrite(157 + rate.interpolationTicks, rate.address, rate.value);
    advance(cycle + 138);
}

void HeadlessArm::clockedTremoloMix() {
    const auto mix = load(tremoloMix, 1);
    const auto wet = 0x7fffff * mix, dry = 0x7fffff * (255 - mix);
    store(modulationWet, wet / 255, 4);
    store(modulationDry, dry / 255, 4);
    const auto [held, holdTicks] = effectGroupHold();
    const auto mixTicks = holdTicks + divisionTicks(wet, 255, true) + divisionTicks(dry, 255, true);
    if (!held && load(modulationEnabled, 1)) {
        clockedXWrite(180 + mixTicks, 0xf2, wet / 255);
        clockedXWrite(282, 0xf0, dry / 255);
        advance(cycle + 135);
    } else {
        advance(cycle + mixTicks + (held ? 29 : 33));
    }
}

void HeadlessArm::cacheRecallReverb(const RecallPreset& preset) {
    const bool previouslyEnabled = load(reverbControls, 1) != 0;
    const bool enabled = preset[5] != 0;
    const bool spring = preset[0x25] == 0;
    store(reverbControls, enabled, 1);
    writeMemory(reverbControls + 1, std::span{preset}.subspan<0x20, 5>());
    store(reverbControls + 6, spring, 1);
    store(reverbControls + 7, 0, 1);
    advance(cycle + (enabled ? 108 : 107) + (enabled != previouslyEnabled ? 7 : 0) - spring);
    ++effectCounts[0];
}

void HeadlessArm::refreshRecallReverb() {
    // 0x80014890 opens the gate and calls the appropriate mode loader.
    store(reverbControls + 7, 1, 1);
    const bool spring = load(reverbControls + 6, 1) != 0;
    clockedReverbMode(spring, 9);
    advance(cycle + (spring ? 2 : 3));
}

void HeadlessArm::clockedReverbMode(bool spring, unsigned entryTicks) {
    store(reverbControls + 6, spring, 1);
    const bool insidePreset = load(effectTransition, 1) & 1;
    clockedXWrite(entryTicks + 176, 0xb, 0x020000);
    clockedXWrite(302, 0x96, 0);
    if (spring) {
        clockedXWrite(288, 9, 1);
        clockedFeatureWrite(297, 0x10);
    } else {
        clockedFeatureWrite(304, 0, 0x10);
        clockedXWrite(284, 9, 9);
    }
    clockedReverbParameter(ReverbParameter::Decay, spring, spring ? 313 : 310);
    for (const auto parameter : {ReverbParameter::Density, ReverbParameter::Diffusion, ReverbParameter::Tone})
        clockedReverbParameter(parameter, spring, spring ? 316 : 317);
    clockedXWrite((spring ? 340 : 342) + 15 * insidePreset, 0x96, 0); // Transition masks the level.
    clockedXWrite(298, 0xb, 0x001800);
    const bool enabled = load(reverbControls, 1) != 0;
    const auto transitionTicks = 30 * insidePreset - spring;
    if (enabled)
        clockedReverbParameter(ReverbParameter::Level, spring, 379 + transitionTicks);
    else
        clockedXWrite(368 + transitionTicks, 0x96, 0);
    advance(cycle + (enabled ? 150 : 147));
}

std::uint32_t HeadlessArm::clockedShiWord(std::uint64_t launch, std::uint32_t word) {
    if (pendingSpi || selectStart || !(pins[0] & select))
        fail("Native SHI entered with a transfer active", shiTransfer);

    // ARM 0x800151ea samples HREQ 122 ticks before the first SPDR store.
    // The retry at 0x8000ba4a charges 65 ticks and samples the live pin again.
    constexpr unsigned readyToLaunch = 122, readyRetry = 65, maxPolls = 2000;
    auto sample = launch - readyToLaunch;
    for (unsigned count = 1;; ++count) {
        advance(sample);
        if (clock->ready(sample))
            break;
        if (count == maxPolls)
            fail("Native SHI timed out waiting for HREQ", shiTransfer);
        sample += readyRetry;
    }
    launch = sample + readyToLaunch;
    advance(launch);
    clock->startWord(launch);
    std::uint32_t reply = 0;
    constexpr unsigned byteTicks = 8 * 24, byteGap = 28;
    for (int shift : {16, 8, 0}) {
        advance(launch + byteTicks);
        spiResult = clock->finishByte(cycle, static_cast<std::uint8_t>(word >> shift));
        ++spiBytes;
        reply = (reply << 8) | spiResult;
        launch = cycle + byteGap;
    }
    ++transportCounts[3];
    return reply;
}

void HeadlessArm::clockedXWrite(unsigned gap, std::uint32_t address, std::uint32_t word) {
    clockedShiWord(cycle + gap, 1);
    clockedShiWord(cycle + 265, address);
    clockedShiWord(cycle + 265, word);
}

std::uint32_t HeadlessArm::clockedXRead(unsigned gap, std::uint32_t address) {
    clockedShiWord(cycle + gap, 8);
    clockedShiWord(cycle + 265, address);
    clockedShiWord(cycle + 265, 0);
    return clockedShiWord(cycle + 267, 0);
}

void HeadlessArm::clockedDspUpload(unsigned mode, unsigned gap) {
    constexpr auto resetSet = gpio + 0x24, resetClear = gpio + 0x2c;
    const auto firstBootWord = cycle + gap;
    advance(firstBootWord - 100'347);
    clock->selectDspImage(mode);
    gpioWrite(resetClear, reset);
    advance(cycle + 80'100);
    gpioWrite(resetSet, reset);
    const auto sendImage = [this](std::uint32_t address, std::uint64_t launch) {
        const auto word = [this](std::uint32_t at) {
            return (load(at, 1) << 16) | (load(at + 1, 1) << 8) | load(at + 2, 1);
        };
        const auto count = word(address);
        for (unsigned index = 1; index <= count; ++index) {
            clockedShiWord(launch, word(address + 3 * index));
            launch = cycle + 295;
        }
    };
    sendImage(0x80021363, firstBootWord);
    constexpr std::array modeImages{0x8002138au, 0x80022278u, 0x800226c2u};
    sendImage(modeImages.at(mode - 1), cycle + 80'359);
    store(0x400005c8, mode, 4);
}

void HeadlessArm::clockedTunerPitch(unsigned frequency, unsigned gap) {
    frequency = std::clamp(frequency, 436u, 445u);
    constexpr std::uint32_t tunerCalibration = 0x40000a88;
    if (frequency != load(tunerCalibration)) {
        store(tunerCalibration, frequency, 4);
        store(0x40002320, 1, 1);
    }
    store(0x4000220c, frequency, 4);
    const auto pair = 0x8001d31c + (frequency - 436) * 8;
    clockedXWrite(gap, 0x1e, load(pair));
    clockedXWrite(285, 0x1f, load(pair + 4));
}

void HeadlessArm::clockedTunerVolume(unsigned position, unsigned gap) {
    constexpr std::uint32_t tunerVolume = 0x40000a84, table = 0x8001d370;
    if (position != load(tunerVolume, 1)) {
        store(tunerVolume, position, 1);
        store(0x40002320, 1, 1);
    }
    store(0x40002210, position, 4);
    const auto gain = armInterpolate(position, 16, 16, [this](unsigned index) {
        return static_cast<int>(load(table + 4 * index));
    });
    clockedXWrite(gap + gain.ticks, 0x1d, gain.value);
}

void HeadlessArm::clockedTunerDisplay() {
    const auto winner = clockedXRead(187, 0x12);
    const auto envelope = clockedXRead(282, 0x21);
    const bool valid = winner >= 0x280 && winner <= 0x2ac && envelope >= 0x4001;
    const auto note = winner % 12;
    const bool flatName = valid && (note == 1 || note == 3 || note == 6 || note == 8 || note == 11);
    auto displayTicks = setPanelCharacter(0, ' ');
    displayTicks += setPanelCharacter(1, valid ? load(0x8001d310 + note, 1) : '-');
    displayTicks += setPanelCharacter(2, flatName ? 'b' : ' ');
    constexpr std::uint32_t referenceDisplay = 0x40002208;
    const auto remaining = load(referenceDisplay);
    if (remaining)
        store(referenceDisplay, remaining - 1, 4);
    const auto ratio = valid ? clockedXRead(528 + displayTicks, 0x14) : 0;
    displayTicks += setPanelLed(9, valid && ratio >= 0x3bc246);
    displayTicks += setPanelLed(10, valid && ratio < 0x3f8a52);
    advance(cycle + 152 + displayTicks);
}

void HeadlessArm::initializeMode1Dsp() {
    // 0x80010a44 seeds the amplifier cache and issues the shared mode-1
    // configuration before 0x80010ac8 applies a tone.
    store(0x40002321, 1, 1); // The SHI path sets this byte at 0x8000f962.
    store(0x400022b8, 0xff, 1);
    store(0x40000298, 0, 4);
    store(0x400002d0, 0x7f1a37, 4);
    store(0x400002e4, 0x7fffff, 4);
    for (unsigned index = 0; index < 35; ++index)
        clockedXWrite(index ? 290 : 327, load(0x8001d3b4 + 2 * index, 2), load(0x8001ce9c + 4 * index));

    store(0x400022cc, 0xff, 1);
    store(0x400022cb, 0, 1);
    store(0x400022cd, 1, 1);
    store(cabinetBank, 0, 4);
    advance(cycle + 169);
    clockedCabinetStream(0x800212b7);
    clockedXWrite(152, 0x11, 8);
    clockedXWrite(281, 0x12, 4);
    clockedXWrite(281, 0x0f, 0x7f9696);
    clockedXWrite(281, 0x14, 0x00ce4c);
    store(0x4000229e, 3000, 2);
    store(activeEffectSlot, 0xff, 1);
    store(0x40000a6c, 0, 4);
    clockedEffectStream(0x8002309f, 148);
    clockedFeatureWrite(166, 1);
    store(0x400023cf, 0xff, 1);
    store(0x400023d2, 1, 1);
    store(0x40002323, 0, 1);
}

void HeadlessArm::initializeCabinetRoute(unsigned entryTicks) {
    // 0x80010a7c selects the configured output route before applying the tone.
    const auto direct = load(directRoute, 1);
    store(0x400022cd, !direct, 1);
    store(cabinetBank, 0, 4);
    clockedCabinet(load(livePreset + 0x27, 1), entryTicks, false);
    const auto room = load(livePreset + 0x26, 1);
    store(0x400022ca, room, 1);
    const auto air = direct ? recallAirGain(romImage, room) : RecallEffectWrite{0xd9, 0, 0};
    clockedXWrite(308 + 181 * direct + air.interpolationTicks, air.address, air.value);
}

void HeadlessArm::restoreAfterTuner(unsigned gap) {
    clockedDspUpload(1, gap);
    initializeMode1Dsp();
    clockedXWrite(714, 0xe6, 0x7fff00);
    initializeCabinetRoute(170);
    RecallPreset preset;
    readMemory(livePreset, preset);
    applyNativePreset(preset, 321);

    // 0x800181f4 resets the indicators and overlays before 0x80018108
    // refreshes the normal display. The harness then calls 0x80017fd0 once.
    const auto normal = resetNormalIndicators();
    const auto overlays = resetPanelRecall();
    const auto display = refreshNativeNormalDisplay();
    const auto scheduled = refreshNativeNormalDisplay();
    // The initializer set the Manual display cache before both refreshes.
    // The steady Manual branch at 0x800180a2 removes 33 ticks per call.
    const auto refreshTicks = display + scheduled - 66 * (load(manualMode, 1) != 0);
    advance(cycle + 1'513 + normal + overlays + refreshTicks);
}

void HeadlessArm::clockedFeatureWrite(unsigned gap, std::uint32_t set, std::uint32_t clear) {
    const auto feature = (load(featureShadow) & ~clear) | set;
    store(featureShadow, feature, 4);
    clockedXWrite(gap, 0xc, feature);
}

void HeadlessArm::returnFromNativeShi(std::uint32_t address, std::uint32_t r0, std::uint32_t r1,
                                     std::uint32_t flags) {
    // Preserve the original successful return, including caller-scratch state.
    setReg(ArmRegister::R0, r0);
    setReg(ArmRegister::R1, r1);
    setReg(ArmRegister::R2, 4);
    setReg(ArmRegister::R3, 0x40000b60);
    setReg(ArmRegister::Lr, 0x8001515f);
    setReg(ArmRegister::Cpsr, (reg(ArmRegister::Cpsr) & 0x0fffffff) | flags);
    setReg(ArmRegister::Pc, address);
}

void HeadlessArm::nativeShiTransfer() {
    const auto destination = reg(ArmRegister::R0);
    const auto address = reg(ArmRegister::Lr);
    // The first sample is the twelfth instruction, including the entry PUSH.
    const auto reply = clockedShiWord(cycle + 12 + 122, reg(ArmRegister::R1));
    if (destination)
        store(destination, reply, 4);
    // Successful SPI status poll, deselect, optional result store and return.
    advance(cycle + 121 + (destination ? 1 : 0));
    returnFromNativeShi(address, 1, address);
}

void HeadlessArm::nativeGainFade() {
    const auto gain = clockedGainFade();
    store(reg(ArmRegister::Sp) - 8, gain, 4);
    returnFromNativeShi(gainFadeReturn, gainFadeReturn, 0x8000b673);
}

std::uint32_t HeadlessArm::clockedGainFade() {
    // ARM 0x8000b638 through 0x8000b676. Each gap is a count along the
    // successful instruction path measured from the last SPI byte completion.
    ++transportCounts[0];
    clockedXWrite(151, 0xe4, 0xf00000);
    clockedXWrite(281, 0xe2, 0);
    unsigned gap = 281;
    std::uint32_t gain;
    const auto timeout = cycle + 48'000'000;
    do {
        if (cycle >= timeout)
            fail("Native gain fade did not reach the gain stop range", gainFade);
        clockedShiWord(cycle + gap, 8);
        clockedShiWord(cycle + 265, 0xe5);
        clockedShiWord(cycle + 265, 0);
        gain = clockedShiWord(cycle + 267, 0);
        ++transportCounts[1];
        gap = 292;
    } while (gain >= 0x100 && gain < 0xf00000);
    clockedXWrite(gain < 0x100 ? 287 : 292, 0xe4, 0);
    advance(cycle + 136);
    return gain;
}

void HeadlessArm::nativeCabinetStream(std::uint32_t cursor) {
    const auto address = reg(ArmRegister::Lr);
    const auto [next, lastWord] = clockedCabinetStream(cursor);
    store(reg(ArmRegister::Sp) - 24, lastWord, 4);
    returnFromNativeShi(address, next, address, 0x80000000);
}

std::pair<std::uint32_t, std::uint32_t> HeadlessArm::clockedCabinetStream(std::uint32_t cursor) {
    // The cabinet loader supplies the selected ROM stream. Parse each
    // count, destination and big-endian 24-bit word at the original cadence.
    auto launch = cycle + 156;
    std::uint32_t lastWord = 0;
    ++transportCounts[2];
    for (;;) {
        if (cursor >= armEnd)
            fail("Unterminated native cabinet stream", cursor);
        const auto count = load(cursor++, 1);
        if (!count)
            break;
        if (cursor + 1 + count * 3 > armEnd)
            fail("Truncated native cabinet stream", cursor);
        const auto destination = load(cursor++, 1);
        if (count != 1) {
            clockedShiWord(launch, 4);
            launch = cycle + 263;
        }
        clockedShiWord(launch, count);
        clockedShiWord(cycle + 263, destination);
        launch = cycle + 293;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto raw = load(cursor, 3);
            lastWord = ((raw & 0xff) << 16) | (raw & 0xff00) | (raw >> 16);
            clockedShiWord(launch, lastWord);
            cursor += 3;
            launch = cycle + 294;
        }
        launch = cycle + 280;
    }
    advance(cycle + 136);
    return {cursor, lastWord};
}

void HeadlessArm::onCode(std::uint32_t address) {
    if (address == 0x8000dd78 || address == 0x8000dcc4) {
        const bool program = address == 0x8000dd78;
        const auto sector = reg(program ? ArmRegister::R1 : ArmRegister::R0);
        const auto offset = program ? reg(ArmRegister::R2) : 0;
        const auto size = program ? reg(ArmRegister::R3) : 0x1000;
        const auto dest = flashBase + (sector << 12) + offset;
        const auto lastSector = serviceActive() ? 0x7f : 0x7e;
        if (sector < 0x65 || sector > lastSector || offset > 0x1000 || size > 0x1000 - offset)
            fail("Settings flash write outside a sector", dest);
        std::vector<std::uint8_t> bytes(size, 0xff);
        if (program) {
            readMemory(reg(ArmRegister::R0), bytes);
            std::vector<std::uint8_t> old(size);
            readMemory(dest, old);
            for (unsigned index = 0; index < size; ++index)
                if ((old[index] & bytes[index]) != bytes[index])
                    fail("Settings flash write needs an erase", dest + index);
        }
        writeMemory(dest, bytes);
        setReg(ArmRegister::R0, 1);
        setReg(ArmRegister::Pc, reg(ArmRegister::Lr));
        return;
    }

    if (address == normalReady) {
        if (!normalReached) {
            normalReached = true;
            cpu->stop("stop ARM at normal mode");
        }
        return;
    }
    const auto descriptor = reg(ArmRegister::R5);
    if (load(descriptor + 1, 1) && !(reg(ArmRegister::Cpsr) & 0x80)) {
        waitingUart = load(descriptor + 8);
        if (waitingUart != uart0 && waitingUart != uart1)
            fail("Unexpected UART descriptor", descriptor);
        cpu->stop("yield ARM for UART transmit IRQ");
    }
}

std::uint32_t HeadlessArm::panelPins() const {
    switch ((~pins[1] >> 22) & 7) {
    case 1: return 0x300000 ^ (unsigned(panelSelectors[1]) << 16) ^ ((panelDigital & saveButtonMask) << 16)
                   ^ ((panelDigital & gateButtonMask) << 9);
    case 2: return 0x300000 ^ (unsigned(panelSelectors[0]) << 16) ^ ((panelDigital & nextButtonMask) << 13)
                   ^ ((panelDigital & midiButtonMask) << 10);
    case 4: return 0x360000 ^ ((panelDigital & 0x200u) << 12) ^ ((panelDigital & 0x10u) << 16) ^ ((panelDigital & 0x40u) << 12)
                   ^ ((panelDigital & previousButtonMask) << 10);
    default: return 0;
    }
}

void HeadlessArm::gpioWrite(std::uint32_t address, std::uint32_t value) {
    const unsigned port = (address - gpio) / 16;
    auto& current = pins[port];
    const auto old = current;
    switch ((address - gpio) % 16) {
    case 0: current = value; break;
    case 4: current |= value; break;
    case 12: current &= ~value; break;
    default: return;
    }
    if (port == 2 && ((old ^ current) & reset)) {
        dspReset.emplace_back(spiBytes, (current & reset) != 0);
        if (clock)
            clock->resetDsp(cycle, !(current & reset));
    }
    if (port != 0 || !((old ^ current) & select))
        return;
    if (!(current & select)) {
        selectStart = spiBytes;
    } else if (selectStart) {
        if (pendingSpi || spiBytes - *selectStart != 3)
            fail("SPI select did not frame a 24-bit word", address);
        selectStart.reset();
    }
}

void HeadlessArm::onMmio(bool writing, std::uint32_t address, int size, std::uint32_t value) {
    if (writing) {
        if (address >= gpio && address < gpio + 0x40) {
            gpioWrite(address, value);
        } else if (address == spiData) {
            if (samplingPanel)
                fail("Unexpected SPI during panel sampling", address);
            if (size != 1 || !selectStart)
                fail("SPI byte outside chip select", address);
            const auto byte = static_cast<std::uint8_t>(value);
            if (clock) {
                if (pendingSpi)
                    fail("SPI byte overlapped a transfer", address);
                pendingSpi.emplace(cycle + 8 * (load(spiDivider) & 0xff), byte);
                if (spiBytes == *selectStart)
                    clock->startWord(cycle);
            } else {
                spiResult = dsp.transferByte(byte);
                spiTx.push_back(byte);
                spiRx.push_back(spiResult);
                ++spiBytes;
            }
        } else if (address == memMap && (value & 3) == 2) {
            std::array<std::uint8_t, 64> vectors{};
            cpu->read(sram, vectors);
            cpu->write(0, vectors);
        } else if (address == vicEnable) {
            enabledIrqs |= value;
        } else if (address == vicEnableClear) {
            enabledIrqs &= ~value;
        } else if (address == vicVector) {
            activeUart = 0;
            irqSource.reset();
        }
        return;
    }

    if (address == timer1Count) {
        if (clock)
            value = timer1 + static_cast<std::uint32_t>((cycle - clockOrigin) / (load(timer1Prescale) + 1));
        else
            value = timer1 += 4;
    } else if (address >= gpio && address < gpio + 0x40 && address % 16 == 0) {
        const auto direction = load(address + 8);
        value = pins[(address - gpio) / 16] & direction;
        if (address == gpio + 0x10)
            value |= panelPins() & ~direction;
        if ((physicalPanelAtBoot || nextPanelPoll) && address == gpio + 0x30)
            value |= jackPins() & ~direction;
        if (address == gpio) {
            value &= ~ready;
            // The DSP's HREQ signal is active low at the ARM.
            if (clock && !clock->ready(cycle))
                value |= ready;
        }
    } else if (address == spiStatus) {
        value = pendingSpi ? 0 : 0x80;
    } else if (address == spiData) {
        if (pendingSpi)
            fail("SPI read before transfer completed", address);
        value = spiResult;
    } else if (address == uart0 + 0x14 || address == uart1 + 0x14) {
        value = 0x60;
    } else if (address == uart0 + 8 || address == uart1 + 8) {
        value = activeUart == address - 8 ? 2 : 1;
    } else if (address == vicEnable) {
        value = enabledIrqs;
    } else if (address == vicVector) {
        value = load(vicDefault);
        for (unsigned slot = 0; irqSource && slot < 16; ++slot) {
            if ((load(vicSlotControl + 4 * slot) & 0x3f) == (0x20 | *irqSource)) {
                value = load(vicSlotVector + 4 * slot);
                break;
            }
        }
    } else if (address == pllStatus) {
        value = 0x7ff;
    } else if (address == adcData) {
        value = 0x80000000;
        const auto selectChannel = load(adcData - 4) & 0xff;
        // Cold startup also scans the physical panel before timed polling starts.
        if ((physicalPanelAtBoot || nextPanelPoll) && std::has_single_bit(selectChannel))
            value |= std::uint32_t(panelAdc[std::countr_zero(selectChannel)]) << 6;
    } else {
        return;
    }
    store(address, value, size);
}

void HeadlessArm::stopOnError() noexcept {
    hookError = std::current_exception();
    cpu->stop();
}

} // namespace pod
