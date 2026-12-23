#pragma once

#include "dsp56kEmu/types.h"
#include "mode1_jit.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace dsp56k {
class DSP;
class Peripherals56362;
class SHI;
}

namespace pod {

class Mode1Dma;

class Mode1Timeline {
public:
    using Stereo = std::array<dsp56k::TWord, 2>;
    using Profile = std::array<uint64_t, 15>;

    enum class Operation { slot, ready, start, byte, word, probe, traceFeedback, reset };
    struct Event {
        uint64_t due;
        Operation operation;
        Stereo input{};
        dsp56k::TWord data = 0; // For an odd slot, nonzero requests the mode-1 clip latch.
    };
    struct Reply {
        Stereo pcm{};
        dsp56k::TWord value = 0;
        bool hasPcm = false;
    };
    using ReadEvent = std::function<std::optional<Event>()>;
    using Respond = std::function<void(Reply)>;

    Mode1Timeline(dsp56k::DSP& dsp, dsp56k::Peripherals56362& peripherals,
                  Mode1Dma& dma, Stereo& input, const Stereo& output,
                  bool collectTrace = true, bool useJit = false, bool profileExecution = false,
                  std::function<void()> resetDsp = {}, std::function<dsp56k::TWord(dsp56k::TWord)> bootWord = {});
    void run(ReadEvent readEvent, Respond respond, bool coldStart = false);
    void onExec(dsp56k::TWord pc);
    void onXWrite(dsp56k::TWord pc, dsp56k::TWord address, dsp56k::TWord value);
    void observeDmaMemory(dsp56k::TWord address, std::optional<dsp56k::TWord> value);

    const auto& interruptTrace() const { return interrupts; }
    const auto& wordTrace() const { return words; }
    const auto& writeTrace() const { return writes; }
    const auto& gainTrace() const { return smooth; }
    const auto& feedbackTrace() const { return feedback; }
    const auto& snapshotTrace() const { return snapshots; }
    bool collectsTrace() const { return trace; }
    auto jitCounts() const {
        const auto [blocks, compiled, total] = recompiler->counts();
        return std::array{blocks, compiled, instructionsBeforeReset + total, skippedShiPolls};
    }
    const std::array<uint64_t, 2>& dmaClearCycles() const;
    const std::array<uint64_t, 7>& dmaClearObservers() const;
    const std::array<uint64_t, 2>& dmaClearBatches() const;
    const std::vector<std::array<uint64_t, 4>>& dmaClearRequests() const;
    uint64_t dmaTransferNs() const;
    Profile executionProfile() const;

private:
    using Word = dsp56k::TWord;

    struct CodecRequest {
        uint64_t due;
        Word vector;
        unsigned slot;
    };

    bool booting() const { return resetHeld || waitingForImage; }
    void initializeRecompiler();
    void boundary(Word pc);
    void watchHeldRequest();
    void deliver(const Event& event, Word pc, uint64_t cycle);
    void queueInterrupt(Word vector);
    bool dispatch(Word pc, uint64_t cycle);
    void handle(Word vector, Word resume, unsigned priority, uint64_t due, uint64_t cycle);
    Word tryJit(std::optional<Word> loopLast = std::nullopt);
    void writeJitStats();
    void advanceShiWait(Word pc);
    void advanceDma0Wait(Word pc);
    Word skipWaitPolls(Word pc, uint64_t cyclesUntilDeadline);
    bool ready() const;
    std::uint8_t exchangeByte(const Event& event, Word pc, uint64_t cycle);
    void completeWord(Word value, uint64_t due, Word pc, uint64_t cycle);

    dsp56k::DSP& dsp;
    dsp56k::Peripherals56362& peripherals;
    dsp56k::SHI& shi;
    Mode1Dma& dma;
    Stereo& input;
    const Stereo& output;
    const bool trace;
    const bool jit;
    const bool profileExecution;
    // KBEAN_JIT_STATS=<file> samples how much of the DSP runs as JIT blocks.
    const char* statsPath = nullptr;
    bool stats = false;
    std::uint64_t interpreted = 0, nextStatsReport = 0;
    // not ready/booting, no span at this PC, DMA clear bypass, deadline rejection, entered
    std::array<std::uint64_t, 5> tryOutcomes{};
    std::array<std::uint64_t, 0x1000> interpretedPcs{};
    std::chrono::steady_clock::time_point statsStart;
    std::function<void()> resetDsp;
    std::function<Word(Word)> bootWord;
    Word idlePc = 0x50;
    bool resetHeld = false, resetPending = false, waitingForImage = false, alignCodec = false, loadingImage = false;
    uint64_t codecReadyCycle = 0;
    uint64_t instructionsBeforeReset = 0;
    std::optional<Mode1Jit> recompiler;
    // PCs where tryJit can run a span or fast-forward a wait; see TimelineHooks.
    std::array<std::uint8_t, 0x1000> loopMask{};
    std::uint64_t checkAt = 0;
    // An interrupt request is pending that the mask in heldMask held back at the last boundary.
    bool held = false;
    Word heldMask = 0;
    std::uint64_t skippedShiPolls = 0;
    std::uint64_t skippedDma0Polls = 0;
    std::uint64_t dma0RepeatBlocks = 0;
    std::uint64_t boundaryCalls = 0;
    std::uint64_t springJitLoops = 0;
    // Board event, DMA0 and DMA5 deadlines.
    std::array<uint64_t, 3> jitDeadlineRejections{};
    ReadEvent readEvent;
    Respond respond;
    bool closed = false;
    uint64_t lastEvent = 0;
    std::optional<Event> next;
    std::optional<CodecRequest> codec;
    unsigned slots = 0;
    unsigned completedSlots = 0;
    Word activeVector = 0;
    bool enteringVector = false;
    uint64_t receiveDue = 0;
    bool receiveRequested = false;
    bool spiActive = false;
    unsigned bytes = 0;
    Word incoming = 0;
    Word outgoing = 0;
    bool traceFeedback = false;
    std::vector<std::array<uint64_t, 6>> interrupts, words;
    std::vector<std::array<uint64_t, 4>> writes, smooth, feedback;
    std::vector<std::array<uint64_t, 3>> snapshots;
};

} // namespace pod
