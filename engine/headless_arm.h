#pragma once

#include "headless_project_state.h"
#include "recall_effects.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace pod {

class ControllerDsp;

enum class ClockedArmPath {
    Original, BatchedWaits, NativeLiveAmplifier, NativeLiveTransport,
    NativeRecallStages, NativeRecallAmplifier, NativeRecallEffects
};

enum class ControlEventKind : std::uint8_t {
    PanelPoll = 0x16, PanelAdc = 0x20, PanelDigital = 0x21, PanelSelector = 0x22, PanelDigitalBit = 0x23,
    // Number encodes the hardware selector in bit 0 and its Tap bank in bit 1.
    PanelMenuDetent = 0x24,
    PanelTapPot = 0x26, // Explicit secondary parameter without a tempo button event.
    PanelWheel = 0x25, // Explicit ten-bit pot position from the editor.
    EffectTweak = 0x54, AudioRouting = 0x61, Power = 0x62, ControlChange = 0xb0, ProgramChange = 0xc0, SystemExclusive = 0xf0
};

struct TimedControlEvent {
    std::uint64_t arrival;
    ControlEventKind kind;
    std::uint8_t number;
    std::uint16_t value = 0;
    std::uint8_t midiChannel = 0;
    std::vector<std::uint8_t> sysex{};
};

struct ControlDispatch {
    TimedControlEvent event;
    std::uint64_t start, end;
    bool midiAccepted;
};

struct MidiOutput {
    static constexpr std::size_t maxSize = 152;
    std::uint8_t size;
    std::array<std::uint8_t, maxSize> bytes;
};

struct PanelState {
    std::array<std::uint16_t, 8> adc{};
    std::array<std::uint8_t, 2> detents{}; // Effects, Amp Models.
    std::array<std::uint8_t, 7> tone{}, tapTone{}; // Physical ADC order.
    std::array<std::uint8_t, 3> glyphs{};
    std::uint16_t digital = 0, indicators = 0, tempoMs = 0;
    std::uint16_t tapOnMs = 0, tapOffMs = 0;
    std::uint64_t tapLedChangedAt = 0;
    std::uint8_t amp = 0, effect = 0, cabinet = 0;
    std::uint8_t gateThreshold = 0, gateDecay = 0, airRoom = 0;
    bool roomReverb = false, advancedAvailable = false;
    bool tap = false, stereo = false, direct = false;
    bool inputClipped = false;
};

struct PanelLayout {
    std::array<std::array<std::uint8_t, 16>, 2> rawSelector{};
    std::array<std::uint8_t, 16> effects{}, upperAmps{};
};

class HeadlessArmClock {
public:
    explicit HeadlessArmClock(std::uint64_t firstSlot) : nextSlot(firstSlot) {}
    virtual ~HeadlessArmClock() = default;
    virtual void drainSlots(std::uint64_t until) = 0;
    virtual void synchronize(std::uint64_t) {}
    virtual bool ready(std::uint64_t tick) = 0;
    virtual void selectDspImage(unsigned) {}
    virtual void resetDsp(std::uint64_t tick, bool asserted) = 0;
    virtual void startWord(std::uint64_t tick) = 0;
    virtual std::uint8_t finishByte(std::uint64_t tick, std::uint8_t byte) = 0;
    virtual std::uint64_t submittedEventNs() const { return 0; }
    std::uint64_t nextSlotTick() const { return nextSlot; }

protected:
    std::uint64_t nextSlot;
};

class HeadlessArm final {
public:
    using TranslationEntry = std::array<std::uint32_t, 2>;
    struct NativeDspStartup {};
    static constexpr auto presetFlashSize = ProjectState::presetFlashSize, globalFlashSize = ProjectState::globalFlashSize;
    static constexpr auto modelFlashSize = ProjectState::modelFlashSize;
    static constexpr unsigned programCount = 36;
    static constexpr unsigned sysexBankSize = 9 + 2 * 71 * programCount;
    static constexpr unsigned midiButtonMask = 0x400, gateButtonMask = 0x800, panelDigitalMask = 0xfff;
    static constexpr unsigned previousButtonMask = 0x80, nextButtonMask = 0x100;
    static constexpr unsigned startupArrowMask = previousButtonMask | nextButtonMask;
    static constexpr unsigned tapButtonMask = 0x10, saveButtonMask = 0x20;

    std::vector<std::uint8_t> presetFlashImage();
    std::vector<std::uint8_t> globalFlashImage();
    std::vector<std::uint8_t> modelFlashImage();
    HeadlessArm(std::span<const std::uint8_t> image, ControllerDsp& dsp,
                std::span<const std::uint8_t> presetFlash = {},
                std::span<const std::uint8_t> globalFlash = {},
                std::span<const std::uint8_t> modelFlash = {});
    HeadlessArm(NativeDspStartup, std::span<const std::uint8_t> image, ControllerDsp& dsp,
                std::span<const std::uint8_t> presetFlash = {},
                std::span<const std::uint8_t> globalFlash = {},
                std::span<const std::uint8_t> modelFlash = {});

    void boot();
    void bootThroughDspInitialization(HeadlessArmClock& scheduler);
    void bootWithSettings(HeadlessArmClock& scheduler, std::uint64_t startTick = 0, unsigned panelAtPowerOn = 0,
                          const ProjectState* physicalPanel = nullptr);
    bool normalAppReady() const { return normalReached; }
    bool cabinetTuningActive();
    bool serviceActive();
    bool serviceOutputPending() const { return serviceOutput.has_value(); }
    static bool isServiceEntry(std::span<const std::uint8_t> message);
    ProjectState projectState();
    bool stereoOutput();
    PanelState panelState();
    PanelLayout panelLayout();
    void restoreProjectState(const ProjectState& state);
    void controlChange(std::uint8_t control, std::uint8_t value);
    void programChange(std::uint8_t program);
    int currentProgram();
    std::uint8_t midiReceiveChannel();
    void panelEffectTweak(std::uint8_t position, bool tap = false, bool save = false);
    std::uint32_t call(std::uint32_t address, std::initializer_list<std::uint32_t> arguments,
                       std::size_t instructionLimit = 1'000'000);
    std::uint32_t load(std::uint32_t address, std::size_t size = 4);
    void setTimer1StartMs(std::uint16_t milliseconds);
    void startClock(HeadlessArmClock& scheduler, ClockedArmPath path);
    void startNativeRecall(HeadlessArmClock& scheduler);
    void startHybridRecall(HeadlessArmClock& scheduler);
    void closeCpu();
    void queueControl(TimedControlEvent event);
    void startPanelPolling(std::uint64_t until);
    std::optional<ControlDispatch> dispatchControl(std::uint64_t pollBefore = UINT64_MAX);
    std::optional<MidiOutput> nextMidiOutput();
    bool midiMenuActive();
    bool midiDumpActive() const { return pendingDump.has_value() || identityReply.has_value(); }
    unsigned midiDumpRequest() const { return menuDumpRequest; }
    void advance(std::uint64_t until);
    std::uint64_t tick() const { return cycle; }
    bool cpuClosed() const { return !cpu; }
    auto nativeRecallCount() const { return nativeRecalls; }
    const auto& spiWrites() const { return spiTx; }
    const auto& spiReads() const { return spiRx; }
    const auto& batchedWaitTicks() const { return waitTicks; }
    const auto& nativeTransportCounts() const { return transportCounts; }
    const auto& nativeAmplifierCounts() const { return amplifierCounts; }
    const auto& nativeEffectCounts() const { return effectCounts; }
    const auto& nativePresetStageCounts() const { return presetStageCounts; }
    const auto& nativeEffectRefreshCounts() const { return effectRefreshCounts; }
    const auto& nativeEffectSelectionCounts() const { return effectSelectionCounts; }
    const auto& presetReadCounts() const { return presetReads; }
    void beginLiveAmplifierProfile() { profileLiveAmplifier = true; }
    const auto& liveAmplifierProfile() const { return amplifierProfile; }
    void recordTranslations();
    void warmTranslations(std::span<const TranslationEntry> entries);
    const auto& translations() const { return translatedBlocks; }

private:
    using CompactPreset = std::array<std::uint8_t, 112>;

    struct PreparedPreset {
        RecallPreset record;
        std::optional<CompactPreset> payload;
        unsigned extraReadTicks;
    };

    struct PreparedPresetBank {
        std::array<PreparedPreset, programCount> slots;
        std::uint32_t snapshotAddress;
    };

    enum class DumpKind { Bank, Current, Indexed };
    struct PendingDump {
        DumpKind kind;
        unsigned slot;
        bool reopenMenu;
    };

    struct AmplifierRoutine {
        std::uint32_t entry, returnAddress;
        std::uint64_t tick, eventNs;
        std::chrono::steady_clock::time_point start;
    };

    enum class ArmRegister { R0, R1, R2, R3, R5, Sp, Lr, Pc, Cpsr, Spsr };
    enum class ArmHook { Startup, Clock, Translation };

    class ReferenceCpu {
    public:
        virtual ~ReferenceCpu() = default;
        virtual void map(std::uint32_t address, std::size_t size) = 0;
        virtual void protectFlash(std::uint32_t address, std::size_t size) = 0;
        virtual void read(std::uint32_t address, std::span<std::uint8_t> bytes) = 0;
        virtual void write(std::uint32_t address, std::span<const std::uint8_t> bytes) = 0;
        virtual std::uint32_t reg(ArmRegister id) = 0;
        virtual void setReg(ArmRegister id, std::uint32_t value) = 0;
        virtual void addHook(HeadlessArm& arm, ArmHook hook, std::uint32_t begin, std::uint32_t end) = 0;
        virtual void monitorMmio(HeadlessArm& arm, std::uint32_t begin, std::uint32_t end) = 0;
        virtual void run(std::uint32_t entry, std::uint32_t stop, std::size_t limit, std::exception_ptr& hookError) = 0;
        virtual void stop(const char* operation = nullptr) = 0;
        virtual void saveContext() = 0;
        virtual void restoreContext() = 0;
        virtual void prepareTranslation(std::uint32_t pc) = 0;
    };

    class UnicornCpu;
    HeadlessArm(std::unique_ptr<ReferenceCpu> reference, std::span<const std::uint8_t> image, ControllerDsp& dsp,
                std::span<const std::uint8_t> presetFlash, std::span<const std::uint8_t> globalFlash,
                std::span<const std::uint8_t> modelFlash);
    void readMemory(std::uint32_t address, std::span<std::uint8_t> bytes);
    void writeMemory(std::uint32_t address, std::span<const std::uint8_t> bytes);
    void store(std::uint32_t address, std::uint32_t value, std::size_t size);
    std::uint32_t reg(ArmRegister id) { return cpu->reg(id); }
    void setReg(ArmRegister id, std::uint32_t value) { cpu->setReg(id, value); }
    void stepUntil(std::uint32_t entry, std::uint32_t stop, std::size_t limit);
    std::uint32_t uartInterrupt(std::uint32_t pc);
    void onCode(std::uint32_t address);
    void onClock(std::uint32_t address);
    PreparedPresetBank prepareRecallPresets();
    RecallPreset loadPreparedPreset(const PreparedPreset& prepared);
    bool nativePresetRead();
    bool nativePresetStage(std::uint32_t address);
    void cacheRecallGate(const RecallPreset& preset);
    void applyRecallGate();
    void cacheRecallPedal(const RecallPreset& preset);
    void applyRecallPedal();
    bool nativePresetEffectApply();
    void clockedEffectControls(const RecallPreset& preset);
    unsigned cachePresetEffectControls(const RecallPreset& preset, unsigned displayMode);
    unsigned cachePresetDelay(const RecallPreset& preset, unsigned displayMode);
    unsigned cacheDelayOffset(unsigned samples, unsigned displayMode);
    unsigned cacheEffectDisplayPeriod(unsigned period, unsigned mode);
    unsigned cacheModulationPeriod(std::uint32_t address, unsigned period, unsigned minimum, unsigned displayMode);
    void clockedEffectSelect(unsigned selector);
    void beginEffectTransition();
    void endEffectTransition(std::uint32_t mask);
    void disableDelay();
    void disableModulation();
    void clockedSwellEnable(bool enabled);
    void restoreDelay(std::uint32_t mask, bool stereo);
    void restoreModulation(std::uint32_t mask, bool stereo);
    void clockedEffectStream(std::uint32_t cursor, unsigned entryTicks = 0);
    void clockedEffectRefresh(std::uint32_t address);
    std::pair<bool, unsigned> effectGroupHold();
    void clockedDelayOffset();
    void clockedDelayFeedback();
    void clockedDelayLevel();
    void clockedChorus();
    void clockedRotary(unsigned depthGap = 540);
    unsigned clockedRotaryRate(unsigned entryTicks);
    unsigned clockedLiveRotary(std::uint8_t control, std::uint8_t value, unsigned eventTicks);
    void cacheRotaryTarget();
    void clockedTremolo();
    void clockedTremoloMix();
    void clockedCompressorRatio();
    void clockedSwellRamp();
    void recallNativePreset(std::uint8_t program, unsigned entryTicks, unsigned tailTicks,
                            std::optional<unsigned> queuedTicks, bool bankImport = false);
    void applyNativePreset(const RecallPreset& preset, unsigned entryTicks);
    void applyPresetAmplifier(const RecallPreset& preset, unsigned entryTicks);
    void clockedAmplifierUpload(bool insidePreset);
    void clockedAmplifierFade();
    void clockedAmplifierRestore(unsigned gap);
    void clockedCabinet(unsigned cabinet, unsigned entryTicks, bool insidePreset);
    unsigned setPanelCharacter(unsigned index, unsigned character);
    unsigned setVisiblePanelCharacter(unsigned index, unsigned character);
    unsigned setPanelLed(unsigned index, unsigned mode);
    std::uint64_t tapLedChangedAt = 0;
    unsigned refreshPanelTap();
    unsigned finishRecallPanel();
    unsigned refreshNativeNormalDisplay();
    void nativeControlChange(std::uint8_t control, std::uint8_t value);
    bool markPresetEdited();
    unsigned readModelDefaults(bool effect, unsigned slot);
    void saveModelDefaults(bool effect, unsigned queueTicks);
    enum class SelectionSource { Panel, Midi, ManualSetup };
    unsigned nativeSelectAmplifier(unsigned model, int eventTicks, SelectionSource source);
    void nativeSelectCabinet(unsigned cabinet, int eventTicks, bool fromMidi = false);
    unsigned nativeSelectEffect(unsigned slot, int eventTicks, SelectionSource source);
    unsigned advanceApplicationQueue(bool batchedConsumer = true);
    void drainApplicationQueue();
    void panelControl(unsigned id, unsigned position, bool tap, bool save);
    void nativePanelControl(unsigned id, unsigned position, bool tap, bool save);
    void nativeEffectTweak(unsigned position, bool tap, bool save);
    std::optional<unsigned> acquirePanelPot(unsigned descriptor, unsigned position, unsigned pickupReturnTicks);
    void nativeAmplifierControl(unsigned control, unsigned position, int adjustment, bool panel);
    bool reportPanelCc(unsigned control, unsigned value);
    bool queueMidiCc(std::uint32_t descriptor, unsigned value);
    void reportAmplifierSettings(unsigned model);
    unsigned reportEffectSettings(unsigned slot);
    unsigned panelComparison(unsigned position, unsigned stored, bool stepped, bool alternateAmp);
    void panelProgram(unsigned program, bool report, int arrow = 0, std::optional<std::uint8_t> channel = {});
    bool decodedPanelMidi();
    bool receiveMidi(const TimedControlEvent& event);
    bool midiMessage(std::initializer_list<std::uint8_t> message);
    void originalPanelMidi(bool program, unsigned number, unsigned value);
    void enterManual(bool report);
    unsigned prepareManualTone(RecallPreset& preset);
    void applyManualTweak(RecallPreset& preset, unsigned slot);
    void changeSaveMode(bool enabled);
    void originalSaveInput(unsigned id, unsigned source, unsigned action, unsigned value = 0);
    void originalModalInput(std::uint32_t handler, unsigned id, unsigned source, unsigned action, unsigned value);
    bool tunerActive();
    void enterTuner();
    void tunerInput(unsigned id, unsigned source, unsigned action, unsigned value = 0);
    void leaveTuner(std::optional<unsigned> program);
    void clockedDspUpload(unsigned mode, unsigned gap);
    void initializeMode1Dsp();
    void initializeColdSettings(bool factoryReset);
    void attachStartupClock(HeadlessArmClock& scheduler);
    void runStartupDsp();
    void finishNormalBoot(bool factoryReset, bool fromStartupMenu, bool settledPanel = false);
    void resumeNormalStartup();
    void initializeService();
    void enterService(std::span<const std::uint8_t> message);
    void stageServiceExclusive(std::span<const std::uint8_t> message);
    void serviceInput(unsigned id, unsigned source, unsigned action, unsigned value = 0);
    void leaveService(unsigned ticks);
    void refreshServiceResult();
    void setServiceIndicators(bool on);
    void serviceReply(std::span<const std::uint8_t> payload);
    void startServiceTest(unsigned test);
    void finishServiceTest(unsigned result);
    unsigned serviceMemoryTest(unsigned test, bool first);
    void serviceLedTest(unsigned id, unsigned action, bool first);
    void servicePanelTest(unsigned test, unsigned id, unsigned source, unsigned action, unsigned value, bool first);
    void serviceExclusive(std::span<const std::uint8_t> message);
    void initializeFlashRegion(std::uint32_t state, std::uint32_t descriptor);
    void setNativeMidiChannel(unsigned channel);
    void restoreNativeProjectTone(const ProjectState& state);
    void initializeStartupInputs(bool extendedStartup, bool settledPanel = false);
    void seedDigitalReadings();
    unsigned initializeStartupDisplay();
    void initializeCabinetTuning();
    void cabinetTuningInput(unsigned id, unsigned action);
    void refreshCabinetTuning();
    void initializeCabinetRoute(unsigned entryTicks);
    void clockedTunerPitch(unsigned frequency, unsigned gap);
    void clockedTunerVolume(unsigned position, unsigned gap);
    void clockedTunerDisplay();
    void showTunerReference(unsigned frequency, bool entering);
    void pollPanelOverlay();
    void restoreAfterTuner(unsigned gap);
    void periodicRotary();
    void enterDefaultsMenu();
    void defaultsButton(unsigned id, unsigned action);
    void restoreChannelDisplay();
    void selectSaveDestination(unsigned slot);
    void saveChannel();
    void leaveManual();
    unsigned resetPanelRecall();
    unsigned resetNormalIndicators();
    unsigned persistPanelSettings(bool countEncoderFlags = false);
    std::pair<unsigned, unsigned> persistChannelTone(unsigned slot);
    void storeImportedBank(std::span<const RecallPreset> bank, unsigned decodeTicks);
    void reportProgram(unsigned program);
    void panelAudioRouting(unsigned mask);
    void pollPanel();
    void seedPanelAdc(unsigned channel);
    void selectPanelPot(unsigned channel, unsigned sample, bool forceTap);
    void selectPanelDetent(unsigned selector, unsigned raw, bool tap);
    void dispatchPanelPosition(unsigned id, unsigned position, std::optional<bool> tapOverride = {});
    void restoreProjectPanel(const ProjectState& state);
    void enterMidiMenu(bool dump = false);
    void midiMenuInput(unsigned id, unsigned source, unsigned action);
    void finishMidiMenu();
    std::optional<MidiOutput> takeMidiStaging(bool dump = false);
    MidiOutput nextMidiDump();
    void receiveSystemExclusive(std::span<const std::uint8_t> message);
    void receiveOriginalExclusive(std::span<const std::uint8_t> message, bool presetOperation);
    void importSystemExclusive(std::span<const std::uint8_t> records, std::optional<unsigned> slot, unsigned queueTicks);
    void applyImportedTone(RecallPreset tone, unsigned entryTicks);
    void importIndexedTone(unsigned slot);
    unsigned blinkImportedPresetLed();
    std::array<std::uint8_t, 71> portablePreset(const RecallPreset& tone, unsigned slot);
    void serviceMidiSettings();
    unsigned ignoredMidiMenuTicks(const TimedControlEvent& event, bool omni);
    void scanPanelAdc();
    std::optional<std::array<unsigned, 2>> nextPanelAdc();
    std::array<std::array<unsigned, 3>, 14> scanPanelDigital();
    void panelButton(unsigned id, unsigned action);
    void panelButtonEvent(unsigned event, unsigned value);
    std::uint32_t samplePanelRoutine(std::uint32_t address, std::initializer_list<std::uint32_t> arguments = {});
    std::uint32_t jackPins() const;
    void refreshScheduledPanel(bool panelInput = false);
    unsigned clockedTapInterval(unsigned milliseconds, unsigned entry);
    void nativeAudioRouting(unsigned mask);
    unsigned clockedStereoRouting(bool stereo, unsigned entry);
    void nativeDelayControl(std::uint8_t control, unsigned position, int adjustment = 0, bool panel = false);
    void nativeDynamicsControl(std::uint8_t control, std::uint8_t value);
    void nativeGateControl(std::uint8_t control, std::uint8_t value, bool fromPanel = false);
    void nativePedalControl(std::uint8_t control, std::uint8_t value);
    void nativeWahEnable(bool enabled);
    void nativeRotarySpread(unsigned position);
    void nativeAirRoom(unsigned position);
    void nativeModulationControl(std::uint8_t control, std::uint8_t value);
    void nativeDelayTime(std::uint8_t control, std::uint8_t value);
    void nativeTap(std::uint8_t value);
    void nativeReverbControl(std::uint8_t control, unsigned position, int adjustment = 0, bool panel = false);
    void clockedReverbParameter(ReverbParameter parameter, bool spring, unsigned gap);
    std::uint32_t clockedShiWord(std::uint64_t launch, std::uint32_t word);
    std::uint32_t clockedXRead(unsigned gap, std::uint32_t address);
    void clockedXWrite(unsigned gap, std::uint32_t address, std::uint32_t word);
    void clockedFeatureWrite(unsigned gap, std::uint32_t set, std::uint32_t clear = 0);
    void nativeGainFade();
    std::uint32_t clockedGainFade();
    void nativeCabinetStream(std::uint32_t cursor);
    std::pair<std::uint32_t, std::uint32_t> clockedCabinetStream(std::uint32_t cursor);
    void nativeShiTransfer();
    bool nativeRecallAmplifier(std::uint32_t address);
    bool nativeLiveAmplifier(std::uint32_t address);
    void profileAmplifierInstruction(std::uint32_t address);
    AmplifierRoutine startAmplifierRoutine(std::uint32_t entry, std::uint32_t returnAddress) const;
    void finishAmplifierRoutine(const AmplifierRoutine& routine);
    void clockedAmplifier(bool apply);
    bool nativeRecallEffects(std::uint32_t address);
    bool nativePresetReverb(std::uint32_t address);
    void cacheRecallReverb(const RecallPreset& preset);
    void refreshRecallReverb();
    void clockedReverbMode(bool spring, unsigned entryTicks);
    void returnFromNativeShi(std::uint32_t address, std::uint32_t r0, std::uint32_t r1,
                             std::uint32_t flags = 0);
    void onMmio(bool writing, std::uint32_t address, int size, std::uint32_t value);
    void gpioWrite(std::uint32_t address, std::uint32_t value);
    std::uint32_t panelPins() const;
    void stopOnError() noexcept;

    ControllerDsp& dsp;
    const std::vector<std::uint8_t> romImage;
    std::unique_ptr<std::array<std::uint8_t, 0x4000>> nativeSram;
    std::optional<PreparedPresetBank> recallPresets;
    std::vector<std::uint8_t> nativePresetFlash, nativeGlobalFlash, nativeModelFlash;
    std::deque<TimedControlEvent> pendingControls;
    std::array<std::uint16_t, 8> panelAdc{};
    std::uint64_t nextPanelPoll = 0, panelPollEnd = 0;
    std::array<std::uint8_t, 2> panelSelectors{10, 9}; // Raw mux nibbles, effects then amp.
    std::uint16_t panelDigital = 6;
    bool samplingPanel = false, physicalPanelAtBoot = false;
    bool midiSettingsPending = false;
    bool midiDumpFilledEmptyStaging = false;
    unsigned menuDumpRequest = 0;
    std::optional<PendingDump> pendingDump;
    std::optional<MidiOutput> identityReply;
    std::optional<MidiOutput> serviceOutput;
    std::array<std::uint8_t, 0x1000> diagnosticFlash{};
    std::optional<std::uint64_t> lastControlArrival;
    std::unique_ptr<ReferenceCpu> cpu;
    std::exception_ptr hookError;
    std::array<std::uint32_t, 4> pins{};
    std::uint32_t timer1 = 0, enabledIrqs = 0, waitingUart = 0, activeUart = 0;
    unsigned uartIrqs = 0;
    std::uint8_t spiResult = 0;
    bool normalReached = false, hasGlobalSettings = false;
    std::optional<std::size_t> selectStart;
    std::optional<unsigned> irqSource;
    HeadlessArmClock* clock = nullptr;
    std::uint64_t cycle = 0, clockOrigin = 0;
    ClockedArmPath clockedPath = ClockedArmPath::Original;
    std::array<std::uint64_t, 2> waitTicks{};
    // Fades, live gain reads, packed cabinet streams, and all native SHI words.
    std::array<std::uint64_t, 4> transportCounts{};
    std::array<std::uint64_t, 2> amplifierCounts{};
    std::array<std::uint64_t, 3> effectCounts{};
    // Gate cache and apply, pedal cache and apply, effect parameter streams.
    std::array<std::uint64_t, 5> presetStageCounts{};
    std::uint64_t nativeRecalls = 0;
    // Delay offset, feedback and level, then Chorus/Flanger, Rotary, Tremolo, Compressor and Swell.
    std::array<std::uint64_t, 8> effectRefreshCounts{};
    // Cached selections, unchanged refreshes, changes sharing a stream, and stream reloads.
    std::array<std::uint64_t, 4> effectSelectionCounts{};
    std::array<std::uint64_t, 2> presetReads{};
    std::set<TranslationEntry> translatedBlocks;
    bool profileLiveAmplifier = false;
    std::vector<AmplifierRoutine> activeAmplifierRoutines;
    std::vector<std::array<std::uint64_t, 5>> amplifierProfile;
    std::optional<std::pair<std::uint64_t, std::uint8_t>> pendingSpi;
    std::size_t spiBytes = 0;
    std::vector<std::uint8_t> spiTx, spiRx;
    std::vector<std::pair<std::size_t, bool>> dspReset;
};

} // namespace pod
