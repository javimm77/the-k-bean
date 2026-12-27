#include "headless_arm.h"
#include "arm_parameter_timing.h"

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace pod {
namespace {

constexpr std::uint32_t adcRecords = 0x40000100, sampleIndex = 0x40000264, adcCursor = 0x40000260;
constexpr std::uint32_t digitalRecords = 0x40000574, producerCursor = 0x400005dc;
constexpr std::uint32_t inputScratch = 0x40003240;
constexpr std::uint32_t activePot = 0x400020fc, potTimer = 0x40002100, overlayTimer = 0x40002104;
constexpr std::uint32_t tapLatch = 0x400023e1, saveLatch = 0x400023e2, solitaryPress = 0x400023e3;
constexpr std::uint32_t pressedButtons = 0x400020b4, manualButton = 0x400020c0;
constexpr std::uint32_t saveButton = 0x400020d8, tapButton = 0x400020e0;
constexpr std::uint32_t routingMask = 0x40002406, routingCountdown = 0x40002407;
constexpr std::uint32_t lastTap = 0x40000b70;
constexpr unsigned tapId = 0x15, saveId = 0x14, manualId = 0x0d, tunerId = 0x18, midiId = 0x0f;
constexpr unsigned gateId = 0x12;
constexpr unsigned press = 5, release = 6, repeat = 7;
constexpr std::array digitalIds{9u, 0x11u, 6u, 7u, 0x0bu, 0x0cu, tapId, saveId,
                                gateId, midiId, 0x18u, 2u, manualId, 3u};
constexpr std::array digitInputBits{0u, 0u, 4u, 2u, 8u, 1u, HeadlessArm::tapButtonMask, HeadlessArm::saveButtonMask,
                                    HeadlessArm::gateButtonMask, HeadlessArm::midiButtonMask,
                                    512u, HeadlessArm::previousButtonMask, 64u, HeadlessArm::nextButtonMask};
constexpr std::array adcIds{8u, 4u, 0x0eu, 0x17u, 5u, 0x13u, 0x19u};
constexpr unsigned previousId = 2, nextId = 3;
constexpr std::uint32_t channel = 0x40000a7b, manualMode = 0x40000a7a;
constexpr std::uint32_t saveMode = 0x40002401, saveDestination = 0x4000217c;
constexpr std::uint32_t defaultsMenu = 0x400022ce, defaultsChoice = 0x400022cf, defaultsDisplay = 0x40000510;
constexpr std::uint32_t preset = 0x40000a90;
constexpr std::uint32_t tunerFlag = 0x4000240f, tunerPitch = 0x40000a88, tunerVolume = 0x40000a84;
constexpr std::uint32_t tunerRefresh = 0x40002214, tunerReferenceDisplay = 0x40002208;
constexpr std::uint32_t displayTimeLeft = 0x40000a4c, displayTick = 0x40000a50, displayBase = 0x4000230a;
constexpr std::uint32_t appState = 0x400023ca, appCallback = 0x4000209c, appPhase = 0x400020a0;
constexpr std::uint32_t appDepth = 0x400020a4, appStack = 0x400023cb;
constexpr unsigned channelMenuState = 6, dumpMenuState = 7;
constexpr unsigned cabinetTuningState = 2;
constexpr std::uint32_t cabinetChoice = 0x40000a78, cabinetPreview = 0x40000508;
constexpr std::uint32_t cabinetPrevious = 0x400022c6, cabinetInitialized = 0x400022c7;
constexpr std::uint32_t cabinetSave = 0x400022c8, cabinetNext = 0x400022c9;
constexpr std::array cabinetFlashChoices{3u, 2u, 0u, 1u};
constexpr std::uint32_t storedMidiChannel = 0x40000a7c, settingsCountdown = 0x4000218c;
constexpr std::uint32_t channelMenuReady = 0x40002336, channelPreview = 0x40002337, displayedChannel = 0x4000233a;
constexpr std::uint32_t prevMidiArrow = 0x40002338, nextMidiArrow = 0x4000233b;
constexpr std::uint32_t dumpMenuReady = 0x4000233d, dumpScope = 0x4000233e, displayedDumpScope = 0x40000e8c;
constexpr std::uint32_t ledRecords = 0x400009d8, saveLed = ledRecords + 6 * 10;

} // namespace

PanelLayout HeadlessArm::panelLayout() {
    PanelLayout layout;
    for (unsigned position = 0; position < 16; ++position) {
        for (unsigned selector = 0; selector < 2; ++selector)
            layout.rawSelector[selector][load(0x80021343 + 16 * selector + (position ^ 15), 1)] = position;
        layout.effects[position] = load(0x80023511 + position, 1);
        layout.upperAmps[position] = load(0x80023501 + position, 1);
    }
    return layout;
}

PanelState HeadlessArm::panelState() {
    PanelState state;
    constexpr std::uint32_t tone = 0x40000a90;
    constexpr std::array offsets{0x09u, 0x0bu, 0x0cu, 0x0du, 0x0fu, 0x23u, 0x29u};
    constexpr std::array tapOffsets{0x00u, 0x19u, 0x1au, 0x02u, 0x01u, 0x20u};
    state.adc = panelAdc;
    state.digital = panelDigital;
    state.tap = load(tapLatch, 1) || load(tapButton, 1);
    state.direct = load(0x40002325, 1);
    state.stereo = stereoOutput();
    state.tempoMs = load(0x40000b74, 2);
    state.amp = load(tone + 8, 1);
    state.effect = load(tone + 0x28, 1);
    state.cabinet = load(tone + 0x27, 1);
    state.gateThreshold = load(tone + 0x10, 1);
    state.gateDecay = load(tone + 0x11, 1);
    state.roomReverb = load(tone + 0x25, 1) != 0;
    state.airRoom = load(tone + 0x26, 1);
    state.advancedAvailable = normalAppReady() && !serviceActive() && !cabinetTuningActive() && !tunerActive() && !midiMenuActive() &&
                              !load(saveMode, 1) && !load(defaultsMenu, 1);
    for (unsigned i = 0; i < state.detents.size(); ++i)
        state.detents[i] = load(0x80021343 + 16 * i + (panelSelectors[i] ^ 15), 1);
    for (unsigned i = 0; i < offsets.size(); ++i)
        state.tone[i] = load(tone + offsets[i], 1);
    for (unsigned i = 0; i < tapOffsets.size(); ++i) {
        const auto value = load(tone + tapOffsets[i], 1);
        state.tapTone[i] = i == 0 || i == 3 || i == 4 ? 255 * bool(value) : value;
    }
    // The Flanger presets store half-range feedback, with opposite directions.
    if (state.effect == 1 || state.effect == 13)
        state.tone[6] = 2 * std::max(0, int(state.tone[6]) - 128);
    if (state.effect == 3 || state.effect == 15)
        state.tone[6] = 2 * std::max(0, 127 - int(state.tone[6]));
    for (unsigned i = 0; i < state.glyphs.size(); ++i) {
        state.glyphs[i] = load(0x40002330 + i, 1) & 0x7f;
        if (load(0x40000b90 + 4 * i) & 0x10000)
            state.glyphs[i] |= 0x80;
    }
    for (unsigned i = 0; i < 11; ++i) {
        const auto mode = load(ledRecords + 10 * i + 1, 1);
        // Clip and MIDI use mode 3 to arm a pulse. Service can force either LED on.
        const bool armed = mode == 3 && (i == 0 || i == 4);
        state.indicators |= unsigned(mode != 0 && !armed) << i;
        if (i == 7 && mode == 2) {
            state.tapOnMs = load(ledRecords + 10 * i + 6, 2);
            state.tapOffMs = load(ledRecords + 10 * i + 4, 2);
        }
    }
    state.tapLedChangedAt = tapLedChangedAt;
    return state;
}

std::uint32_t HeadlessArm::samplePanelRoutine(std::uint32_t address,
                                              std::initializer_list<std::uint32_t> arguments) {
    // The reference samples at the same acquisition boundary as C++. Only
    // the dispatched audio handlers run instruction by instruction on the clock.
    samplingPanel = true;
    try {
        const auto result = call(address, arguments);
        samplingPanel = false;
        return result;
    } catch (...) {
        samplingPanel = false;
        throw;
    }
}

std::uint32_t HeadlessArm::jackPins() const {
    return ((panelDigital & 1u) << 21) | ((panelDigital & 2u) << 24)
           | ((panelDigital & 4u) << 22) | ((panelDigital & 8u) << 19);
}

void HeadlessArm::initializeStartupInputs(bool extendedStartup, bool settledPanel) {
    if (settledPanel) {
        seedDigitalReadings();
        // 0x80009308 fills 16 history cells. Another 16 scans converge even
        // for a full-scale ten-bit input. Drain the rotating ADC reports as
        // at startup so the first live scan does not synthesize a pot edit.
        for (unsigned i = 0; i < 32; ++i) {
            scanPanelAdc();
            while (nextPanelAdc()) {}
        }
    } else {
        for (unsigned index = 0; index < panelAdc.size(); ++index)
            store(adcRecords + index * 0x2c + 8, 8, 2);
    }
    store(sampleIndex, extendedStartup ? 2 : 11, 4);
    const auto repeatLeft = extendedStartup ? 1u : 50u;
    const auto heldButtons = panelDigital & (startupArrowMask | saveButtonMask | tapButtonMask);
    for (unsigned index = 0; index < digitalIds.size(); ++index) {
        const auto record = digitalRecords + index * 4;
        if (heldButtons & digitInputBits[index]) {
            store(record, 1, 1); // Candidate and accepted input are both pressed.
            store(record + 1, repeatLeft, 1);
            store(record + 2, 1, 1);
        }
        store(record + 3, 3, 1);
    }
    store(0x400005ac, 150, 4);
    store(0x400005b0, 50, 4);
    store(0x400022d0, 7, 1); // Enable buttons, selectors and jacks.
    for (const auto flag : {0x400022d1u, 0x400022d3u, 0x400022d4u, 0x400022d5u})
        store(flag, 1, 1);

    constexpr std::uint32_t displayDescriptor = 0x8001b810;
    const auto first = load(displayDescriptor + 1, 1);
    store(0x40000b8c, displayDescriptor, 4);
    store(0x40000b9c, first + load(displayDescriptor, 1) - 1, 4);
    store(0x40000ba0, first, 4);
    store(0x40000bb0, load(displayDescriptor + 4), 4);
    store(0x40002333, 1, 1);
    store(0x40002334, 1, 1);
}

unsigned HeadlessArm::initializeStartupDisplay() {
    // 0x80018124 resets the indicators before the normal display refresh.
    store(appState, 4, 1);
    store(appCallback, load(0x8001ce2c), 4);
    store(appPhase, 1, 4);
    store(0x400023cd, 4, 1);
    store(0x400023e6, 1, 1);
    store(0x400023ee, 4, 1);
    store(0x400023ef, 1, 1);
    resetNormalIndicators();
    setPanelLed(9, 0);
    setPanelLed(10, 0);
    for (unsigned digit = 0; digit < 3; ++digit)
        setPanelCharacter(digit, ' ');
    // The Manual-to-channel display refresh at 0x80018064 also updates Tap
    // before 0x800180f6 checks the cached tempo.
    const auto tap = load(manualMode, 1) ? 0 : refreshPanelTap();
    return tap + finishRecallPanel();
}

unsigned HeadlessArm::resetNormalIndicators() {
    // 0x80018124 resets the panel caches and initial LED modes.
    const bool first = !load(0x400023ef, 1);
    if (first) {
        store(0x40002108, 0, 4);
        store(0x4000210c, 0, 4);
    }
    store(0x40000a54, load(0x40002108), 4);
    store(0x400022aa, 0, 2);
    store(0x400023e7, 0, 1);
    store(0x400023e9, 1, 1);
    store(0x400023ea, 1, 1);
    store(0x400023eb, 0, 1);
    store(0x400023ec, 0, 1);
    store(0x400023ed, 0, 1);
    store(ledRecords + 4, 0, 2);
    store(ledRecords + 6, 150, 2);
    store(ledRecords + 4 * 10 + 4, 50, 2);
    store(ledRecords + 4 * 10 + 6, 50, 2);
    setPanelLed(0, 3);
    setPanelLed(4, 3);
    auto ticks = 6 * unsigned(first);
    ticks += setPanelLed(1, 0);
    ticks += setPanelLed(2, 1);
    ticks += setPanelLed(5, 0);
    return ticks;
}

void HeadlessArm::restoreProjectPanel(const ProjectState& state) {
    panelAdc = state.panelAdc;
    panelSelectors = state.panelSelectors;
    panelDigital = (state.route & 6) | (state.guitarJack << 3);
    store(routingMask, state.route, 1);
    store(settingsCountdown, 1000, 4);
    seedDigitalReadings();
    // Session restore preserves exact positions without replaying cold acquisition.
    for (unsigned channel = 0; channel < panelAdc.size(); ++channel)
        seedPanelAdc(channel);
}

void HeadlessArm::seedPanelAdc(unsigned channel) {
    const auto record = adcRecords + channel * 0x2c;
    const unsigned sample = panelAdc[channel];
    const auto remaining = 1023 - sample;
    const auto up = remaining < 4 ? remaining / 2 : 4;
    const auto down = sample < 8 ? sample / 2 : 8;
    store(record, sample / 4, 1);
    store(record + 2, sample, 2);
    store(record + 4, sample, 2);
    store(record + 6, 16 * sample, 2);
    store(record + 8, sample + up, 2);
    store(record + 10, sample - down, 2);
    for (unsigned index = 0; index < 16; ++index)
        store(record + 12 + 2 * index, sample, 2);
}

void HeadlessArm::selectPanelPot(unsigned channel, unsigned sample, bool forceTap) {
    panelAdc[channel] = sample;
    // Leave special modes on the normal scanner and its own input handlers.
    if (!normalAppReady() || serviceActive() || tunerActive() || cabinetTuningActive() ||
        midiMenuActive() || load(saveMode, 1) || load(defaultsMenu, 1))
        return;

    // Like a menu detent, a wheel edit is already settled. Prime the same
    // descriptor as a picked-up physical knob so even one small step counts.
    // The scanner must not replay old samples after a Tap release.
    constexpr std::array descriptors{3u, 1u, 5u, 7u, 2u, 6u, 8u}; // ADC order in the 0x8001d180 table.
    seedPanelAdc(channel);
    store(activePot, 0x8001d180 + 16 * descriptors[channel], 4);
    store(potTimer, 200, 4);
    dispatchPanelPosition(adcIds[channel], sample / 4, forceTap ? std::optional{true} : std::nullopt);
}

void HeadlessArm::seedDigitalReadings() {
    for (unsigned index = 0; index < 6; ++index) {
        const auto record = digitalRecords + index * 4;
        const auto position = index < 2 ? load(0x80021343 + index * 16 + (panelSelectors[index] ^ 15), 1)
                                        : unsigned((panelDigital & digitInputBits[index]) != 0);
        store(record, position, 1);
        store(record + 2, position, 1);
        store(record + 3, 3, 1);
    }
}

void HeadlessArm::scanPanelAdc() {
    if (cpu) {
        samplePanelRoutine(0x80009308);
        return;
    }
    const auto index = load(sampleIndex);
    for (unsigned channel = 0; channel < panelAdc.size(); ++channel) {
        const auto record = adcRecords + channel * 0x2c;
        const auto sample = panelAdc[channel];
        const auto cell = record + 12 + 2 * index;
        const auto sum = load(record + 6, 2) - load(cell, 2) + sample;
        const auto mean = sum / 16;
        store(cell, sample, 2);
        store(record + 6, sum, 2);
        auto stable = load(record + 4, 2);
        const bool rising = mean >= load(record + 8, 2);
        if (rising || mean <= load(record + 10, 2)) {
            const auto up = rising ? 4u : 8u, down = rising ? 8u : 4u;
            const auto remaining = 1023 - mean;
            store(record + 8, mean + (remaining < up ? remaining / 2 : up), 2);
            store(record + 10, mean - (mean < down ? mean / 2 : down), 2);
            stable = mean;
            store(record + 4, stable, 2);
        }
        store(record + 2, (load(record + 2, 2) + stable) / 2, 2);
    }
    store(sampleIndex, (index + 1) % 16, 4);
}

std::optional<std::array<unsigned, 2>> HeadlessArm::nextPanelAdc() {
    if (cpu) {
        if (samplePanelRoutine(0x80009204, {inputScratch}))
            return std::array{load(inputScratch, 1), load(inputScratch + 1, 1)};
        return std::nullopt;
    }
    auto channel = load(adcCursor);
    for (unsigned count = 0; count < panelAdc.size(); ++count) {
        const auto record = adcRecords + channel * 0x2c;
        const auto position = load(record + 2, 2) / 4;
        if (position != load(record, 1)) {
            store(record, position, 1);
            store(adcCursor, (channel + 1) % panelAdc.size(), 4);
            return std::array{channel, position};
        }
        channel = (channel + 1) % panelAdc.size();
    }
    return std::nullopt;
}

std::array<std::array<unsigned, 3>, 14> HeadlessArm::scanPanelDigital() {
    std::array<std::array<unsigned, 3>, 14> actions{};
    unsigned next = 0;
    if (cpu) {
        samplePanelRoutine(0x8000b4e8);
        for (;;) {
            store(inputScratch, 0, 4);
            samplePanelRoutine(0x8000bcd8, {inputScratch});
            if (const auto id = load(inputScratch)) {
                if (next == actions.size())
                    throw std::runtime_error("Original panel produced more than one event per digital input");
                actions[next++] = {id, load(inputScratch + 8), load(inputScratch + 12)};
            } else {
                return actions;
            }
        }
    }

    for (unsigned index = 0; index < digitalIds.size(); ++index) {
        const auto record = digitalRecords + index * 4;
        const auto sample = index < 2 ? load(0x80021343 + index * 16 + (panelSelectors[index] ^ 15), 1)
                                      : unsigned((panelDigital & digitInputBits[index]) != 0);
        const auto accepted = load(record + 2, 1);
        const auto candidate = load(record, 1);
        const auto stability = load(record + 3, 1);
        const bool button = index >= 6;
        unsigned action = 0;
        if (candidate != sample) {
            store(record, sample, 1);
            store(record + 3, 1, 1);
            if (stability == 3 && sample != accepted)
                action = sample ? press : release;
        } else if (stability < 3) {
            store(record + 3, stability + 1, 1);
            if (stability == 2 && sample != accepted)
                action = sample ? press : release;
        } else if (button && sample && load(0x400022d4, 1)) {
            if (const auto ticks = load(record + 1, 1)) {
                store(record + 1, ticks - 1, 1);
                if (ticks == 1) {
                    store(record + 1, load(0x400005b0), 1);
                    action = repeat;
                }
            }
        }
        if (!action)
            continue;
        store(record + 2, sample, 1);
        if (button && action == press && load(0x400022d4, 1))
            store(record + 1, load(0x400005ac), 1);
        const auto kind = button ? 1u : index >= 2 ? 4u : 2u;
        if (load(0x400022d0, 1) & kind)
            actions[next++] = {digitalIds[index], button ? action : index < 2 ? 2u : sample ? 1u : 3u, sample};
    }
    return actions;
}

void HeadlessArm::selectPanelDetent(unsigned selector, unsigned raw, bool tap) {
    const auto position = load(0x80021343 + 16 * selector + (raw ^ 15), 1);
    const auto record = digitalRecords + 4 * selector;
    // A menu commits a settled detent. The periodic scanner will see the
    // same physical position and will not apply it again in the other bank.
    panelSelectors[selector] = raw;
    store(record, position, 1);
    store(record + 2, position, 1);
    store(record + 3, 3, 1);
    const auto id = digitalIds[selector];
    if (serviceActive())
        serviceInput(id, 3, 2, position);
    else
        dispatchPanelPosition(id, position, tap);
}

void HeadlessArm::dispatchPanelPosition(unsigned id, unsigned position, std::optional<bool> tapOverride) {
    if (cabinetTuningActive())
        return;
    if (tunerActive()) {
        if (id == 5 || id == 0x0e)
            tunerInput(id, 1, 2, position);
        return;
    }
    if (load(defaultsMenu, 1) || midiMenuActive())
        return;
    if (load(saveMode, 1)) {
        if (cpu)
            originalSaveInput(id, (id == 9 || id == 0x11) ? 3 : 1, 2, position);
        else
            changeSaveMode(false);
        return;
    }
    const bool tap = load(tapLatch, 1) || load(tapButton, 1);
    const bool save = !load(0x400023ea, 1) && (load(saveLatch, 1) || load(saveButton, 1));
    if (tap)
        store(solitaryPress, 0, 1);
    panelControl(id, position, tapOverride.value_or(tap), save);
    refreshScheduledPanel(true);
}

void HeadlessArm::pollPanel() {
    const bool wasSaving = load(saveMode, 1) != 0;
    const bool wasCabinetTuning = cabinetTuningActive();
    const bool wasService = serviceActive();
    scanPanelAdc();
    const auto actions = scanPanelDigital();
    auto digital = actions.begin();
    const auto hasDigitalEvent = [&] { return digital != actions.end() && (*digital)[0]; };
    auto adc = nextPanelAdc();
    // The normal input poll rotates across ADC, digital, FBV and MIDI. The
    // latter two are supplied independently of this physical panel scan.
    auto producer = load(producerCursor);
    while (adc || hasDigitalEvent()) {
        const auto current = producer;
        producer = (producer + 1) % 4;
        if (current == 0 && adc) {
            const auto [input, position] = *adc;
            if (serviceActive())
                serviceInput(input < adcIds.size() ? adcIds[input] : 1, 1, 2, position);
            else if (input < adcIds.size())
                dispatchPanelPosition(adcIds[input], position);
            adc = nextPanelAdc();
        } else if (current == 1 && hasDigitalEvent()) {
            const auto [id, action, position] = *digital++;
            if (serviceActive()) {
                const auto source = id == 9 || id == 0x11 ? 3 : id >= 6 && id <= 0x0c ? 5 : 2;
                serviceInput(id, source, action, position);
            } else if (cabinetTuningActive())
                cabinetTuningInput(id, action);
            else if (midiMenuActive() && id != 9 && id != 0x11)
                midiMenuInput(id, 2, action);
            else if (tunerActive() && id != 9 && id != 0x11)
                tunerInput(id, id >= 6 && id <= 0x0c ? 5 : 2, action);
            else if (id == 9 || id == 0x11)
                dispatchPanelPosition(id, position);
            else if (id == tapId || id == saveId || id == manualId || id == previousId || id == nextId ||
                     id == tunerId || id == midiId || id == gateId)
                panelButton(id, action);
        }
    }
    store(producerCursor, producer, 4);
    if (wasService) {
        if (serviceActive())
            serviceInput(0x16, 7, 8);
        return;
    }
    if (wasCabinetTuning)
        return;
    if (midiMenuActive()) {
        midiMenuInput(0x16, 7, 8);
        pollPanelOverlay();
        return;
    }
    if (tunerActive()) {
        pollPanelOverlay();
        tunerInput(0x16, 7, 8);
        return;
    }

    if (cpu) {
        samplePanelRoutine(0x80015c10);
    } else if (const auto remaining = load(potTimer)) {
        store(potTimer, remaining - 1, 4);
        if (remaining == 1)
            store(activePot, 0, 4);
    }
    if (const auto remaining = load(overlayTimer)) {
        store(overlayTimer, remaining - 1, 4);
        if (remaining == 1)
            panelButtonEvent(1, 0);
    }
    if (wasSaving && load(saveMode, 1)) {
        if (cpu) {
            originalSaveInput(0x16, 0, 0);
        } else {
            const auto elapsed = load(0x40002184) + 1;
            store(0x40002184, elapsed, 4);
            if (elapsed == 500)
                changeSaveMode(false);
        }
    }
    auto countdown = load(routingCountdown, 1);
    if (!countdown) {
        const auto mask = cpu ? samplePanelRoutine(0x80018914)
                              : (load(digitalRecords + 22, 1) | (load(digitalRecords + 14, 1) << 1)
                                 | (load(digitalRecords + 10, 1) << 2)
                                 | ((load(adcRecords + 7 * 0x2c + 2, 2) >= 512) << 3));
        if (mask != load(routingMask, 1)) {
            store(routingMask, mask, 1);
            panelAudioRouting(mask);
        }
        countdown = 3;
    }
    store(routingCountdown, countdown - 1, 1);
    if (!wasSaving && !load(saveMode, 1) && !load(defaultsMenu, 1)) {
        periodicRotary();
        serviceMidiSettings();
    }
}

void HeadlessArm::panelButton(unsigned id, unsigned action) {
    if (load(defaultsMenu, 1)) {
        defaultsButton(id, action);
        return;
    }
    if (load(saveMode, 1)) {
        if (cpu) {
            originalSaveInput(id, 2, action);
            if (id == saveId && action == press) {
                drainApplicationQueue();
                refreshScheduledPanel();
            }
        } else if (id == saveId && action == press) {
            saveChannel();
        } else if (id == previousId || id == nextId) {
            store(0x40002184, 0, 4);
            const auto record = id == previousId ? 0x40002402u : 0x40002404u;
            if (action == press || action == release) {
                const bool step = action == release && load(record, 1) && !load(record + 1, 1);
                store(record, action == press, 1);
                store(record + 1, 0, 1);
                const auto opposite = id == previousId ? 0x40002404u : 0x40002402u;
                if (action == press && load(opposite, 1)) {
                    store(opposite, 0, 1);
                    store(record, 0, 1);
                    selectSaveDestination(0);
                }
                if (!step)
                    return;
            } else if (!load(record, 1)) {
                return;
            } else {
                store(record + 1, 1, 1);
            }
            selectSaveDestination((load(saveDestination) + (id == nextId ? 1 : programCount - 1)) % programCount);
        } else if (id == manualId || id == tapId || id == midiId) {
            changeSaveMode(false);
        }
        return;
    }
    if (cpu) {
        samplePanelRoutine(0x80015484, {id, action});
        // A second button edge in the same scan can follow the Save press.
        // The MIDI output service owns the queued dump until the scan ends.
        while (!midiDumpActive() && samplePanelRoutine(0x80009f6c, {inputScratch}))
            panelButtonEvent(load(inputScratch, 1), load(inputScratch + 4));
        return;
    }
    const auto record = id == tapId ? tapButton : id == saveId ? saveButton : id == manualId ? manualButton
                                    : id == tunerId ? 0x400020e8u
                                    : id == previousId ? 0x400020b8u : id == midiId ? 0x400020c8u
                                    : id == gateId ? 0x400020d0u : 0x400020f0u;
    const bool arrow = id == previousId || id == nextId;
    const auto arrowEvent = id == previousId ? 4 : 7;
    const bool wasTapLatched = load(tapLatch, 1) != 0;
    const auto emit = [this](unsigned event, unsigned value = 0) {
        advanceApplicationQueue(false); // Panel sampling pops directly with 0x80009f6c.
        panelButtonEvent(event, value);
    };
    if (action == press) {
        store(record, 1, 1);
        store(record + 1, 0, 1);
        if (!arrow)
            store(record + 4, (timer1 + static_cast<std::uint32_t>((cycle - clockOrigin) / 12'000)) / 4, 4);
        const auto pressed = load(pressedButtons);
        store(solitaryPress, !pressed, 1);
        store(pressedButtons, pressed + 1, 4);
        store(tapLatch, 0, 1);
        if (id == midiId) {
            emit(0x1a);
        } else if (id == gateId) {
            emit(0x99);
        } else if (id == tapId) {
            if (load(manualButton, 1))
                store(tapLatch, 1, 1);
            else if (!pressed)
                emit(0x94);
        } else if (id == saveId && load(saveLatch, 1)) {
            store(saveLatch, 0, 1);
            emit(8);
            store(solitaryPress, 0, 1);
        } else if ((id == saveId && load(manualButton, 1)) || (id == manualId && load(saveButton, 1))) {
            emit(0x19);
        } else if (arrow && load(id == previousId ? 0x400020f0u : 0x400020b8u, 1)) {
            emit(0x29);
        }
    } else if (action == repeat) {
        if (arrow && load(solitaryPress, 1))
            emit(arrowEvent);
        if (id == saveId && load(solitaryPress, 1) && !load(record + 1, 1) && !load(saveLatch, 1)) {
            store(saveLatch, 1, 1);
            emit(8, 1);
            store(solitaryPress, 0, 1);
        }
        store(record + 1, 1, 1);
    } else if (load(record, 1)) {
        store(record, 0, 1);
        if (const auto pressed = load(pressedButtons))
            store(pressedButtons, pressed - 1, 4);
        if (load(solitaryPress, 1) && !load(record + 1, 1)) {
            if (id == tapId)
                emit(0x93, load(record + 4));
            else if (id != midiId && id != gateId)
                emit(arrow ? arrowEvent : id == saveId ? 0x1b : id == tunerId ? 0x1c : 0x2d);
        }
        store(solitaryPress, 0, 1);
    }
    if (wasTapLatched != bool(load(tapLatch, 1)))
        emit(1, load(tapLatch, 1));
}

void HeadlessArm::selectSaveDestination(unsigned slot) {
    store(saveDestination, slot, 4);
    store(0x40002180, slot, 4);
    setPanelCharacter(1, '1' + slot / 4);
    setPanelCharacter(2, 'A' + slot % 4);
}

void HeadlessArm::originalSaveInput(unsigned id, unsigned source, unsigned action, unsigned value) {
    originalModalInput(0x800187a0, id, source, action, value);
}

bool HeadlessArm::tunerActive() {
    return load(tunerFlag, 1) != 0;
}

void HeadlessArm::enterTuner() {
    if (cpu) {
        call(0x80014250, {8});
        call(0x80019db0, {});
        return;
    }
    const auto stack = load(0x400020a4);
    store(0x400023cb + stack, load(0x400023ca, 1), 1);
    store(0x400020a4, stack + 1, 4);
    store(0x400023ca, 8, 1);
    store(tunerFlag, 1, 1);
    setPanelLed(5, 0);
    setPanelLed(1, 0);
    setPanelLed(8, 1);
    clockedXWrite(548, 0xb, 0x020000);
    advance(cycle + 151);
    clockedGainFade();
    clockedDspUpload(3, 180'540);
    clockedFeatureWrite(312, 1);
    clockedTunerPitch(load(tunerPitch), 320);
    clockedTunerVolume(load(tunerVolume, 1), 314);
    showTunerReference(load(tunerPitch), true);
    advance(cycle + 1'351);
}

void HeadlessArm::tunerInput(unsigned id, unsigned source, unsigned action, unsigned value) {
    if (cpu) {
        store(inputScratch, id, 4);
        store(inputScratch + 4, source, 4);
        store(inputScratch + 8, action, 4);
        store(inputScratch + 12, value, 4);
        call(0x80019e40, {inputScratch});
        if (!tunerActive()) {
            // The mode-1 upload and tone restore exceed two million
            // instructions when the original ARM waits are unbatched.
            call(0x800181f4, {}, 4'000'000);
            refreshScheduledPanel();
        }
        return;
    }
    if (id == 5) {
        clockedTunerVolume(value, 180);
        reportPanelCc(17, value);
        advance(cycle + 221);
    } else if (id == 0x0e) {
        const auto pitch = 436 + value / 28;
        if (pitch != load(tunerPitch)) {
            clockedTunerPitch(pitch, 200 + divisionTicks(value, 28));
            showTunerReference(pitch, false);
            advance(cycle + 1'368);
        } else {
            advance(cycle + 47 + divisionTicks(value, 28));
        }
    } else if (id == 0x16) {
        auto remaining = load(tunerRefresh);
        if (!remaining) {
            clockedTunerDisplay();
            remaining = 10;
        }
        store(tunerRefresh, remaining - 1, 4);
    } else if (action == press || (source == 4 && (action == 1 || action == 3))) {
        leaveTuner(std::nullopt);
    }
}

void HeadlessArm::showTunerReference(unsigned frequency, bool entering) {
    store(displayTimeLeft, entering ? 1000 : 400, 4);
    setVisiblePanelCharacter(0, '0' + frequency / 100);
    setVisiblePanelCharacter(1, '0' + (frequency / 10) % 10);
    setVisiblePanelCharacter(2, '0' + frequency % 10);
    store(tunerReferenceDisplay, 15, 4);
}

void HeadlessArm::pollPanelOverlay() {
    // The foreground display worker at 0x8000e3fc advances once per 20 ms.
    // On expiration it copies the underlying note into the three visible digits.
    const auto tick = (timer1 / 4 + static_cast<std::uint32_t>((cycle - clockOrigin) / 48'000)) / 20;
    if (tick == load(displayTick))
        return;
    store(displayTick, tick, 4);
    const auto left = load(displayTimeLeft);
    if (!left)
        return;
    if (left > 20) {
        store(displayTimeLeft, left - 20, 4);
    } else if (cpu) {
        samplePanelRoutine(0x8000de48, {displayBase});
    } else {
        for (unsigned digit = 0; digit < 3; ++digit)
            setVisiblePanelCharacter(digit, load(displayBase + digit, 1));
    }
}

void HeadlessArm::leaveTuner(std::optional<unsigned> program) {
    if (cpu) {
        store(0x40000ea5, program.value(), 1);
        tunerInput(0x0a, 6, 10);
        drainApplicationQueue();
        refreshScheduledPanel();
        return;
    }
    store(tunerFlag, 0, 1);
    const auto flashTicks = persistPanelSettings(true);
    setPanelLed(8, 0);
    setPanelLed(9, 0);
    setPanelLed(10, 0);
    const auto stack = load(0x400020a4) - 1;
    store(0x400020a4, stack, 4);
    store(0x400023ca, load(0x400023cb + stack, 1), 1);
    store(0x400023e6, 1, 1);
    store(0x400023f0, 0, 1);
    store(0x400023f1, 0, 1);
    for (auto address = pressedButtons + 4; address <= 0x400020f0; address += 8) {
        store(address, 0, 2);
        store(address + 4, 0, 4);
    }
    store(pressedButtons, 0, 4);
    store(tapLatch, 0, 1);
    store(saveLatch, 0, 1);
    store(solitaryPress, 0, 1);
    store(displayTimeLeft, 0, 4);
    store(0x400009d4, 0, 4);
    setPanelCharacter(0, ' ');
    setPanelLed(5, load(preset + 6, 1) != 0);
    setPanelLed(1, !load(manualMode, 1) && load(0x40000a79, 1));
    restoreChannelDisplay();
    const bool recallsProgram = program && *program && *program <= programCount;
    constexpr std::uint32_t queueWriteCursor = 0x40000354;
    const auto enqueueTicks = recallsProgram && load(queueWriteCursor) == 15 ? 3 : 0;
    // 0x80019d04 enqueues event 0x28 for values 1–36 before popping Tuner.
    // The normal initializer at 0x800181f4 reapplies the MIDI setting through
    // 0x8001349c, whose fixed-channel branch costs seven more instructions.
    const auto midiChannel = load(storedMidiChannel, 1);
    setNativeMidiChannel(midiChannel);
    const auto resumeTicks = (recallsProgram ? 181'372 : program ? 181'339 : 181'323)
                           + 7 * (midiChannel != 0) + enqueueTicks;
    restoreAfterTuner(resumeTicks + flashTicks);
    if (recallsProgram) {
        // 0x8001832c drains the queued event after initialization. The producer
        // already paid its cursor wrap before reset. The tail ends with 0x80017fd0.
        const bool leavingManual = load(manualMode, 1);
        recallNativePreset(*program, 1400 + 375 * leavingManual, 298 + 198 * leavingManual,
                           advanceApplicationQueue(true) - enqueueTicks);
    } else if (program) {
        refreshScheduledPanel();
    }
}

void HeadlessArm::originalModalInput(std::uint32_t handler, unsigned id, unsigned source, unsigned action,
                                    unsigned value) {
    store(inputScratch, id, 4);
    store(inputScratch + 4, source, 4);
    store(inputScratch + 8, action, 4);
    store(inputScratch + 12, value, 4);
    samplePanelRoutine(handler, {inputScratch});
}

bool HeadlessArm::cabinetTuningActive() {
    return !normalReached && load(appState, 1) == cabinetTuningState;
}

void HeadlessArm::initializeCabinetTuning() {
    store(appState, cabinetTuningState, 1);
    store(appCallback, load(0x8001ce24), 4);
    store(appPhase, 1, 4);
    store(0x400023cd, cabinetTuningState, 1);
    store(cabinetInitialized, 1, 1);
    const auto choice = std::ranges::find(cabinetFlashChoices, load(cabinetChoice, 1));
    store(cabinetPreview, choice == cabinetFlashChoices.end() ? 2 : choice - cabinetFlashChoices.begin(), 4);
    setPanelLed(6, 2);
    refreshCabinetTuning();
}

void HeadlessArm::refreshCabinetTuning() {
    setPanelCharacter(0, 'C');
    setPanelCharacter(1, '-');
    setPanelCharacter(2, 'a' + load(cabinetPreview));
}

void HeadlessArm::cabinetTuningInput(unsigned id, unsigned action) {
    if ((action != press && action != release) || (id != previousId && id != nextId && id != saveId && id != tapId))
        return;
    constexpr auto handler = 0x8000ab88u;
    const bool save = action == press && id == saveId && load(cabinetSave, 1);
    const bool leave = save || (action == press && id == tapId);
    if (cpu) {
        if (leave) {
            store(inputScratch, id, 4);
            store(inputScratch + 4, 2, 4);
            store(inputScratch + 8, action, 4);
            store(inputScratch + 12, 0, 4);
            call(handler, {inputScratch});
            resumeNormalStartup();
        } else {
            originalModalInput(handler, id, 2, action, 0);
        }
        return;
    }

    if (leave) {
        // The exit of 0x8000ab88 switches the application, extinguishes
        // LED 6 and clears the display before the next normal callback.
        auto ticks = 614u;
        if (save) {
            const auto preview = load(cabinetPreview);
            const auto choice = cabinetFlashChoices[preview];
            const bool changed = choice != load(cabinetChoice, 1);
            if (changed) {
                store(cabinetChoice, choice, 1);
                store(0x40002320, 1, 1);
            }
            // Save adds the choice branch and 0x80011410. Encoding the
            // Manual flag in a changed settings record takes one extra tick.
            ticks += 36 + 2 * preview - (preview == 3) + 5 * changed +
                     persistPanelSettings(true) + (changed && load(manualMode, 1));
        }
        store(cabinetInitialized, 0, 1);
        store(appState, 4, 1);
        setPanelLed(6, 0);
        advance(cycle + ticks);
        resumeNormalStartup();
    } else if (id == saveId) {
        if (action == release)
            store(cabinetSave, 1, 1);
    } else if (id == previousId || id == nextId) {
        const auto key = id == previousId ? cabinetPrevious : cabinetNext;
        const auto opposite = id == previousId ? cabinetNext : cabinetPrevious;
        const auto old = load(cabinetPreview);
        auto preview = old;
        if (action == press) {
            if (load(opposite, 1)) {
                preview = 2;
                store(opposite, 0, 1);
                store(key, 0, 1);
            } else {
                store(key, 1, 1);
            }
        } else {
            if (load(key, 1))
                preview = id == previousId ? (old ? old - 1 : 0) : std::min(old + 1, 3u);
            store(key, 0, 1);
        }
        if (preview != old) {
            store(cabinetPreview, preview, 4);
            refreshCabinetTuning();
        }
    }
}

bool HeadlessArm::midiMenuActive() {
    const auto mode = load(appState, 1);
    return mode == channelMenuState || mode == dumpMenuState;
}

void HeadlessArm::enterMidiMenu(bool dump) {
    const auto state = dump ? dumpMenuState : channelMenuState;
    if (cpu) {
        samplePanelRoutine(0x80014250, {state});
        samplePanelRoutine(0x8001826c);
        return;
    }
    const auto depth = load(appDepth);
    store(appStack + depth, load(appState, 1), 1);
    store(appDepth, depth + 1, 4);
    store(appState, state, 1);
    store(appCallback, dump ? 0x80012529 : 0x800123b5, 4);
    store(appPhase, 0, 4);
    store(0x400023f1, 1, 1);
    setPanelLed(7, 0);
}

void HeadlessArm::midiMenuInput(unsigned id, unsigned source, unsigned action) {
    const bool dump = load(appState, 1) == dumpMenuState;
    const auto oldChannel = load(storedMidiChannel, 1);
    if (cpu) {
        originalModalInput(dump ? 0x80012528 : 0x800123b4, id, source, action, 0);
        if (!midiMenuActive()) {
            finishMidiMenu();
            if (dump && id == saveId && action == press) {
                // The output service dispatches the event once staging is free.
                constexpr std::uint32_t queue = 0x4000034c;
                if (load(queue)) {
                    menuDumpRequest = load(queue + 12 + 8 * load(queue + 4), 1);
                    if (menuDumpRequest != 0x9d && menuDumpRequest != 0x9e)
                        throw std::runtime_error("Unexpected MIDI dump menu event");
                    pendingDump = PendingDump{menuDumpRequest == 0x9d ? DumpKind::Bank : DumpKind::Current, 0, true};
                }
            } else if (load(0x4000034c)) {
                samplePanelRoutine(0x8001832c, {0});
            }
            midiSettingsPending |= load(storedMidiChannel, 1) != oldChannel;
        }
        return;
    }

    const bool arrow = id == previousId || id == nextId;
    if (dump) {
        if (!load(dumpMenuReady, 1)) {
            store(dumpMenuReady, 1, 1);
            store(dumpScope, 0, 1);
            store(displayedDumpScope, 1, 4);
            setPanelLed(3, 1);
            store(saveLed + 4, 300, 2);
            store(saveLed + 6, 600, 2);
            setPanelLed(6, 2);
        }
        if (arrow && action == press)
            store(dumpScope, !load(dumpScope, 1), 1);
        const auto scope = load(dumpScope, 1);
        if (scope != load(displayedDumpScope)) {
            store(displayedDumpScope, scope, 4);
            const std::string_view label = scope ? " 1 " : "ALL";
            for (unsigned digit = 0; digit < 3; ++digit)
                setPanelCharacter(digit, label[digit]);
        }
        if (action == press && (id == midiId || id == saveId)) {
            store(dumpMenuReady, 0, 1);
            setPanelLed(6, 0);
            if (id == midiId)
                setPanelLed(3, 0);
            finishMidiMenu();
            if (id == saveId) {
                menuDumpRequest = scope ? 0x9e : 0x9d;
                advanceApplicationQueue();
                pendingDump = PendingDump{scope ? DumpKind::Current : DumpKind::Bank, 0, true};
            }
        }
        return;
    }

    if (!load(channelMenuReady, 1)) {
        store(channelMenuReady, 1, 1);
        store(prevMidiArrow, 0, 2);
        store(nextMidiArrow, 0, 2);
        store(channelPreview, oldChannel, 1);
        store(displayedChannel, 17, 1);
        setPanelLed(3, 1);
    }
    auto preview = load(channelPreview, 1);
    if (arrow) {
        const auto button = id == previousId ? prevMidiArrow : nextMidiArrow;
        const auto opposite = id == previousId ? nextMidiArrow : prevMidiArrow;
        bool step = false;
        if (action == press) {
            store(button, 1, 2);
            if (load(opposite, 1)) {
                store(opposite, 0, 1);
                store(button, 0, 1);
                preview = 0;
            }
        } else if (action == repeat && load(button, 1)) {
            store(button + 1, 1, 1);
            step = true;
        } else if (action == release) {
            step = load(button, 1) && !load(button + 1, 1);
            store(button, 0, 2);
        }
        if (step)
            preview = (preview + (id == previousId ? 16 : 1)) % 17;
        store(channelPreview, preview, 1);
    }
    if (preview != load(displayedChannel, 1)) {
        store(displayedChannel, preview, 1);
        setPanelCharacter(0, preview ? 'C' : 'A');
        setPanelCharacter(1, preview >= 10 ? '1' : preview ? 'h' : 'L');
        setPanelCharacter(2, preview ? '0' + preview % 10 : 'L');
    }
    if (action != press)
        return;
    if (id == saveId) {
        store(channelMenuReady, 0, 1);
        setPanelLed(3, 0);
        store(appState, dumpMenuState, 1);
        store(appCallback, 0x80012529, 4);
        store(appPhase, 0, 4);
    } else if (id == tapId || id == midiId) {
        store(channelMenuReady, 0, 1);
        setPanelLed(3, 0);
        finishMidiMenu();
        if (id == midiId) {
            advanceApplicationQueue();
            if (preview != oldChannel) {
                store(storedMidiChannel, preview, 1);
                store(0x40002320, 1, 1);
                midiSettingsPending = true;
            }
            const auto wireChannel = preview ? preview - 1 : 0;
            store(0x400023b3, wireChannel, 1);
            store(0x400023b4, !preview, 1);
            if (!load(0x400023b0, 1)) {
                store(0x400023b1, wireChannel, 1);
                store(0x400023b5, !preview, 1);
            }
        }
    }
}

void HeadlessArm::finishMidiMenu() {
    if (cpu) {
        samplePanelRoutine(0x800181f4);
        return;
    }
    const auto depth = load(appDepth) - 1;
    store(appDepth, depth, 4);
    store(appState, load(appStack + depth, 1), 1);
    store(appCallback, 0x80018479, 4);
    store(appPhase, 0, 4);
    store(0x400023f1, 0, 1);
    store(0x400023f0, 0, 1);
    for (auto address = pressedButtons + 4; address <= 0x400020f0; address += 8) {
        store(address, 0, 2);
        store(address + 4, 0, 4);
    }
    store(pressedButtons, 0, 4);
    store(solitaryPress, 0, 1);
    resetPanelRecall();
    refreshPanelTap();
    restoreChannelDisplay();
    store(0x400023eb, load(manualMode, 1) ? 0 : load(channel, 1), 1);
}

void HeadlessArm::serviceMidiSettings() {
    const auto countdown = load(settingsCountdown);
    if (!countdown && midiSettingsPending) {
        midiSettingsPending = false;
        if (cpu) {
            samplePanelRoutine(0x80018968);
            if (!samplePanelRoutine(0x80009f6c, {inputScratch}) || load(inputScratch, 1) != 0x30)
                throw std::runtime_error("Expected the periodic global settings event");
            call(0x800120b8, {});
        } else {
            store(settingsCountdown, 999, 4);
            advanceApplicationQueue(false);
            advance(cycle + persistPanelSettings(true));
        }
    } else {
        store(settingsCountdown, countdown ? countdown - 1 : 999, 4);
    }
}

void HeadlessArm::enterDefaultsMenu() {
    if (cpu) {
        samplePanelRoutine(0x80014250, {3});
        originalModalInput(0x8000af10, 0, 0, 0, 0);
        return;
    }
    store(defaultsMenu, 1, 1);
    store(defaultsChoice, 0, 1);
    store(defaultsDisplay, 0, 4);
    for (const auto led : {2u, 6u}) {
        const auto address = 0x400009d8 + 10 * led;
        store(address + 4, 600, 2);
        store(address + 6, 300, 2);
        setPanelLed(led, 2);
    }
    setPanelCharacter(1, 'A');
    setPanelCharacter(2, ' ');
}

void HeadlessArm::defaultsButton(unsigned id, unsigned action) {
    if (action == release && (id == saveId || id == manualId)) {
        const auto record = id == saveId ? saveButton : manualButton;
        if (load(record, 1)) {
            store(record, 0, 1);
            store(pressedButtons, load(pressedButtons) - 1, 4);
        }
    }
    if (cpu) {
        originalModalInput(0x8000af10, id, 2, action, 0);
        if (!load(defaultsMenu, 1)) {
            drainApplicationQueue();
            restoreChannelDisplay();
        }
        return;
    }
    if (action != press)
        return;
    const auto effect = load(defaultsChoice, 1) != 0;
    if (id == previousId || id == nextId) {
        store(defaultsChoice, !effect, 1);
        store(defaultsDisplay, !effect, 4);
        setPanelCharacter(1, effect ? 'A' : 'E');
    } else if (id == saveId || id == manualId) {
        store(defaultsMenu, 0, 1);
        setPanelLed(6, 0);
        setPanelLed(2, 0);
        if (id == saveId)
            saveModelDefaults(effect, advanceApplicationQueue() / 2);
        restoreChannelDisplay();
    }
}

void HeadlessArm::restoreChannelDisplay() {
    const auto slot = load(channel, 1);
    const bool manual = load(manualMode, 1) != 0;
    setPanelCharacter(1, manual ? ' ' : '1' + slot / 4);
    setPanelCharacter(2, manual ? ' ' : 'A' + slot % 4);
}

void HeadlessArm::changeSaveMode(bool enabled) {
    if (cpu) {
        if (enabled) {
            samplePanelRoutine(0x80014250, {5});
            originalSaveInput(0, 0, 0);
        } else {
            originalSaveInput(tapId, 2, press);
            refreshScheduledPanel();
        }
        return;
    }
    if (enabled) {
        store(saveMode, 1, 1);
        store(0x40002402, 0, 2);
        store(0x40002404, 0, 2);
        store(0x40002184, 0, 4);
        store(0x40002188, 500, 4);
        store(0x400009d8 + 6 * 10 + 4, 500, 2);
        store(0x400009d8 + 6 * 10 + 6, 500, 2);
        setPanelLed(6, 2);
        selectSaveDestination(load(channel, 1));
    } else {
        store(saveMode, 0, 1);
        setPanelLed(6, 0);
        restoreChannelDisplay();
    }
}

void HeadlessArm::panelButtonEvent(unsigned event, unsigned value) {
    switch (event) {
    case 1:
    case 8:
        if (cpu) {
            samplePanelRoutine(event == 1 ? 0x80015e2c : 0x80016280, {value});
        } else if (!value) {
            setPanelCharacter(0, ' ');
            if (event == 1) {
                store(overlayTimer, 0, 4);
            } else {
                setPanelLed(9, 0);
                setPanelLed(10, 0);
                setPanelLed(7, 2);
            }
        }
        break;
    case 0x94:
        if (cpu) {
            samplePanelRoutine(0x800173f4, {0});
        } else {
            store(0x40002396, 0x7f01, 2);
            store(0x4000233f, (load(0x4000233f, 1) + 1) & 0xff, 1);
        }
        break;
    case 0x99:
        if (cpu)
            call(0x800173ac, {});
        else
            nativeGateControl(22, load(preset + 6, 1) ? 0 : 127, true);
        refreshScheduledPanel();
        break;
    case 0x93:
        if (cpu) {
            call(0x80017328, {value});
        } else {
            const auto timestamp = value & 0xffff;
            const auto elapsed = timestamp - load(lastTap);
            store(lastTap, timestamp, 4);
            if (elapsed < 3500) {
                const bool firstEdit = markPresetEdited();
                const auto tail = clockedTapInterval(std::clamp(elapsed, 50u, 3150u),
                                                     21 + (elapsed < 50) + 28 * firstEdit);
                advance(cycle + tail - 145);
            } else {
                advance(cycle + 21);
            }
        }
        refreshScheduledPanel();
        break;
    case 4:
    case 7:
        if (cpu) {
            call(event == 7 ? 0x800160e0 : 0x80016048, {0});
            refreshScheduledPanel();
            break;
        }
        panelProgram(load(manualMode, 1) ? load(channel, 1) + 1
                     : (load(channel, 1) + (event == 7 ? 1 : programCount - 1)) % programCount + 1, true, event == 7 ? 1 : -1);
        break;
    case 0x29:
        panelProgram(1, true);
        break;
    case 0x19:
        enterDefaultsMenu();
        break;
    case 0x1a:
        enterMidiMenu();
        break;
    case 0x1b:
        changeSaveMode(true);
        break;
    case 0x1c:
        enterTuner();
        break;
    case 0x2d:
        enterManual(true);
        break;
    default:
        throw std::runtime_error("Unexpected application event from a panel button");
    }
}

} // namespace pod
