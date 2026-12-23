#include "mode1_jit.h"

#include "dsp56kEmu/dsp.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace pod {
using namespace dsp56k;

namespace {

// Half-open P ranges from the mode-1 disassembly. These spans use internal
// X/Y, leave interrupt priority alone and exclude the three traced stores.
// Vector entries, DO/RTI, peripheral accesses and calls stay interpreted.
struct Span { TWord start, end; bool sampleOk = false; };
constexpr Span spans[]{
    {0x09e, 0x0a1},
    // The DO ends at $a7. Keep that store interpreted for the gain trace.
    {0x0a3, 0x0a7}, {0x0b1, 0x0bb}, {0x0bd, 0x0ce},
    {0x0d1, 0x0d8}, {0x0dc, 0x0e2}, {0x0ef, 0x0f2}, {0x0f2, 0x0ff},
    {0x101, 0x115}, {0x119, 0x127}, {0x132, 0x136}, {0x141, 0x145},
    {0x149, 0x157}, {0x15e, 0x16c}, {0x16f, 0x18b}, {0x18d, 0x190},
    {0x192, 0x19a}, {0x19c, 0x1a2}, {0x1a6, 0x1a8}, {0x1ad, 0x1c0},
    {0x1c2, 0x1ca}, {0x1d0, 0x1d2}, {0x1d9, 0x1dc}, {0x1df, 0x1e2},
    {0x1e2, 0x1eb}, {0x1ed, 0x1f6}, {0x1f8, 0x200}, {0x200, 0x205},
    {0x207, 0x210}, {0x211, 0x217}, {0x219, 0x237}, {0x239, 0x23e},
    {0x242, 0x24c}, {0x253, 0x25c}, {0x25e, 0x269}, {0x269, 0x276},
    {0x286, 0x291}, {0x291, 0x297}, {0x298, 0x2a0},
    {0x2aa, 0x2c4}, {0x2cc, 0x2d1}, {0x2d1, 0x2d6}, {0x2da, 0x2e1},
    {0x2e1, 0x2e6}, {0x2e8, 0x2f0}, {0x2f6, 0x306}, {0x308, 0x30e},
    {0x313, 0x31a}, {0x320, 0x32a}, {0x32c, 0x330}, {0x330, 0x335},
    {0x337, 0x343}, {0x352, 0x367}, {0x369, 0x374}, {0x376, 0x380},
    {0x389, 0x3a2}, {0x3a4, 0x3a8}, {0x3aa, 0x3ad}, {0x3ae, 0x3b6},
    {0x3b8, 0x3c3}, {0x3cb, 0x3d6}, {0x3e0, 0x3e9},
    // The inner DO sets LA to $3f1. The store at $3f2 runs after the loop.
    {Mode1Jit::springLoopStart, 0x3f2},
    {0x3f3, 0x3f9}, {0x3fb, 0x3ff}, {0x3ff, 0x406}, {0x406, 0x425},
    {0x429, 0x42c}, {0x430, 0x43f}, {0x44e, 0x454},
    {0x45c, 0x466}, {0x467, 0x477}, {0x478, 0x47f}, {0x486, 0x48a, true}, // a,y:(r3) is the only write; $487-$489 only read.
    // The immediate REP and its ADD can fit after the previous DMA0 stage.
    {Mode1Jit::dma0AddressRepeat, 0x48c},
};

[[noreturn]] void fail(const char* message, TWord pc) {
    std::cerr << "Mode-1 recompiler: " << message << " at P:$" << std::hex << pc << '\n';
    std::exit(1);
}

} // namespace

Mode1Jit::Mode1Jit(DSP& dsp) : dsp(dsp), firstInstruction(dsp.getInstructionCounter()) {
#if (defined(HAVE_X86_64) || defined(HAVE_ARM64)) && defined(DSP56K_FORCE_INTERPRETER)
    for (const auto& [start, end, sampleOk] : spans) {
        auto& block = blocks[start];
        block.end = end;
        block.sampleOk = sampleOk;
        unsigned repeat = 1;
        for (auto pc = start; pc < end;) {
            const auto op = dsp.memory().get(MemArea_P, pc);
            Instruction a, b;
            dsp.opcodes().getInstructionTypes(op, a, b);
            const auto flags = Opcodes::getFlags(a, b);
            const auto length = Opcodes::getOpcodeLength(op, a, b);
            if (!length || pc + length > end || dsp.opcodes().writesToPMemory(op) ||
                (flags & (OpFlagBranch | OpFlagPopPC | OpFlagDo | OpFlagRepDynamic)))
                fail("invalid audio span", pc);
            block.last = pc;
            ++block.decoded;
            block.instructions += repeat;
            block.cycles += repeat * std::clamp(dsp.calcOpcodeCycles(pc), 1u, 255u);
            repeat = a == Rep_xxx ? getFieldValue<Rep_xxx, Field_hhhh, Field_iiiiiiii>(op) : 1;
            if (!repeat)
                fail("zero REP count in audio span", pc);
            pc += length;
        }
        if (repeat != 1)
            fail("audio span ends before the repeated instruction", start);
    }

    auto& jit = dsp.getJit();
    jit.getTrampoline().generateCode();
    JitConfig config;
    config.linkJitBlocks = false;
    config.dynamicFastInterrupts = true;
    config.trackVolatilePMemory = false;
    const auto blockConfig = config;
    config.getBlockConfig = [this, blockConfig](TWord pc) {
        auto bounded = blockConfig;
        // Before the cabinet coefficients arrive M1 is zero (reverse carry).
        bounded.aguSupportBitreverse = pc == 0x211;
        bounded.maxInstructionsPerBlock = cyclesAt(pc) ? blocks[pc].decoded : 1;
        return bounded;
    };
    jit.setConfig(config);
    jit.checkModeChange();
    for (const auto& span : spans)
        jit.create(span.start, false);

    // The cabinet, swell and Flanger temporarily make M1 modulo-addressed.
    // Warm the affected entries in that addressing mode before timing.
    const auto m1 = dsp.regs().m[1];
    dsp.writeReg(Reg_M1, TReg24(0x1ff));
    jit.checkModeChange();
    for (const auto pc : {0x211, 0x298, 0x2f6, 0x308, 0x313, 0x478})
        jit.create(pc, false);
    dsp.writeReg(Reg_M1, m1);
    jit.checkModeChange();
#else
    throw std::runtime_error("Bounded JIT requires an x86-64 interpreter build");
#endif
}

Mode1Jit::~Mode1Jit() {
    auto& jit = dsp.getJit();
    jit.setConfig(JitConfig{});
}

// Selects the generated code for the addressing mode at this entry. The mode follows from the
// eight address modifiers and a few bits of SR, and deriving it costs more than most spans do,
// so it is derived again only once one of those has changed. The DSP's entry table belongs to
// the code of one mode: comparing it too covers a mode that the emulator selected by itself in
// between, at a reset or after a block that changes the mode.
void Mode1Jit::selectMode() {
    const auto& regs = dsp.regs();
    const auto status = regs.sr.toWord() & JitDspMode::SrModeChangeRelevantBits;
    static_assert(sizeof regs.m == sizeof modeModifiers);
    if (dsp.getJitEntries() == modeEntries && status == modeStatus &&
        std::memcmp(regs.m.data(), modeModifiers.data(), sizeof modeModifiers) == 0)
        return;
    dsp.getJit().checkModeChange();
    modeEntries = dsp.getJitEntries();
    modeStatus = status;
    for (std::size_t i = 0; i < modeModifiers.size(); ++i)
        modeModifiers[i] = regs.m[i].toWord();
}

Mode1Jit::Word Mode1Jit::execute(Word pc) {
    const auto& block = blocks[pc];

    // Finish flags written by the interpreter.
    dsp.getSR();
    selectMode();
    const auto start = dsp.getCycles();
    const auto count = dsp.getInstructionCounter();
    dsp.execJit();
    if (dsp.getPC().var != block.end || dsp.getInstructionCounter() - count != block.instructions ||
        dsp.getCycles() - start != block.cycles) {
        std::cerr << "Expected end P:$" << std::hex << block.end << ", got P:$" << dsp.getPC().var
                  << std::dec << ", instructions " << dsp.getInstructionCounter() - count << '/' << block.instructions
                  << ", cycles " << dsp.getCycles() - start << '/' << block.cycles << '\n';
        fail("generated block disagreed with the interpreter bounds", pc);
    }
    ++executions;
    instructions += block.instructions;
    return block.last;
}

std::uint64_t Mode1Jit::dspInstructions() const {
    return dsp.getInstructionCounter() - firstInstruction;
}

} // namespace pod
