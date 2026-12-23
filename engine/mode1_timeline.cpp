#include "mode1_timeline.h"

#include "dsp56kEmu/dsp.h"
#include "dsp56kEmu/interrupts.h"
#include "dsp56kEmu/peripherals.h"
#include "mode1_dma.h"
#include "timeline_interrupts.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <utility>

namespace pod {
using namespace dsp56k;

namespace {
constexpr TWord idle = 0x50;
constexpr unsigned maskShift = 8;
constexpr TWord interruptMask = 3 << maskShift;
constexpr TWord receiveFull = 1 << SHI::HCSR_HRFF;
constexpr TWord receiveNotEmpty = 1 << SHI::HCSR_HRNE;
constexpr TWord dma0ReadWait = 0x48f;
constexpr std::uint64_t statsInterval = 1u << 24; // interpreted instructions between reports
constexpr std::array<TWord, 8> shiWaits{0x5e, 0x63, 0x6a, 0x6f, 0x73, 0x7a, 0x7f, 0x86};
constexpr std::array<TWord, 10> dma0Waits{0x310, 0x349, 0x374, 0x386, 0x3c9, 0x427, 0x42e, 0x44c, 0x482, dma0ReadWait};
constexpr auto dma0WaitAt = [] {
    std::array<bool, dma0Waits.back() + 1> lookup{};
    for (const auto pc : dma0Waits)
        lookup[pc] = true;
    return lookup;
}();

bool isShiWait(TWord pc) {
    return std::ranges::find(shiWaits, pc) != shiWaits.end();
}

[[noreturn]] void fail(const char* message, TWord detail) {
    std::cerr << "Mode-1 timeline: " << message << " (" << std::hex << detail << ")\n";
    std::exit(1);
}

} // namespace

Mode1Timeline::Mode1Timeline(DSP& dsp, Peripherals56362& peripherals, Mode1Dma& dma,
                             Stereo& input, const Stereo& output, bool collectTrace, bool useJit,
                             bool profileExecution, std::function<void()> resetDsp,
                             std::function<Word(Word)> bootWord)
    : dsp(dsp), peripherals(peripherals), shi(peripherals.getSHI()), dma(dma),
      input(input), output(output), trace(collectTrace), jit(useJit), profileExecution(profileExecution),
      resetDsp(std::move(resetDsp)), bootWord(std::move(bootWord)) {
    statsPath = std::getenv("KBEAN_JIT_STATS");
    if (statsPath && *statsPath) {
        stats = true;
        nextStatsReport = statsInterval;
        statsStart = std::chrono::steady_clock::now();
    } else {
        statsPath = nullptr;
    }
}

void Mode1Timeline::run(ReadEvent inputEvent, Respond outputReply, bool coldStart) {
    if (coldStart) {
        idlePc = dsp.getPC().var;
        resetHeld = waitingForImage = true;
        alignCodec = true;
    } else {
        if (dsp.getPC().var != idle)
            fail("start requires the warmed mode-1 idle state", dsp.getPC().var);
        dsp.execDefaultPreventInterrupt(); // Retire the bookkeeping after the last bootstrap RTI.
        if (dsp.hasPendingInterrupts() || (shi.read(SHI::HCSR) & 0x3fff) != 0x1189)
            fail("unexpected interrupt or SHI state at startup", shi.read(SHI::HCSR));
        if (jit)
            initializeRecompiler();
    }
    dma.enable();
    TimelineHooks::LoopBlock loopBlock;
    if (jit)
        loopBlock = [this](Word loopLast) { return tryJit(loopLast); };
    readEvent = std::move(inputEvent);
    respond = std::move(outputReply);
    auto* debugger = TimelineDebugger::of(dsp.getDebugger());
    if (!debugger)
        fail("the timeline requires the DSP's timeline debugger", dsp.getPC().var);
    const TimelineHooks hooks(*debugger, [this](TWord vector) { queueInterrupt(vector); }, std::move(loopBlock),
                              loopMask.data(), loopMask.size());
    boundary(idlePc);
    if (spiActive)
        fail("timeline ended with chip select active", dsp.getPC().var);
}

void Mode1Timeline::initializeRecompiler() {
    for (auto pc : shiWaits) {
        if (dsp.memory().get(MemArea_P, pc) != 0x019191 || dsp.memory().get(MemArea_P, pc + 1) != pc)
            fail("expected a self-branch on an empty SHI receive FIFO", pc);
    }
    for (auto pc : dma0Waits) {
        if (dsp.memory().get(MemArea_P, pc) != 0x0ab480 || dsp.memory().get(MemArea_P, pc + 1) != pc)
            fail("expected a self-branch on a busy DMA0 channel", pc);
    }
    recompiler.emplace(dsp);
    for (Word pc = 0; pc < loopMask.size(); ++pc)
        loopMask[pc] = recompiler->cyclesAt(pc) != 0;
    for (const auto pc : shiWaits)
        loopMask[pc] = 1;
    for (const auto pc : dma0Waits)
        loopMask[pc] = 1;
}

const std::array<uint64_t, 2>& Mode1Timeline::dmaClearCycles() const {
    return dma.clearCycles();
}

const std::array<uint64_t, 7>& Mode1Timeline::dmaClearObservers() const {
    return dma.clearObservers();
}

const std::array<uint64_t, 2>& Mode1Timeline::dmaClearBatches() const {
    return dma.clearBatches();
}

const std::vector<std::array<uint64_t, 4>>& Mode1Timeline::dmaClearRequests() const {
    return dma.clearRequests();
}

uint64_t Mode1Timeline::dmaTransferNs() const {
    return dma.profiledTransferNs();
}

Mode1Timeline::Profile Mode1Timeline::executionProfile() const {
    const auto [blocks, compiled, total, polls] = recompiler
        ? jitCounts() : std::array<uint64_t, 4>{0, 0, instructionsBeforeReset + dsp.getInstructionCounter(), 0};
    const auto& [dma0Ns, dma5Ns] = dma.profiledChannelNs();
    const auto& [dma0Writes, dma5Writes] = dma.profiledWrites();
    return {total, compiled, polls, blocks, jitDeadlineRejections[0], jitDeadlineRejections[1],
            jitDeadlineRejections[2], boundaryCalls, dma0Ns, dma5Ns, dma0Writes, dma5Writes, springJitLoops,
            skippedDma0Polls, dma0RepeatBlocks};
}

Mode1Timeline::Word Mode1Timeline::tryJit(std::optional<Word> loopLast) {
    if (!recompiler || idlePc != idle || booting()) {
        tryOutcomes[0] += stats;
        return 0;
    }
    watchHeldRequest();
    const auto pc = dsp.getPC().var;
    // An interpreted DO needs to observe the fetch of its last instruction.
    const auto cycles = recompiler->cyclesAt(pc, loopLast);
    if (!cycles) {
        tryOutcomes[1] += stats;
        if (activeVector == Vba_SHI_Receive_FIFO_Not_Empty && isShiWait(pc))
            advanceShiWait(pc);
        else if (pc < dma0WaitAt.size() && dma0WaitAt[pc] && loopLast != pc)
            advanceDma0Wait(pc);
        return 0;
    }

    // The last boundary may already have established a deadline for the
    // entire span. Use the current core clock, which has advanced since then.
    // A batched DMA5 clear can have visible writes before its final deadline.
    if (!checkAt || dma.pendingLaunch() || dma.batchingClear() ||
        dma.cycleAt(dsp.getCycles()) + cycles > checkAt) {
        boundary(pc);
        // The effects between the DTD5 test and the output may access SRAM.
        // Their entry is bypassed while DMA5 is active. Keep them interpreted
        // if a clear is ever active inside that region.
        if (dma.batchingClear() && pc >= 0x2a6 && pc < 0x430) {
            tryOutcomes[2] += stats;
            return 0;
        }
        const auto eventDue = next ? next->due : UINT64_MAX;
        // Spans make no peripheral access, so the DSTR status flip is unobservable inside one.
        const auto dmaDue = recompiler->allowsDmaSampleInside(pc) ? dma.nextTransitionAfterSourceSample()
                                                                  : dma.nextMemoryTransition();
        if (std::min(eventDue, dmaDue) < dma.currentCycle() + cycles) {
            tryOutcomes[3] += stats;
            if (profileExecution || stats) {
                // Give ties to the board event, which also bounds the block.
                const auto index = eventDue <= dmaDue ? 0 : dma.scheduledChannel() == 5 ? 2 : 1;
                ++jitDeadlineRejections[index];
            }
            return 0;
        }
    }

    // Due interrupts have been arbitrated. A request that remains pending
    // cannot become eligible inside these blocks, which preserve the mask.
    tryOutcomes[4] += stats;
    if (profileExecution || stats) {
        springJitLoops += pc == Mode1Jit::springLoopStart;
        dma0RepeatBlocks += pc == Mode1Jit::dma0AddressRepeat;
    }
    return recompiler->execute(pc);
}

void Mode1Timeline::advanceShiWait(Word pc) {
    boundary(pc);
    if (!next || (shi.read(SHI::HCSR) & receiveNotEmpty))
        return;

    // HCSR reads leave the FIFO intact. A failed JCLR returns to the same
    // PC with registers unchanged. Account for each failed poll up to
    // the first instruction boundary at or after the next deadline.
    const auto delta = std::min(next->due, dma.nextTransition()) - dma.currentCycle();
    skippedShiPolls += skipWaitPolls(pc, delta);
}

void Mode1Timeline::advanceDma0Wait(Word pc) {
    const auto now = dma.cycleAt(dsp.getCycles());
    if (now < checkAt) {
        if (!dma.pendingLaunch() && dma.dma0Busy())
            skippedDma0Polls += skipWaitPolls(pc, checkAt - now);
        return;
    }
    if (pc != dma0ReadWait || checkAt || !next || (!codec && !receiveRequested) ||
        dma.pendingLaunch() || !dma.dma0Busy())
        return;

    const auto due = std::min(next->due, dma.nextTransition());
    if (now >= due)
        return;
    // A pending interrupt suppresses the general checkpoint because arbitrary
    // instructions can lower the mask. Failed JCLR polls leave it unchanged.
    // The mask bits are in MR, outside the lazily evaluated condition codes.
    const auto mask = (dsp.regs().sr.var & interruptMask) >> maskShift;
    if (mask != 3) {
        const auto priorities = peripherals.read(XIO_IPRP, Nop);
        if ((codec && (priorities & 3) > mask) || (receiveRequested && ((priorities >> 2) & 3) > mask))
            return;
    }
    skippedDma0Polls += skipWaitPolls(pc, due - now);
}

Mode1Timeline::Word Mode1Timeline::skipWaitPolls(Word pc, uint64_t cyclesUntilDeadline) {
    const auto cycles = dsp.getOpcodeCycles(pc);
    const auto polls = static_cast<TWord>((cyclesUntilDeadline + cycles - 1) / cycles);
    dsp.fastForward(polls, polls * cycles);
    return polls;
}

// Called before every instruction and span. The mask bits are in MR, outside the lazily
// evaluated condition codes, and spans change neither them nor the priorities.
void Mode1Timeline::watchHeldRequest() {
    if (held && ((dsp.regs().sr.var & interruptMask) != heldMask || dma.prioritiesWritten()))
        checkAt = 0;
}

void Mode1Timeline::boundary(Word pc) {
    if (profileExecution)
        ++boundaryCalls;
    const bool idleBoundary = !activeVector && pc == idlePc;
    // Preserve the interpreter's call stack while waiting for the next deadline.
    for (;;) {
        if (idleBoundary)
            pc = idlePc;
        if (!activeVector && resetPending) {
            instructionsBeforeReset += dsp.getInstructionCounter();
            resetDsp();
            dma.afterBoardReset();
            resetPending = false;
            receiveRequested = false;
        }
        if (!next && !closed) {
            next = readEvent();
            closed = !next;
            if (next) {
                if (next->due < lastEvent)
                    fail("expected a monotonic timestamped event", pc);
                lastEvent = next->due;
            }
        }

        const auto cycle = dma.advance();
        if (next && next->due <= cycle) {
            const auto event = *next;
            next.reset();
            deliver(event, pc, cycle);
        } else if (!booting() && (codec || receiveRequested) && dispatch(pc, cycle)) {
            continue;
        } else if (pc == idlePc && next) {
            dma.advance(next->due);
        } else {
            if (closed && isShiWait(pc))
                fail("timeline ended in an incomplete SHI transaction", pc);
            if (recompiler) {
                // A request that the mask has just held back stays held until an instruction changes
                // the mask or the priorities, or until the next event. watchHeldRequest() looks for
                // the first two before every instruction, so the checkpoint can stand meanwhile.
                const bool requested = codec || receiveRequested;
                held = requested && !booting();
                if (held) {
                    heldMask = dsp.regs().sr.var & interruptMask;
                    dma.clearPrioritiesWritten();
                }
                checkAt = next && (!requested || held) ? std::min(next->due, dma.nextTransition()) : 0;
            }
            return;
        }
    }
}

bool Mode1Timeline::ready() const {
    // HCSR configures receive and transmit handshaking together. At the
    // word boundary both the one-word receive FIFO and HTX must be ready.
    if (booting())
        return !resetHeld && !resetPending && !spiActive;
    return !spiActive && !(shi.read(SHI::HCSR) & receiveFull) && shi.hasTxData();
}

void Mode1Timeline::deliver(const Event& event, Word pc, uint64_t cycle) {
    Reply reply{};
    switch (event.operation) {
    case Operation::slot: {
        const bool even = !(slots & 1);
        if (booting() || event.due < codecReadyCycle || (alignCodec && !even)) {
            ++slots;
            ++completedSlots;
            reply.hasPcm = !even;
            break;
        }
        alignCodec = false;
        if (codec)
            fail("unserviced codec receive slot at next deadline", pc);
        if (even)
            input = event.input;
        codec = CodecRequest{event.due, 0, slots++};
        auto& esai = peripherals.getEsai();
        esai.execTX();
        esai.execRX();
        if (!codec->vector)
            fail("codec slot did not request an interrupt", pc);
        if (!even) {
            reply.pcm = output;
            reply.hasPcm = true;
            if (event.data) {
                // Mode 1's pre-gate peak meter and the original ARM's clip threshold.
                constexpr Word meter = 0x12e, clipThreshold = 0x79999a;
                reply.value = dsp.memory().get(MemArea_X, meter) >= clipThreshold;
                if (reply.value)
                    dsp.memory().set(MemArea_X, meter, 0);
            }
        }
        break;
    }
    case Operation::ready:
        reply.value = ready();
        break;
    case Operation::start:
        if (!ready())
            fail("SPI word started before HREQ", pc);
        spiActive = true;
        outgoing = booting() ? 0 : shi.peekTx();
        reply.value = outgoing;
        break;
    case Operation::byte:
        reply.value = exchangeByte(event, pc, cycle);
        break;
    case Operation::word:
        if (bytes || event.data > 0xffffff)
            fail("expected an assembled SPI word", pc);
        completeWord(event.data, event.due, pc, cycle);
        break;
    case Operation::probe:
        break;
    case Operation::traceFeedback:
        traceFeedback = true;
        break;
    case Operation::reset:
        if (!resetDsp || !bootWord || spiActive)
            fail("unexpected DSP reset request", pc);
        resetHeld = event.data != 0;
        if (resetHeld) {
            waitingForImage = true;
            resetPending = true;
            alignCodec = true;
            if (codec) {
                codec.reset();
                ++completedSlots;
            }
        }
        break;
    }
    respond(reply);
}

std::uint8_t Mode1Timeline::exchangeByte(const Event& event, Word pc, uint64_t cycle) {
    if (!spiActive || event.data > 0xff)
        fail("unexpected SPI byte", pc);
    const auto reply = static_cast<std::uint8_t>(outgoing >> (16 - 8 * bytes));
    incoming = (incoming << 8) | event.data;
    if (++bytes == 3)
        completeWord(incoming, event.due, pc, cycle);
    return reply;
}

void Mode1Timeline::completeWord(Word value, uint64_t due, Word pc, uint64_t cycle) {
    if (!spiActive)
        fail("SPI word completed before chip select", pc);
    receiveDue = due;
    if (waitingForImage) {
        loadingImage = true;
        const auto entry = bootWord(value);
        loadingImage = false;
        if (entry) {
            idlePc = entry;
            codecReadyCycle = dma.advance();
            waitingForImage = false;
            if (jit && !recompiler && idlePc == idle)
                initializeRecompiler();
        }
    } else if (!shi.hasTxData() || shi.exchange(value) != outgoing || !receiveRequested) {
        fail("SHI word did not complete with the latched transmit data", pc);
    }
    if (trace)
        words.push_back({due, cycle, pc, activeVector, value, outgoing});
    spiActive = false;
    bytes = 0;
    incoming = 0;
}

void Mode1Timeline::queueInterrupt(Word vector) {
    if (held)
        checkAt = 0; // Arbitrate the new request at the next instruction, as with no checkpoint.
    if (vector == Vba_SHI_Receive_FIFO_Not_Empty) {
        receiveRequested = true;
    } else if (codec && !codec->vector && vector >= Vba_ESAI_Receive_Data &&
               vector <= Vba_ESAI_Receive_Data_With_Exception_Status) {
        codec->vector = vector;
    } else {
        fail("unexpected peripheral interrupt", vector);
    }
}

bool Mode1Timeline::dispatch(Word pc, uint64_t cycle) {
    const auto priorities = peripherals.read(XIO_IPRP, Nop);
    const unsigned esaiLevel = priorities & 3;
    const unsigned shiLevel = (priorities >> 2) & 3;
    const unsigned mask = (dsp.getSR().toWord() & interruptMask) >> maskShift;
    const bool esaiPending = codec && esaiLevel > mask;
    // HRNE is a level. A word consumed by the already-running SHI handler
    // withdraws the request before the next arbitration.
    const bool shiPending = receiveRequested && shiLevel > mask && (shi.read(SHI::HCSR) & receiveNotEmpty);
    if (esaiPending && (!shiPending || esaiLevel >= shiLevel)) {
        const auto request = *codec;
        codec.reset();
        const auto index = request.slot & 1;
        const auto expected = input[index];
        if (request.slot != completedSlots++)
            fail("DSP codec requests arrived out of order", request.vector);
        handle(request.vector, pc, esaiLevel, request.due, cycle);
        if (dsp.memory().get(MemArea_X, index) != expected)
            fail("DSP did not consume the expected codec word", request.vector);
    } else if (shiPending) {
        receiveRequested = false;
        handle(Vba_SHI_Receive_FIFO_Not_Empty, pc, shiLevel, receiveDue, cycle);
        // After the final HTX store, a nested ESAI handler can run long enough for
        // the next command to arrive before RTI. An unread word keeps HRNE asserted.
        receiveRequested = (shi.read(SHI::HCSR) & receiveNotEmpty) != 0;
    } else {
        return false;
    }
    return true;
}

void Mode1Timeline::handle(Word vector, Word resume, unsigned priority, uint64_t due, uint64_t cycle) {
    const auto before = dsp.getSR().toWord();
    const auto& regs = dsp.regs();
    const auto stack = regs.sc.var;
    const auto la = regs.la.var;
    const auto lc = regs.lc.var;
    const std::array addressState{regs.r[5].toWord(), regs.n[5].toWord(), regs.m[5].toWord()};
    const auto parent = activeVector;
    const auto index = interrupts.size();
    if (trace)
        interrupts.push_back({due, cycle, vector, resume, parent, 0});
    activeVector = vector;
    enteringVector = true;
    dsp.execInterrupt(vector);
    enteringVector = false;
    if (regs.sc.var != stack + 1)
        fail("expected a long interrupt vector", vector);
    dsp.writeReg(Reg_SR, TReg24((dsp.getSR().toWord() & ~interruptMask) | (priority << maskShift)));
    do {
        // Only the marked PCs give tryJit anything to do. The statistics count every attempt.
        const auto pc = dsp.getPC().var;
        if (!jit || !(stats || (pc < loopMask.size() && loopMask[pc])) || !tryJit())
            dsp.execInterpreter();
    } while (dsp.getPC().var != resume);
    if (regs.sc.var != stack || regs.la.var != la || regs.lc.var != lc || dsp.getSR().toWord() != before)
        fail("RTI did not restore the interrupted context", resume);
    if (parent == Vba_SHI_Receive_FIFO_Not_Empty &&
        addressState != std::array{regs.r[5].toWord(), regs.n[5].toWord(), regs.m[5].toWord()})
        fail("ESAI changed the SHI address registers", resume);
    const auto end = dma.advance();
    if (trace)
        interrupts[index][5] = end;
    activeVector = parent;
}

void Mode1Timeline::onExec(Word pc) {
    if (enteringVector || loadingImage)
        return;
    if (stats) {
        ++interpretedPcs[std::min<Word>(pc, interpretedPcs.size() - 1)];
        if (++interpreted >= nextStatsReport) {
            nextStatsReport += statsInterval;
            writeJitStats();
        }
    }
    watchHeldRequest();
    if (!checkAt || dma.pendingLaunch() || dma.cycleAt(dsp.getCycles()) >= checkAt)
        boundary(pc);
    if (trace && idlePc == idle && pc == 0x72) {
        const auto address = dsp.regs().r[5].toWord();
        snapshots.push_back({dma.advance(), address, dsp.memory().get(MemArea_X, address)});
    }
}

void Mode1Timeline::writeJitStats() {
    std::ofstream out(statsPath, std::ios::trunc);
    if (!out)
        return;
    const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - statsStart).count();
    std::uint64_t total = instructionsBeforeReset + dsp.getInstructionCounter(), jitted = 0, executions = 0;
    if (recompiler) {
        const auto [blocks, compiled, all] = recompiler->counts();
        total = instructionsBeforeReset + all;
        jitted = compiled;
        executions = blocks;
    }
    out << std::fixed << std::setprecision(2);
    out << "wall seconds                 " << seconds << '\n'
        << "DSP instructions (total)     " << total << '\n'
        << "  run as JIT blocks          " << jitted << " (" << (total ? 100.0 * jitted / total : 0) << "%)\n"
        << "  run by the interpreter     " << interpreted << " (" << (total ? 100.0 * interpreted / total : 0) << "%)\n"
        << "JIT block executions         " << executions << '\n'
        << "DSP cycles                   " << dsp.getCycles() << '\n'
        << "tryJit calls: not ready/booting " << tryOutcomes[0] << ", no span at PC " << tryOutcomes[1]
        << ", DMA clear bypass " << tryOutcomes[2] << ", deadline rejected " << tryOutcomes[3]
        << ", entered " << tryOutcomes[4] << '\n'
        << "deadline rejections: board event " << jitDeadlineRejections[0] << ", DMA0 " << jitDeadlineRejections[1]
        << ", DMA5 " << jitDeadlineRejections[2] << '\n'
        << "skipped polls: SHI " << skippedShiPolls << ", DMA0 " << skippedDma0Polls << '\n'
        << "\ntop interpreted PCs (P:$addr count share-of-interpreted in-span?)\n";
    std::vector<unsigned> order(interpretedPcs.size());
    std::iota(order.begin(), order.end(), 0u);
    std::partial_sort(order.begin(), order.begin() + 40, order.end(),
                      [&](unsigned a, unsigned b) { return interpretedPcs[a] > interpretedPcs[b]; });
    for (unsigned i = 0; i < 40 && interpretedPcs[order[i]]; ++i) {
        const auto pc = order[i];
        out << "  " << std::hex << std::setw(4) << pc << std::dec << "  " << std::setw(12) << interpretedPcs[pc] << "  "
            << std::setw(6) << 100.0 * interpretedPcs[pc] / std::max<std::uint64_t>(interpreted, 1) << "%  "
            << (recompiler && recompiler->cyclesAt(pc) ? "span start" : "") << '\n';
    }
}

void Mode1Timeline::onXWrite(Word pc, Word address, Word value) {
    if (pc == 0x65 || pc == 0x88)
        writes.push_back({dma.advance(), pc, address, value});
    if (pc == 0xa7 && address == 0xe5)
        smooth.push_back({dma.advance(), dsp.memory().get(MemArea_X, 0xb),
                          dsp.memory().get(MemArea_X, 0xe4), value});
    if (traceFeedback && pc == 0x31a)
        feedback.push_back({dma.advance(), address, dsp.memory().get(MemArea_X, 0x105), value});
}

void Mode1Timeline::observeDmaMemory(Word address, std::optional<Word> value) {
    if (dma.observeMemory(address, value))
        checkAt = 0; // The next instruction must see the restored per-word deadline.
}

} // namespace pod
