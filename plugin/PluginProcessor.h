#pragma once

#include "AudioBridge.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <mutex>

namespace pod {

class PluginProcessor final : public juce::AudioProcessor {
public:
    explicit PluginProcessor(DspEngine engine = DspEngine::Reimplementation);
    DspEngine dspEngine() const { return selectedEngine.load(std::memory_order_relaxed); }

    bool oversampling() const { return selectedOversampling.load(std::memory_order_relaxed); }
    bool setOversampling(bool enabled) { return switchProcessing(std::nullopt, std::nullopt, enabled); }
    bool setDspEngine(DspEngine engine) { return switchProcessing(engine, std::nullopt); }
    AudioProcessing audioProcessing() const { return selectedProcessing.load(std::memory_order_relaxed); }
    bool setAudioProcessing(AudioProcessing mode) { return switchProcessing(std::nullopt, mode); }

    void prepareToPlay(double rate, int blockSize) override;
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override;
    using AudioProcessor::processBlock;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    const juce::String getName() const override;
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 8.0; }

    int getNumPrograms() override { return HeadlessArm::programCount + 2; }
    int getCurrentProgram() override { return currentProgram.load(std::memory_order_relaxed); }
    void setCurrentProgram(int program) override;
    const juce::String getProgramName(int program) override;
    void changeProgramName(int, const juce::String&) override {}

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    void getStateInformation(juce::MemoryBlock& destination) override;
    void setStateInformation(const void* data, int size) override;

    bool loadFirmware(const juce::File& file, bool remember = true);
    struct FirmwareStatus {
        juce::File activeFile;
        juce::String error;
        bool rejected = false;
    };
    FirmwareStatus firmwareStatus();
    bool poweredOn() const { return powerOn.load(std::memory_order_relaxed); }
    bool setPower(bool enabled, unsigned heldButtons);
    juce::AudioParameterFloat& inputGainParameter() { return *inputGain; }
    juce::AudioParameterFloat& outputLevelParameter() { return *outputLevel; }
    struct PanelView {
        PanelState state;
        PanelLayout layout;
        bool clipPulse = false, midiPulse = false;
    };
    std::optional<PanelView> panelView();
    bool postPanel(ControlEventKind kind, std::uint8_t number, std::uint16_t value);
    enum class AdvancedControl : std::uint8_t { GateThreshold = 23, GateDecay = 24, ReverbType = 37, AirRoom = 72 };
    bool postAdvanced(AdvancedControl control, std::uint8_t value);
    bool visualPanel() const { return visual.load(std::memory_order_relaxed); }
    void setVisualPanel(bool enabled) { visual.store(enabled, std::memory_order_relaxed); }
    struct InterfaceSettings {
        bool blinkCompact = true, blinkHardware = true;
        int wheel = 35, fine = 5; // Hundredths of one displayed unit.
        bool operator==(const InterfaceSettings&) const = default;
    };
    static InterfaceSettings interfaceSettings();
    static bool saveInterfaceSettings(const InterfaceSettings&);
    double preparedRate() const { return hostRate.load(std::memory_order_relaxed); }
    static bool prefersHardwarePanel();
    static void rememberHardwarePanel(bool enabled);
    bool bufferedAudio() const { return buffered.load(std::memory_order_relaxed); }
    void setBufferedAudio(bool enabled);

private:
    friend struct EngineStartupCheck;
    bool switchProcessing(std::optional<DspEngine> engine, std::optional<AudioProcessing> mode,
                          std::optional<bool> oversample = {});
    bool postEditorControl(TimedControlEvent event);
    enum class PowerState : std::uint8_t { Off, On, ColdOn };
    struct EditorSettings {
        float input = 0, output = 0;
        bool visual = false, buffered = false, oversample = false;
        AudioProcessing processing = defaultAudioProcessing();
        PowerState power = PowerState::On;
        DspEngine engine = DspEngine::Original; // Sessions before editor state version 6.
    };
    std::unique_ptr<StreamingBoard> replaceBoard(std::unique_ptr<StreamingBoard> candidate, const EditorSettings* settings = nullptr);
    void applyEditorSettings(const EditorSettings& settings);
    void updateBuffer(bool enabled);

    // File and state changes prepare a new board before taking the host's
    // callback lock. A running board only exchanges audio with its worker.
    std::mutex configurationGate;
    StreamingBoard::Image image;
    std::optional<ProjectState> savedState;
    std::unique_ptr<StreamingBoard> board;
    FirmwareStatus firmware;
    juce::String stateError;
    juce::AudioParameterFloat* inputGain = nullptr; // Owned by AudioProcessor.
    juce::AudioParameterFloat* outputLevel = nullptr;
    std::atomic<DspEngine> selectedEngine;
    std::atomic<bool> selectedOversampling{false};
    std::atomic<AudioProcessing> selectedProcessing{defaultAudioProcessing()};
    std::atomic<bool> visual{true};
    std::atomic<bool> buffered{false};
    std::atomic<bool> powerOn{true};
    bool restartFromFlash = false;
    static constexpr int panelQueueSize = 512;
    juce::AbstractFifo panelQueue{panelQueueSize};
    std::array<TimedControlEvent, panelQueueSize> panelInput{}, panelBlock{};
    juce::SpinLock panelViewLock;
    std::optional<PanelView> currentPanel;
    std::atomic<std::int64_t> clipUntilMs{0}, midiUntilMs{0};
    std::atomic<double> hostRate{0};
    AudioBridge bridge;
    bool resetBridge = false, switchingEngine = false;
    std::atomic<bool> audioError{false};
    std::atomic<int> currentProgram{1}, pendingProgram{-1};
};

} // namespace pod
