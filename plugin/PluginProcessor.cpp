#include "PluginProcessor.h"
#include "Firmware.h"
#include "FirmwarePreferences.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace pod {
namespace {

constexpr auto minInputGainDb = -24.0f;
constexpr auto maxInputGainDb = 24.0f;
constexpr auto minOutputLevelDb = -60.0f;
constexpr auto maxOutputLevelDb = 12.0f;
constexpr std::array<std::uint8_t, 4> editorSignature{'G', 'A', 'I', 8};
constexpr auto gainStateSize = editorSignature.size() + sizeof(float);
constexpr auto editorStateSize = gainStateSize + sizeof(float) + 1;
constexpr auto powerStateSize = editorStateSize + 1;
constexpr auto bufferStateSize = powerStateSize + 1;
constexpr auto engineStateSize = bufferStateSize + 1;
constexpr auto processingStateSize = engineStateSize + 1;
constexpr auto oversamplingStateSize = processingStateSize + 1;
constexpr auto hardwarePanelKey = "hardwarePanel";

std::mutex preferencesGate;

juce::File preferredFirmware() {
    std::scoped_lock lock(preferencesGate);
    const juce::PropertiesFile settings(firmwareSettingsFile(), {});
    auto path = settings.getValue(firmwarePathKey);
    if (path.isEmpty()) {
        const juce::PropertiesFile previousSettings(previousFirmwareSettingsFile(), {});
        path = previousSettings.getValue(firmwarePathKey);
    }
    return juce::File::isAbsolutePath(path) ? juce::File(path) : juce::File{};
}

void rememberFirmware(const juce::File& file) {
    std::scoped_lock lock(preferencesGate);
    juce::PropertiesFile settings(firmwareSettingsFile(), {});
    settings.setValue(firmwarePathKey, file.getFullPathName());
    settings.saveIfNeeded();
}

} // namespace

const juce::String PluginProcessor::getName() const { return JucePlugin_Name; }

PluginProcessor::InterfaceSettings PluginProcessor::interfaceSettings() {
    std::scoped_lock lock(preferencesGate);
    const juce::PropertiesFile file(firmwareSettingsFile(), {});
    InterfaceSettings result;
    result.blinkCompact = file.getBoolValue("blinkCompact", true);
    result.blinkHardware = file.getBoolValue("blinkHardware", true);
    const auto step = [&](const char* key, int fallback) {
        const auto value = file.getIntValue(key, fallback);
        return value >= 1 && value <= 1000 ? value : fallback;
    };
    result.wheel = step("wheelHundredths", result.wheel);
    result.fine = step("fineHundredths", result.fine);
    return result;
}

bool PluginProcessor::saveInterfaceSettings(const InterfaceSettings& values) {
    std::scoped_lock lock(preferencesGate);
    juce::PropertiesFile file(firmwareSettingsFile(), {});
    file.setValue("blinkCompact", values.blinkCompact);
    file.setValue("blinkHardware", values.blinkHardware);
    file.setValue("wheelHundredths", values.wheel);
    file.setValue("fineHundredths", values.fine);
    return file.saveIfNeeded();
}

bool PluginProcessor::prefersHardwarePanel() {
    std::scoped_lock lock(preferencesGate);
    const juce::PropertiesFile settings(firmwareSettingsFile(), {});
    return settings.getBoolValue(hardwarePanelKey, false);
}

void PluginProcessor::rememberHardwarePanel(bool enabled) {
    std::scoped_lock lock(preferencesGate);
    juce::PropertiesFile settings(firmwareSettingsFile(), {});
    settings.setValue(hardwarePanelKey, enabled);
    settings.saveIfNeeded();
}

PluginProcessor::PluginProcessor(DspEngine engine)
    : AudioProcessor(BusesProperties().withInput("Guitar", juce::AudioChannelSet::mono(), true)
                                      .withOutput("POD", juce::AudioChannelSet::stereo(), true)),
      selectedEngine(engine) {
    auto parameter = std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{"inputGain", 1}, "Input Gain",
        juce::NormalisableRange<float>{minInputGainDb, maxInputGainDb, 0.1f}, 0.0f,
        juce::AudioParameterFloatAttributes{}.withLabel("dB").withAutomatable(false));
    inputGain = parameter.get();
    addParameter(parameter.release());
    parameter = std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{"outputLevel", 1}, "Output Level",
        juce::NormalisableRange<float>{minOutputLevelDb, maxOutputLevelDb, 0.1f}, 0.0f,
        juce::AudioParameterFloatAttributes{}.withLabel("dB").withAutomatable(false));
    outputLevel = parameter.get();
    addParameter(parameter.release());
    const auto file = preferredFirmware();
    if (file != juce::File{})
        loadFirmware(file, false);
}

bool PluginProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto input = layouts.getMainInputChannelSet();
    return (input == juce::AudioChannelSet::mono() || input == juce::AudioChannelSet::stereo()) &&
           layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void PluginProcessor::prepareToPlay(double rate, int blockSize) {
    const juce::ScopedLock lock(getCallbackLock());
    bridge.discardRender(board.get());
    hostRate.store(rate, std::memory_order_relaxed);
    bridge.prepare(rate, blockSize, juce::Decibels::decibelsToGain(inputGain->get()),
                   juce::Decibels::decibelsToGain(outputLevel->get(), minOutputLevelDb));
    setLatencySamples(bridge.latencySamples(dspEngine(), oversampling()));
}

bool PluginProcessor::switchProcessing(std::optional<DspEngine> requestedEngine,
                                       std::optional<AudioProcessing> requestedMode,
                                       std::optional<bool> requestedOversampling) {
    // Message thread only. Freeze the old board at a block boundary, including
    // the last buffered block, without holding the callback lock during boot.
    {
        std::scoped_lock lock(configurationGate);
        const auto engine = requestedEngine.value_or(dspEngine());
        const auto mode = requestedMode.value_or(audioProcessing());
        if (requestedOversampling && engine != DspEngine::Reimplementation)
            return false;
        const bool oversample = requestedOversampling.value_or(oversampling());
        if (engine == dspEngine() && mode == audioProcessing() && oversample == oversampling())
            return true;
        try {
            if (mode > AudioProcessing::Inline)
                throw std::runtime_error("Invalid audio processing mode");
            if (engine > DspEngine::Reimplementation)
                throw std::runtime_error("Invalid DSP engine");
            if (board) {
                {
                    const juce::ScopedLock callbackLock(getCallbackLock());
                    switchingEngine = true;
                }
                bool available = false;
                const auto state = board->projectState(nullptr, false, &available);
                if (!available)
                    throw std::runtime_error("Return to guitar mode to change processing.");
                auto candidate = std::make_unique<StreamingBoard>(image, state, true, true, std::nullopt,
                    StreamingBoard::AirRoute::Direct, engine, mode, oversample);
                replaceBoard(std::move(candidate));
            }
            const juce::ScopedLock callbackLock(getCallbackLock());
            selectedEngine.store(engine, std::memory_order_relaxed);
            selectedOversampling.store(oversample, std::memory_order_relaxed);
            setLatencySamples(bridge.latencySamples(engine, oversample));
            selectedProcessing.store(mode, std::memory_order_relaxed);
            stateError.clear();
        } catch (const std::exception& error) {
            const juce::ScopedLock callbackLock(getCallbackLock());
            switchingEngine = false;
            stateError = juce::String::fromUTF8(error.what());
            return false;
        }
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    return true;
}

void PluginProcessor::setBufferedAudio(bool enabled) {
    const juce::ScopedLock lock(getCallbackLock());
    updateBuffer(enabled);
    setLatencySamples(bridge.latencySamples(dspEngine(), oversampling()));
}

void PluginProcessor::updateBuffer(bool enabled) {
    try {
        bridge.setBuffered(board.get(), enabled);
    } catch (const std::exception&) {
        audioError.store(true, std::memory_order_relaxed);
        bridge.discardRender(board.get());
        bridge.setBuffered(nullptr, enabled);
    }
    buffered.store(enabled, std::memory_order_relaxed);
}

void PluginProcessor::processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) {
    if (!switchingEngine && board && !audioError.load(std::memory_order_relaxed)) {
        try {
            juce::ScopedNoDenormals noDenormals;
            const auto gain = juce::Decibels::decibelsToGain(inputGain->get());
            const auto level = juce::Decibels::decibelsToGain(outputLevel->get(), minOutputLevelDb);
            if (std::exchange(resetBridge, false))
                bridge.reset(gain, level);
            int count = 0;
            {
                const auto read = panelQueue.read(panelQueueSize);
                std::copy_n(panelInput.begin() + read.startIndex1, read.blockSize1, panelBlock.begin());
                std::copy_n(panelInput.begin() + read.startIndex2, read.blockSize2, panelBlock.begin() + read.blockSize1);
                count = read.blockSize1 + read.blockSize2;
            }
            const bool receivedMidi = !midi.isEmpty();
            const auto mode = isNonRealtime() ? StreamingBoard::ProcessingMode::Offline
                                              : StreamingBoard::ProcessingMode::Realtime;
            const bool inputClipped = bridge.process(*board, audio, midi, std::span(panelBlock).first(count),
                pendingProgram.exchange(-1, std::memory_order_relaxed), gain, level, mode);
            if (inputClipped || receivedMidi) {
                const auto now = static_cast<std::int64_t>(juce::Time::getMillisecondCounterHiRes());
                if (inputClipped)
                    clipUntilMs.store(now + 150, std::memory_order_relaxed);
                if (receivedMidi)
                    midiUntilMs.store(now + 50, std::memory_order_relaxed);
            }
            const juce::SpinLock::ScopedTryLockType lock(panelViewLock);
            if (lock.isLocked())
                currentPanel->state = board->panelState();
            currentProgram.store(board->currentProgram(), std::memory_order_relaxed);
            return;
        } catch (const std::exception&) {
            audioError.store(true, std::memory_order_relaxed);
        }
    }
    audio.clear();
    midi.clear();
}

void PluginProcessor::setCurrentProgram(int program) {
    if (poweredOn() && program >= 0 && program < getNumPrograms()) {
        pendingProgram.store(program, std::memory_order_relaxed);
        currentProgram.store(program, std::memory_order_relaxed);
    }
}

const juce::String PluginProcessor::getProgramName(int program) {
    if (program == 0)
        return "Manual";
    if (program == getNumPrograms() - 1)
        return "Tuner";
    if (program < 1 || program > static_cast<int>(HeadlessArm::programCount))
        return {};
    const auto slot = program - 1;
    return juce::String(1 + slot / 4) + juce::String::charToString(static_cast<juce::juce_wchar>('A' + slot % 4));
}

bool PluginProcessor::loadFirmware(const juce::File& file, bool remember) {
    std::scoped_lock lock(configurationGate);
    firmware.rejected = file.existsAsFile();
    try {
        auto decoded = Firmware::read(file);
        auto validImage = std::make_shared<const Firmware::Bytes>(std::move(decoded.arm));
        bool normalApplication = !restartFromFlash;
        auto state = board && !audioError.load(std::memory_order_relaxed)
            ? std::optional(board->projectState(&normalApplication)) : savedState;
        std::unique_ptr<StreamingBoard> candidate;
        if (poweredOn()) {
            const auto startup = normalApplication ? std::nullopt : std::optional(StreamingBoard::PowerOn{});
            candidate = std::make_unique<StreamingBoard>(validImage, state, true, true, startup, StreamingBoard::AirRoute::Direct, dspEngine(), audioProcessing(), oversampling());
        }
        image = std::move(validImage);
        replaceBoard(std::move(candidate));
        restartFromFlash = false;
        firmware = {file, {}, false};
        stateError.clear();
        if (remember)
            rememberFirmware(file);
        return true;
    } catch (const std::exception& error) {
        firmware.error = juce::String::fromUTF8(error.what());
        return false;
    }
}

bool PluginProcessor::setPower(bool enabled, unsigned heldButtons) {
    std::scoped_lock lock(configurationGate);
    if (enabled == poweredOn())
        return true;
    if (!image)
        return false;
    try {
        if (enabled) {
            const auto startup = StreamingBoard::PowerOn{heldButtons & (HeadlessArm::panelDigitalMask & ~15u)};
            auto candidate = std::make_unique<StreamingBoard>(image, savedState, true, true, startup, StreamingBoard::AirRoute::Direct, dspEngine(), audioProcessing(), oversampling());
            replaceBoard(std::move(candidate));
            powerOn.store(true, std::memory_order_relaxed);
            restartFromFlash = false;
        } else {
            powerOn.store(false, std::memory_order_relaxed);
            const bool canSnapshot = !audioError.load(std::memory_order_relaxed);
            auto stopped = replaceBoard(nullptr);
            if (stopped && canSnapshot)
                savedState = stopped->projectState(nullptr, true);
        }
        stateError.clear();
        return true;
    } catch (const std::exception& error) {
        stateError = juce::String::fromUTF8(error.what());
        return false;
    }
}

PluginProcessor::FirmwareStatus PluginProcessor::firmwareStatus() {
    std::scoped_lock lock(configurationGate);
    auto info = firmware;
    if (info.error.isEmpty())
        info.error = audioError.load(std::memory_order_relaxed) ? "Audio processing stopped. Reload firmware." : stateError;
    return info;
}

std::optional<PluginProcessor::PanelView> PluginProcessor::panelView() {
    const juce::SpinLock::ScopedLockType lock(panelViewLock);
    if (audioError.load(std::memory_order_relaxed))
        return std::nullopt;
    auto view = currentPanel;
    if (view) {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        view->clipPulse = now < clipUntilMs.load(std::memory_order_relaxed);
        view->midiPulse = now < midiUntilMs.load(std::memory_order_relaxed);
    }
    return view;
}

bool PluginProcessor::postPanel(ControlEventKind kind, std::uint8_t number, std::uint16_t value) {
    using enum ControlEventKind;
    const auto valid = (kind == PanelAdc && number < 8 && value <= 1023) ||
                       ((kind == PanelWheel || kind == PanelTapPot) && number < 7 && value <= 1023) ||
                       (kind == PanelSelector && number < 2 && value < 16) ||
                       (kind == PanelMenuDetent && number < 4 && value < 16) ||
                       (kind == PanelDigitalBit && number < 12 && value <= 1);
    return valid && postEditorControl({0, kind, number, value});
}

bool PluginProcessor::postAdvanced(AdvancedControl control, std::uint8_t value) {
    return value <= 127 && postEditorControl({0, ControlEventKind::ControlChange,
        static_cast<std::uint8_t>(control), value, StreamingBoard::localMidiChannel});
}

bool PluginProcessor::postEditorControl(TimedControlEvent event) {
    if (!poweredOn())
        return false;
    // Keep room for releases even if the host pauses while a knob is dragged.
    if ((event.kind != ControlEventKind::PanelDigitalBit || event.value != 0) && panelQueue.getFreeSpace() <= 8)
        return false;
    const auto write = panelQueue.write(1);
    if (!write.blockSize1)
        return false;
    panelInput[write.startIndex1] = std::move(event);
    return true;
}

void PluginProcessor::applyEditorSettings(const EditorSettings& settings) {
    static_cast<juce::AudioProcessorParameter&>(*inputGain).setValue(inputGain->convertTo0to1(settings.input));
    static_cast<juce::AudioProcessorParameter&>(*outputLevel).setValue(outputLevel->convertTo0to1(settings.output));
    setVisualPanel(settings.visual);
    updateBuffer(settings.buffered);
    selectedOversampling.store(settings.oversample, std::memory_order_relaxed);
    selectedEngine.store(settings.engine, std::memory_order_relaxed);
    selectedProcessing.store(settings.processing, std::memory_order_relaxed);
    powerOn.store(settings.power != PowerState::Off, std::memory_order_relaxed);
}

std::unique_ptr<StreamingBoard> PluginProcessor::replaceBoard(std::unique_ptr<StreamingBoard> candidate, const EditorSettings* settings) {
    const juce::ScopedLock lock(getCallbackLock());
    bridge.discardRender(board.get());
    if (settings)
        applyEditorSettings(*settings);
    if (!switchingEngine) {
        const auto discard = panelQueue.read(panelQueueSize);
        pendingProgram.store(-1, std::memory_order_relaxed);
    }
    board.swap(candidate);
    {
        const juce::SpinLock::ScopedLockType viewLock(panelViewLock);
        currentPanel = board ? std::optional(PanelView{board->panelState(), board->panelLayout()}) : std::nullopt;
        clipUntilMs.store(0, std::memory_order_relaxed);
        midiUntilMs.store(0, std::memory_order_relaxed);
    }
    if (board)
        currentProgram.store(board->currentProgram(), std::memory_order_relaxed);
    audioError.store(false, std::memory_order_relaxed);
    resetBridge = true;
    switchingEngine = false;
    return candidate;
}

void PluginProcessor::getStateInformation(juce::MemoryBlock& destination) {
    std::scoped_lock lock(configurationGate);
    try {
        bool normalApplication = !restartFromFlash;
        if (board && !audioError.load(std::memory_order_relaxed))
            savedState = board->projectState(&normalApplication);
        if (savedState) {
            const auto bytes = encodeProjectState(*savedState);
            destination.replaceAll(bytes.data(), bytes.size());
        } else {
            destination.reset();
        }
        juce::MemoryOutputStream stream(destination, true);
        stream.write(editorSignature.data(), editorSignature.size());
        stream.writeFloat(inputGain->get());
        stream.writeFloat(outputLevel->get());
        stream.writeBool(visualPanel());
        const auto power = !poweredOn() ? PowerState::Off : normalApplication ? PowerState::On : PowerState::ColdOn;
        stream.writeByte(static_cast<char>(power));
        stream.writeBool(bufferedAudio());
        stream.writeByte(static_cast<char>(dspEngine()));
        stream.writeByte(static_cast<char>(audioProcessing()));
        stream.writeBool(oversampling());
    } catch (const std::exception& error) {
        stateError = juce::String::fromUTF8(error.what());
    }
}

void PluginProcessor::setStateInformation(const void* data, int size) {
    if (!data || size <= 0)
        return;
    try {
        std::scoped_lock lock(configurationGate);
        auto bytes = std::span(static_cast<const std::uint8_t*>(data), static_cast<std::size_t>(size));
        EditorSettings settings;
        const auto size = bytes.size() >= ProjectState::encodedSize ? bytes.size() - ProjectState::encodedSize : bytes.size();
        if (size == gainStateSize || size == editorStateSize || size == powerStateSize || size == bufferStateSize ||
            size == engineStateSize || size == processingStateSize || size == oversamplingStateSize) {
            const auto record = bytes.last(size);
            const auto version = record[3];
            const auto expectedVersion = size == editorStateSize ? 3 : size == powerStateSize ? 4 : size == bufferStateSize ? 5 :
                                         size == engineStateSize ? 6 : size == processingStateSize ? 7 : 8;
            if (!std::ranges::equal(record.first(3), std::span(editorSignature).first(3)) ||
                (size == gainStateSize ? version != 1 && version != 2 : version != expectedVersion))
                throw std::runtime_error("Unsupported editor state format");
            juce::MemoryInputStream stream(record.data(), record.size(), false);
            stream.skipNextBytes(editorSignature.size());
            settings.input = stream.readFloat();
            if (version >= 3) {
                settings.output = stream.readFloat();
                settings.visual = stream.readBool();
            }
            if (version >= 4) {
                settings.power = static_cast<PowerState>(stream.readByte());
                if (settings.power > PowerState::ColdOn)
                    throw std::runtime_error("Invalid power setting");
            }
            if (version >= 5)
                settings.buffered = stream.readBool();
            if (version >= 6) {
                settings.engine = static_cast<DspEngine>(stream.readByte());
                if (settings.engine > DspEngine::Reimplementation)
                    throw std::runtime_error("Invalid DSP engine");
            }
            if (version >= 7) {
                settings.processing = static_cast<AudioProcessing>(stream.readByte());
                if (settings.processing > AudioProcessing::Inline)
                    throw std::runtime_error("Invalid audio processing mode");
            }
            if (!std::isfinite(settings.input) || settings.input < minInputGainDb || settings.input > maxInputGainDb ||
                !std::isfinite(settings.output) || settings.output < minOutputLevelDb || settings.output > maxOutputLevelDb)
                throw std::runtime_error("Invalid level settings");
            if (version >= 8) {
                const auto flag = static_cast<std::uint8_t>(stream.readByte());
                if (flag > 1)
                    throw std::runtime_error("Invalid oversampling choice");
                settings.oversample = flag != 0;
            }
            bytes = bytes.first(bytes.size() - size);
        }
        const auto state = bytes.empty() ? std::nullopt : std::optional(decodeProjectState(bytes));
        std::unique_ptr<StreamingBoard> candidate;
        const bool coldBoot = settings.power == PowerState::ColdOn;
        if (image && settings.power != PowerState::Off &&
            (state || !board || coldBoot || settings.engine != dspEngine() || settings.processing != audioProcessing() ||
             settings.oversample != oversampling())) {
            const auto startup = coldBoot ? std::optional(StreamingBoard::PowerOn{}) : std::nullopt;
            candidate = std::make_unique<StreamingBoard>(image, state, true, true, startup, StreamingBoard::AirRoute::Direct, settings.engine, settings.processing, settings.oversample);
        }
        if (state || settings.power == PowerState::Off)
            savedState = state;
        restartFromFlash = coldBoot && !candidate;
        if (candidate || settings.power == PowerState::Off)
            replaceBoard(std::move(candidate), &settings);
        else {
            const juce::ScopedLock callbackLock(getCallbackLock());
            applyEditorSettings(settings);
        }
        stateError.clear();
    } catch (const std::exception& error) {
        std::scoped_lock lock(configurationGate);
        stateError = juce::String::fromUTF8(error.what());
        return;
    }
    // Refresh the editor and host after releasing the configuration lock.
    {
        const juce::ScopedLock lock(getCallbackLock());
        setLatencySamples(bridge.latencySamples(dspEngine(), oversampling()));
    }
    for (auto* level : {inputGain, outputLevel}) {
        auto& parameter = static_cast<juce::AudioProcessorParameter&>(*level);
        parameter.sendValueChangedMessageToListeners(parameter.getValue());
    }
}

} // namespace pod

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new pod::PluginProcessor();
}
