#pragma once

#include "dsp56kEmu/types.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace dsp56k {
class Peripherals56362;
}

namespace pod {

class TimelineDebugger;

enum class Dma5Mode { PerWord, Audit, Batch };

class Mode1Dma {
public:
    explicit Mode1Dma(dsp56k::Peripherals56362& peripherals, bool profileTransfers = false,
                      Dma5Mode dma5Mode = Dma5Mode::PerWord, bool traceClearRequests = false);
    ~Mode1Dma();
    Mode1Dma(const Mode1Dma&) = delete;
    Mode1Dma& operator=(const Mode1Dma&) = delete;

    void enable();
    void afterBoardReset();
    bool enabled() const { return owner != nullptr; }
    // The enabled model of this device. It is found through the device's DSP, from any thread.
    static Mode1Dma* forDevice(const dsp56k::Peripherals56362& device);

    std::optional<dsp56k::TWord> read(dsp56k::TWord address);
    bool write(dsp56k::TWord address, dsp56k::TWord value);
    uint64_t advance(uint64_t deadline = 0);
    uint64_t currentCycle() const { return cycle; }
    uint64_t cycleAt(uint64_t core) const { return core - cycleOrigin + idleCycles; }
    bool pendingLaunch() const { return launchPending; }
    // Whether the DSP has stored into the peripheral interrupt priorities since the last clear.
    bool prioritiesWritten() const { return priorityWrite; }
    void clearPrioritiesWritten() { priorityWrite = false; }
    bool dma0Busy() const;
    uint64_t nextTransition() const;
    // Like nextTransition, without the DSTR status flip. Only a DSTR read can
    // observe that flip, so code that makes no peripheral access may run past it.
    uint64_t nextMemoryTransition() const;
    // Same, treating the sample of an internal source word as not happening yet.
    uint64_t nextTransitionAfterSourceSample() const;
    unsigned scheduledChannel() const { return lastChannel; }
    const auto& clearCycles() const { return bulkCycles; }
    uint64_t profiledTransferNs() const { return transferNs[0] + transferNs[1]; }
    const auto& profiledChannelNs() const { return transferNs; }
    const auto& profiledWrites() const { return writes; }
    bool batchingClear() const { return transfer && transfer->batched; }
    static constexpr bool watchesMemory(dsp56k::EMemArea area, dsp56k::TWord address) {
        // External X, Y and P alias the same SRAM on this board.
        return external(address) || (area == dsp56k::MemArea_Y && address == clearSource);
    }
    bool observeMemory(dsp56k::TWord address, std::optional<dsp56k::TWord> value);
    const auto& clearObservers() const { return observers; }
    const auto& clearBatches() const { return batches; }
    const auto& clearRequests() const { return requests; }

private:
    using Word = dsp56k::TWord;
    static constexpr Word externalBase = 0x200000, externalEnd = 0x270000, clearSource = 0x2bb;
    static constexpr bool external(Word address) { return address >= externalBase && address < externalEnd; }

    dsp56k::Peripherals56362& peripherals;
    const bool profileTransfers;
    const Dma5Mode dma5Mode;
    const bool traceClearRequests;
    // DMA0 and DMA5, respectively.
    std::array<uint64_t, 2> transferNs{}, writes{};
    std::array<Word, 6> controls{};
    unsigned lastChannel = 0;
    bool launchPending = false;
    bool priorityWrite = false;
    uint64_t idleCycles = 0;
    uint64_t cycleOrigin = 0;
    uint64_t cycle = 0;
    std::array<uint64_t, 2> bulkCycles{};
    // Observation tick, active start and end, and words remaining.
    std::vector<std::array<uint64_t, 4>> requests;
    // Source reads, zero/nonzero source writes, SRAM reads/writes, DDR5 and DSTR reads.
    std::array<uint64_t, 7> observers{};
    std::array<uint64_t, 2> batches{}; // Ranges materialized, words written.
    bool servicingWords = false;
    std::optional<Word> dma5DestinationWrite;
    std::optional<bool> sramPacked;

    struct Transfer {
        unsigned channel;
        Word source, destination, wordsLeft, data;
        unsigned readClocks, wordClocks;
        uint64_t startCycle, nextWrite;
        bool sourceSampled = false;
        bool batched = false;
        Word writtenBits = 0;  // OR of the words already written by DMA5.
    };
    std::optional<Transfer> transfer;

    bool dtdBusy() const;
    bool packedSram();
    void launch(unsigned channel);
    TimelineDebugger* owner = nullptr; // Where enable() registered this model.
};

} // namespace pod
