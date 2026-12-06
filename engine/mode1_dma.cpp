#include "mode1_dma.h"

#include "dsp56kEmu/aar.h"
#include "dsp56kEmu/dsp.h"
#include "dsp56kEmu/peripherals.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace pod {
using namespace dsp56k;

namespace {
constexpr TWord dmaEnable = 1 << 23;
constexpr TWord clearCount = 0x64000, clearControl = 0x9842c5;
constexpr unsigned sramAccessClocks = 1 + 5 + 1;  // Access, BCR waits, trailing wait.
constexpr unsigned dtdPipelineClocks = 3;

[[noreturn]] void fail(const char* message) {
    std::cerr << "Mode-1 timed DMA: " << message << '\n';
    std::exit(1);
}
}

thread_local Mode1Dma* Mode1Dma::firstEnabled = nullptr;

Mode1Dma::Mode1Dma(Peripherals56362& device, bool profileTransfers, Dma5Mode dma5Mode, bool traceClearRequests)
    : peripherals(device), profileTransfers(profileTransfers), dma5Mode(dma5Mode),
      traceClearRequests(traceClearRequests) {}

Mode1Dma::~Mode1Dma() {
    if (!registered)
        return;
    auto** link = &firstEnabled;
    while (*link && *link != this)
        link = &(*link)->nextEnabled;
    if (*link)
        *link = nextEnabled;
}

void Mode1Dma::enable() {
    const auto& dma = peripherals.getDMA();
    if (forDevice(peripherals) || (dma.getDSTR() & (1 << Dma::Dact)))
        fail("enable requires an idle DMA engine");
    controls[0] = dma.getDCR(0);
    controls[5] = dma.getDCR(5);
    cycleOrigin = peripherals.getDSP().getCycles();
    nextEnabled = firstEnabled;
    firstEnabled = this;
    registered = true;
}

void Mode1Dma::afterBoardReset() {
    transfer.reset();
    launchPending = false;
    dma5DestinationWrite.reset();
    sramPacked.reset();
    idleCycles = cycle;
    cycleOrigin = peripherals.getDSP().getCycles();
    controls = {};
}

Mode1Dma* Mode1Dma::forDevice(const Peripherals56362& device) {
    auto** link = &firstEnabled;
    while (auto* model = *link) {
        if (&model->peripherals == &device) {
            // Most accesses target the board that handled the previous read.
            // Timeline contexts can interleave on the same owning thread.
            if (link != &firstEnabled) {
                *link = model->nextEnabled;
                model->nextEnabled = firstEnabled;
                firstEnabled = model;
            }
            return model;
        }
        link = &model->nextEnabled;
    }
    return nullptr;
}

uint64_t Mode1Dma::nextMemoryTransition() const {
    if (launchPending)
        return cycle;
    if (!transfer)
        return std::numeric_limits<uint64_t>::max();
    const auto& job = *transfer;
    return job.batched ? bulkCycles[1]
        : job.sourceSampled ? job.nextWrite : job.nextWrite - job.wordClocks + job.readClocks;
}

uint64_t Mode1Dma::nextTransitionAfterSourceSample() const {
    if (!launchPending && transfer && !transfer->batched && !transfer->sourceSampled && transfer->wordsLeft == 1 &&
        !external(transfer->source))
        return transfer->nextWrite;
    return nextMemoryTransition();
}

uint64_t Mode1Dma::nextTransition() const {
    if (launchPending)
        return cycle;
    if (!transfer)
        return std::numeric_limits<uint64_t>::max();
    const auto dtd = transfer->startCycle + dtdPipelineClocks;
    const auto memoryCycle = nextMemoryTransition();
    return dtd > cycle ? std::min(dtd, memoryCycle) : memoryCycle;
}

bool Mode1Dma::dtdBusy() const {
    return transfer && cycle - transfer->startCycle >= dtdPipelineClocks;
}

bool Mode1Dma::dma0Busy() const {
    return dtdBusy() && transfer->channel == 0;
}

std::optional<TWord> Mode1Dma::read(TWord address) {
    switch (address) {
    case XIO_DCR0: return controls[0];
    case XIO_DCR5: return controls[5];
    case XIO_DDR5:
        if (dma5Mode == Dma5Mode::Audit && transfer && transfer->channel == 5)
            ++observers[5];
        if (batchingClear())
            advance();
        return std::nullopt;
    case XIO_DSTR: {
        TWord status = 0x3f | (lastChannel << Dma::Dch0);
        if (transfer) {
            if (dma5Mode == Dma5Mode::Audit && transfer->channel == 5)
                ++observers[6];
            status |= 1 << Dma::Dact;
            if (dtdBusy())
                status &= ~(1 << transfer->channel);
        }
        return status;
    }
    default: return std::nullopt;
    }
}

bool Mode1Dma::write(TWord address, TWord value) {
    if (address != XIO_DCR0 && address != XIO_DCR5) {
        if (address == M_AAR0 || address == M_AAR1 || address == XIO_BCR) {
            sramPacked.reset();
        } else if (address == XIO_DDR5) {
            if (batchingClear())
                advance();
            dma5DestinationWrite = value;
        }
        return false;
    }
    const unsigned channel = address == XIO_DCR0 ? 0 : 5;
    if (channel == 5 && batchingClear())
        advance();
    if (transfer || launchPending) {
        if (channel == 5 && transfer && transfer->channel == 5) {
            auto& dma = peripherals.getDMA();
            // Preserve the firmware's DDR5 request separately from the live cursor.
            // Mode 1 holds off the external effects and rejects DMA0 during the clear.
            if (value == clearControl && dma5DestinationWrite == externalBase &&
                dma.getDSR(5) == clearSource && dma.getDCO(5) == clearCount &&
                transfer->writtenBits == 0 && transfer->data == 0) {
                // This sample belongs to the model's duplicate check.
                servicingWords = true;
                const auto source = peripherals.getDSP().memory().get(MemArea_Y, clearSource);
                servicingWords = false;
                if (source == 0) {
                    if (traceClearRequests)
                        requests.push_back({cycle, bulkCycles[0], bulkCycles[1], transfer->wordsLeft});
                    dma.setDDR(5, transfer->destination);
                    dma5DestinationWrite.reset();
                    return true;
                }
            }
        }
        std::cerr << "DMA" << channel << " launch while DMA" << lastChannel
                  << " is " << (transfer ? "active" : "pending") << " at DSP cycle " << cycle << '\n';
        if (channel == 5 && transfer && transfer->channel == 5) {
            std::cerr << "DMA5 started at DSP cycle " << transfer->startCycle
                      << ", expected completion at " << bulkCycles[1]
                      << ", words remaining " << transfer->wordsLeft << '\n';
        }
        fail("mode-1 descriptors must not overlap");
    }
    lastChannel = channel;
    if (value != (lastChannel == 0 ? 0x982245 : clearControl))
        fail("unexpected channel control word");
    if (channel == 5)
        dma5DestinationWrite.reset();
    controls[lastChannel] = value;
    // The core calls the write before charging the MOVEP cycles. Start the
    // transfer at the boundary after the instruction has retired.
    launchPending = true;
    return true;
}

bool Mode1Dma::observeMemory(TWord address, std::optional<TWord> value) {
    if (servicingWords || !transfer || transfer->channel != 5)
        return false;
    const bool source = address == clearSource;
    const bool changesSource = source && (value.value_or(0) & 0xffffff);
    if (dma5Mode == Dma5Mode::Audit) {
        const auto index = source ? (!value ? 0 : changesSource ? 2 : 1) : value ? 4 : 3;
        ++observers[index];
    }
    if (!batchingClear() || (source && !changesSource))
        return false;

    // Called before an observable SRAM access or source change.
    advance();
    if (!changesSource || !transfer)
        return false;
    auto& job = *transfer;
    // The next word may already have sampled zero before the source changes.
    job.sourceSampled = cycle >= job.nextWrite - job.wordClocks + job.readClocks;
    job.batched = false;
    return true;
}

bool Mode1Dma::packedSram() {
    if (!sramPacked.has_value()) {
        const auto aar0 = peripherals.read(M_AAR0, Nop);
        const auto aar1 = peripherals.read(M_AAR1, Nop);
        const auto packing = 1 << M_BPAC;
        if ((aar0 & ~packing) != 0x240635 || (aar1 & ~packing) != 0x200331 ||
            ((aar0 ^ aar1) & packing) || peripherals.read(XIO_BCR, Nop) != 0x0124a5)
            fail("unexpected SRAM configuration");
        sramPacked = (aar1 & packing) != 0;
    }
    return *sramPacked;
}

void Mode1Dma::launch(unsigned channel) {
    const auto& dma = peripherals.getDMA();
    const auto src = dma.getDSR(channel);
    const auto dst = dma.getDDR(channel);
    const auto count = dma.getDCO(channel);
    const bool bulk = channel == 5;
    const bool singleWord = count == 0 && ((external(src) && dst < 0x300) ||
                                           (external(dst) && src < 0x300));
    const bool stateClear = src == clearSource && dst == externalBase && count == clearCount;
    if (!(bulk ? stateClear : singleWord)) {
        std::cerr << "DMA" << channel << " descriptor: source 0x" << std::hex << src
                  << ", destination 0x" << dst << ", count 0x" << count << std::dec << '\n';
        fail("unexpected mode-1 DMA descriptor");
    }

    // Both SRAM areas insert the same waits and the firmware changes their
    // byte packing together. The board peer represents packed words in Y.
    if (packedSram() == bulk)
        fail("unexpected SRAM packing for DMA channel");

    const auto externalClocks = sramAccessClocks * (bulk ? 1 : 3);
    const auto readClocks = external(src) ? externalClocks : 1;
    const auto wordClocks = externalClocks + 1;
    transfer = Transfer{channel, src, dst, count + 1, 0, readClocks, wordClocks,
                        cycle, cycle + wordClocks};
    if (bulk) {
        bulkCycles = {cycle, cycle + uint64_t(wordClocks) * (count + 1)};
        if (traceClearRequests)
            requests.push_back({cycle, bulkCycles[0], bulkCycles[1], count + 1});
        auto& memory = peripherals.getDSP().memory();
        const auto backing = memory.hasMmuSupport() ? MemArea_Y : MemArea_P;
        transfer->batched = dma5Mode == Dma5Mode::Batch &&
            memory.getBridgedMemoryAddress() == externalBase && dst + count < memory.size(backing) &&
            memory.get(MemArea_Y, src) == 0;
    }
    launchPending = false;
}

uint64_t Mode1Dma::advance(uint64_t deadline) {
    const auto coreCycles = peripherals.getDSP().getCycles() - cycleOrigin;
    cycle = std::max(coreCycles + idleCycles, deadline);
    idleCycles = cycle - coreCycles;
    using Clock = std::chrono::steady_clock;
    const bool measureTransfer = profileTransfers && (launchPending ||
        (transfer && (transfer->batched ? transfer->nextWrite : nextTransition()) <= cycle));
    const auto start = measureTransfer ? Clock::now() : Clock::time_point{};
    if (launchPending)
        launch(lastChannel);
    if (!transfer)
        return cycle;

    auto& job = *transfer;
    auto& memory = peripherals.getDSP().memory();
    const auto wordsBefore = job.wordsLeft;
    if (job.batched) {
        if (cycle >= job.nextWrite) {
            // Materialize only writes due at this boundary. The backing store
            // is the same one Memory::set would use for this bridged range.
            const auto count = static_cast<Word>(std::min<uint64_t>(job.wordsLeft,
                1 + (cycle - job.nextWrite) / job.wordClocks));
            const auto backing = memory.hasMmuSupport() ? MemArea_Y : MemArea_P;
            std::fill_n(memory.getMemAreaPtr(backing) + job.destination, count, 0);
            job.wordsLeft -= count;
            job.destination += count;
            job.nextWrite += uint64_t(count) * job.wordClocks;
            peripherals.getDMA().setDDR(5, job.destination);
            ++batches[0];
            batches[1] += count;
        }
    } else {
        const bool observed = dma5Mode != Dma5Mode::PerWord && job.channel == 5;
        if (observed)
            servicingWords = true;
        while (job.wordsLeft) {
            const auto readCycle = job.nextWrite - job.wordClocks + job.readClocks;
            if (cycle < readCycle)
                break;
            if (!job.sourceSampled) {
                job.data = memory.get(MemArea_Y, job.source);
                job.sourceSampled = true;
            }
            if (cycle < job.nextWrite)
                break;
            if (!memory.set(MemArea_Y, job.destination, job.data))
                fail("destination write failed");
            job.sourceSampled = false;
            --job.wordsLeft;
            job.nextWrite += job.wordClocks;
            if (job.channel == 5) {
                job.writtenBits |= job.data;
                peripherals.getDMA().setDDR(job.channel, ++job.destination);
            }
        }
        if (observed)
            servicingWords = false;
    }
    const auto index = job.channel == 5 ? 1 : 0;
    const auto wordsWritten = wordsBefore - job.wordsLeft;
    if (job.wordsLeft == 0) {
        controls[job.channel] &= ~dmaEnable;
        transfer.reset();
    }
    if (measureTransfer) {
        transferNs[index] += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        writes[index] += wordsWritten;
    }
    return cycle;
}

} // namespace pod
