// AArch64 baseline JIT for the wasm register IR (see WasmJit.hpp); the same design as the x86-64 backend.
// Registers: x19 = frame, x20 = memory base, x21 = memory size, x22 = JitContext; scratch x0-x3, x9-x17
// (never x18: the platform register on Apple and Windows). Floats in v0/v1 only (v8-v15 are callee-saved).
#include "WasmJit.hpp"
#include <algorithm>
#include <cstring>

namespace macro::wasm {

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(__wasm__)

using namespace jit;

namespace {

constexpr int FP = 19, MEMB = 20, MEMS = 21, CTX = 22, ZR = 31, SP = 31, IP0 = 16;
enum Cond : std::uint32_t { EQ = 0, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };

constexpr std::uint32_t kCtxMemBase = 0, kCtxMemSize = 8, kCtxStackEnd = 16, kCtxFuel = 24, kCtxEntrySp = 32, kCtxDepth = 40,
                        kCtxClock = 44, kCtxInterrupt = 48, kCtxGlobals = 56, kCtxTrap = 64;

struct Asm {
    std::vector<std::uint32_t> w;
    void I(std::uint32_t v) { w.push_back(v); }
    std::size_t Pos() const { return w.size(); } // in instructions

    void MovImm(int rd, std::uint64_t v, bool x = true) { // movz + movk
        bool first = true;
        for (int hw = 0; hw < (x ? 4 : 2); ++hw) {
            const std::uint32_t part = std::uint32_t((v >> (16 * hw)) & 0xffff);
            if (part == 0 && !(first && hw == (x ? 3 : 1))) { continue; }
            I((first ? (x ? 0xD2800000u : 0x52800000u) : (x ? 0xF2800000u : 0x72800000u)) | std::uint32_t(hw) << 21 | part << 5 | std::uint32_t(rd));
            first = false;
        }
        if (first) { I((x ? 0xD2800000u : 0x52800000u) | std::uint32_t(rd)); } // v == 0
    }
    void AddImm(int rd, int rn, std::uint64_t imm, bool x = true) {
        if (imm < 4096) { I((x ? 0x91000000u : 0x11000000u) | std::uint32_t(imm) << 10 | std::uint32_t(rn) << 5 | std::uint32_t(rd)); return; }
        MovImm(IP0, imm);
        I((x ? 0x8B000000u : 0x0B000000u) | std::uint32_t(IP0) << 16 | std::uint32_t(rn) << 5 | std::uint32_t(rd));
    }
    void SubImm(int rd, int rn, std::uint64_t imm, bool x = true, bool setFlags = false) {
        if (imm < 4096) { I((x ? (setFlags ? 0xF1000000u : 0xD1000000u) : (setFlags ? 0x71000000u : 0x51000000u)) | std::uint32_t(imm) << 10 | std::uint32_t(rn) << 5 | std::uint32_t(rd)); return; }
        MovImm(IP0, imm);
        I((x ? (setFlags ? 0xEB000000u : 0xCB000000u) : (setFlags ? 0x6B000000u : 0x4B000000u)) | std::uint32_t(IP0) << 16 | std::uint32_t(rn) << 5 | std::uint32_t(rd));
    }
    void Reg3(std::uint32_t base, int rd, int rn, int rm) { I(base | std::uint32_t(rm) << 16 | std::uint32_t(rn) << 5 | std::uint32_t(rd)); }
    void Mov(int rd, int rm, bool x = true) { Reg3(x ? 0xAA000000u : 0x2A000000u, rd, ZR, rm); }
    void Cmp(int rn, int rm, bool x) { Reg3(x ? 0xEB000000u : 0x6B000000u, ZR, rn, rm); }
    void CmpImm(int rn, std::uint32_t imm, bool x) { SubImm(ZR, rn, imm, x, true); }
    void Cset(int rd, Cond c) { I(0x1A9F07E0u | (std::uint32_t(c) ^ 1) << 12 | std::uint32_t(rd)); }
    // load / store with an unsigned scaled offset; falls back to a register offset (x16) when out of range
    void Mem(std::uint32_t immBase, std::uint32_t regBase, int size, int rt, int rn, std::uint32_t off) {
        if (off % std::uint32_t(size) == 0 && off / std::uint32_t(size) < 4096) {
            I(immBase | (off / std::uint32_t(size)) << 10 | std::uint32_t(rn) << 5 | std::uint32_t(rt));
        } else {
            MovImm(IP0, off);
            I(regBase | std::uint32_t(IP0) << 16 | std::uint32_t(rn) << 5 | std::uint32_t(rt));
        }
    }
    void Ldr(int rt, int rn, std::uint32_t off) { Mem(0xF9400000u, 0xF8606800u, 8, rt, rn, off); }
    void Ldr32(int rt, int rn, std::uint32_t off) { Mem(0xB9400000u, 0xB8606800u, 4, rt, rn, off); }
    void Str(int rt, int rn, std::uint32_t off) { Mem(0xF9000000u, 0xF8206800u, 8, rt, rn, off); }
    void Str32(int rt, int rn, std::uint32_t off) { Mem(0xB9000000u, 0xB8206800u, 4, rt, rn, off); }
    void LdrS(int vt, int rn, std::uint32_t off) { Mem(0xBD400000u, 0xBC606800u, 4, vt, rn, off); }
    void LdrD(int vt, int rn, std::uint32_t off) { Mem(0xFD400000u, 0xFC606800u, 8, vt, rn, off); }
    void StrD(int vt, int rn, std::uint32_t off) { Mem(0xFD000000u, 0xFC206800u, 8, vt, rn, off); }
    static std::uint32_t S(std::uint32_t slot) { return slot * 8; }
    void LoadSlot(int r, std::uint32_t slot) { Ldr(r, FP, S(slot)); }
    void LoadSlot32(int r, std::uint32_t slot) { Ldr32(r, FP, S(slot)); }
    void StoreSlot(std::uint32_t slot, int r) { Str(r, FP, S(slot)); }
    void CallAbs(const void* fn) { MovImm(IP0, std::uint64_t(reinterpret_cast<std::uintptr_t>(fn))); I(0xD63F0000u | std::uint32_t(IP0) << 5); }
    void Ret() { I(0xD65F03C0u); }
};

struct Fixup { std::size_t at; std::uint32_t target; int kind; }; // kind 0: B/BL (imm26), 1: B.cond / CBZ (imm19)

class Compiler {
public:
    Compiler(const Module& m, Asm& a) : m_mod(m), a(a) {}
    std::size_t trapCommon = 0;
    bool Function(const CompiledFunc& f, std::size_t& entry);
    std::vector<std::pair<std::size_t, std::uint32_t>> callFixups; // BL -> defined function index

private:
    const Module& m_mod;
    Asm& a;
    std::vector<std::size_t> m_irToNative;
    std::vector<Fixup> m_fixups;                               // IR branch targets
    std::vector<std::pair<std::size_t, Trap>> m_trapJumps;     // b.cond -> trap stub
    std::vector<std::size_t> m_ctxTrapJumps, m_w0TrapJumps;    // cbz/cbnz or b.cond
    struct TableFixup { std::size_t at, base; std::uint32_t target; };
    std::vector<TableFixup> m_tables;

    void TrapIf(Cond c, Trap t) { m_trapJumps.push_back({a.Pos(), t}); a.I(0x54000000u | std::uint32_t(c)); }
    void TrapIfW0() { m_w0TrapJumps.push_back(a.Pos()); a.I(0x35000000u); } // cbnz w0
    void BranchIf(Cond c, std::uint32_t target) { m_fixups.push_back({a.Pos(), target, 1}); a.I(0x54000000u | std::uint32_t(c)); }
    void Branch(std::uint32_t target) { m_fixups.push_back({a.Pos(), target, 0}); a.I(0x14000000u); }
    void ReloadMemory() { a.Ldr(MEMB, CTX, kCtxMemBase); a.Ldr(MEMS, CTX, kCtxMemSize); }
    void Slow(const std::uint32_t* ir) {
        a.Mov(0, CTX);
        a.Mov(1, FP);
        a.MovImm(2, std::uint64_t(reinterpret_cast<std::uintptr_t>(ir)));
        a.CallAbs(reinterpret_cast<const void*>(&HelperSlow));
        ReloadMemory();
        TrapIfW0();
    }
    // x1 = effective address (checked: ea + size <= memory size)
    void Address(std::uint32_t addrSlot, std::uint32_t offset, int size) {
        a.LoadSlot32(1, addrSlot);
        if (offset) { a.AddImm(1, 1, offset); }
        a.AddImm(2, 1, std::uint64_t(size));
        a.Cmp(2, MEMS, true);
        if (m_mod.options.speculationSafe) { a.Reg3(0x9A800000u | std::uint32_t(HI) << 12, 1, ZR, 1); } // csel x1, xzr, x1, hi: a mispredicted check reads offset 0 (Spectre v1)
        TrapIf(HI, Trap::MemoryOutOfBounds);
    }
    static void PatchBranch(std::vector<std::uint32_t>& w, std::size_t at, std::size_t to, int kind) {
        const std::int64_t delta = std::int64_t(to) - std::int64_t(at);
        if (kind == 0) { w[at] = (w[at] & 0xFC000000u) | (std::uint32_t(delta) & 0x03FFFFFFu); }
        else { w[at] = (w[at] & 0xFF00001Fu) | (std::uint32_t(delta) & 0x7FFFFu) << 5; }
    }
    static bool InRange(std::size_t at, std::size_t to, int kind) {
        const std::int64_t delta = std::int64_t(to) - std::int64_t(at);
        return kind == 0 ? (delta >= -(1 << 25) && delta < (1 << 25)) : (delta >= -(1 << 18) && delta < (1 << 18));
    }
    bool Patch(std::size_t at, std::size_t to, int kind) {
        if (!InRange(at, to, kind)) { return false; }
        PatchBranch(a.w, at, to, kind);
        return true;
    }
};

bool Compiler::Function(const CompiledFunc& f, std::size_t& entry) {
    m_irToNative.assign(f.code.size() + 1, SIZE_MAX);
    m_fixups.clear(), m_trapJumps.clear(), m_ctxTrapJumps.clear(), m_w0TrapJumps.clear(), m_tables.clear();
    entry = a.Pos();
    a.I(0xA9BF7BFDu); // stp x29, x30, [sp, #-16]!
    a.Ldr32(9, CTX, kCtxDepth);
    a.SubImm(9, 9, 1, false, true);
    a.Str32(9, CTX, kCtxDepth);
    TrapIf(MI, Trap::CallStackExhausted);
    a.AddImm(9, FP, std::uint64_t(f.frameSlots) * 8);
    a.Ldr(10, CTX, kCtxStackEnd);
    a.Cmp(9, 10, true);
    TrapIf(HI, Trap::CallStackExhausted);
    for (std::uint32_t i = f.numParams; i < f.numLocals; ++i) { a.StoreSlot(i, ZR); }
    for (std::size_t k = 0; k < f.consts.size(); ++k) {
        if (f.consts[k] == 0) { a.StoreSlot(f.constBase + std::uint32_t(k), ZR); continue; }
        a.MovImm(9, f.consts[k]);
        a.StoreSlot(f.constBase + std::uint32_t(k), 9);
    }
    const std::uint32_t* code = f.code.data();
    std::uint32_t pc = 0;
    while (pc < f.code.size()) {
        m_irToNative[pc] = a.Pos();
        const std::uint32_t* p = code + pc;
        const Op op = Op(p[0]);
        std::uint32_t words = kOpWords[std::size_t(op)];
        if (op == Op::BrTable) { words = 3 + p[2] + 1; }
        using enum Op;
        auto bin = [&](bool x, std::uint32_t base) { // rd = a op b
            if (x) { a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]); } else { a.LoadSlot32(0, p[2]); a.LoadSlot32(1, p[3]); }
            a.Reg3(base | (x ? 0x80000000u : 0), 0, 0, 1);
            a.StoreSlot(p[1], 0);
        };
        auto cmp = [&](bool x, Cond c) {
            if (x) { a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]); } else { a.LoadSlot32(0, p[2]); a.LoadSlot32(1, p[3]); }
            a.Cmp(0, 1, x);
            a.Cset(0, c);
            a.StoreSlot(p[1], 0);
        };
        auto brcmp = [&](Cond c) { a.LoadSlot32(0, p[1]); a.LoadSlot32(1, p[2]); a.Cmp(0, 1, false); BranchIf(c, p[3]); };
        auto fload2 = [&](bool d) { if (d) { a.LdrD(0, FP, Asm::S(p[2])); a.LdrD(1, FP, Asm::S(p[3])); } else { a.LdrS(0, FP, Asm::S(p[2])); a.LdrS(1, FP, Asm::S(p[3])); } };
        auto fbin = [&](bool d, std::uint32_t base) { fload2(d); a.Reg3(base | (d ? 1u << 22 : 0), 0, 0, 1); a.StrD(0, FP, Asm::S(p[1])); };
        auto fun = [&](bool d, std::uint32_t base) {
            if (d) { a.LdrD(0, FP, Asm::S(p[2])); } else { a.LdrS(0, FP, Asm::S(p[2])); }
            a.I(base | (d ? 1u << 22 : 0) | 0u << 5 | 0u);
            a.StrD(0, FP, Asm::S(p[1]));
        };
        auto fcmp = [&](bool d, Cond c) { fload2(d); a.I(0x1E202000u | (d ? 1u << 22 : 0) | 1u << 16 | 0u << 5); a.Cset(0, c); a.StoreSlot(p[1], 0); };
        auto load = [&](int size, std::uint32_t regOpc) {
            Address(p[2], p[3], size);
            a.Reg3(regOpc, 0, MEMB, 1);
            a.StoreSlot(p[1], 0);
        };
        auto store = [&](int size, std::uint32_t regOpc) {
            Address(p[1], p[3], size);
            a.LoadSlot(0, p[2]);
            a.Reg3(regOpc, 0, MEMB, 1);
            (void)size;
        };
        auto div = [&](bool x, bool isSigned, bool rem) {
            if (x) { a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]); } else { a.LoadSlot32(0, p[2]); a.LoadSlot32(1, p[3]); }
            m_trapJumps.push_back({a.Pos(), Trap::DivideByZero});
            a.I((x ? 0xB4000000u : 0x34000000u) | 1u); // cbz x1 -> trap
            if (isSigned && !rem) { // INT_MIN / -1 traps
                a.I((x ? 0xB100041Fu : 0x3100041Fu) | 1u << 5); // cmn x1, #1
                const std::size_t skip = a.Pos();
                a.I(0x54000000u | NE);
                a.MovImm(9, x ? 0x8000000000000000ull : 0x80000000u, x);
                a.Cmp(0, 9, x);
                TrapIf(EQ, Trap::IntegerOverflow);
                PatchBranch(a.w, skip, a.Pos(), 1);
            }
            a.Reg3((isSigned ? (x ? 0x9AC00C00u : 0x1AC00C00u) : (x ? 0x9AC00800u : 0x1AC00800u)), 2, 0, 1); // [su]div x2, x0, x1
            if (rem) { a.I((x ? 0x9B008000u : 0x1B008000u) | 1u << 16 | 0u << 10 | 2u << 5 | 0u); } // msub x0, x2, x1, x0
            else { a.Mov(0, 2, x); }
            a.StoreSlot(p[1], 0);
        };
        auto shift = [&](bool x, std::uint32_t base, bool negate) {
            if (x) { a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]); } else { a.LoadSlot32(0, p[2]); a.LoadSlot32(1, p[3]); }
            if (negate) { a.Reg3(x ? 0xCB000000u : 0x4B000000u, 1, ZR, 1); } // neg
            a.Reg3(base | (x ? 0x80000000u : 0), 0, 0, 1);
            a.StoreSlot(p[1], 0);
        };
        switch (op) {
        case Unreachable: m_trapJumps.push_back({a.Pos(), Trap::Unreachable}); a.I(0x54000000u | AL); break;
        case Fuel:
            a.Ldr(9, CTX, kCtxFuel);
            a.SubImm(9, 9, p[1], true, true);
            a.Str(9, CTX, kCtxFuel);
            TrapIf(MI, Trap::OutOfFuel);
            a.Ldr(9, CTX, kCtxInterrupt);
            a.I(0x39400000u | 9u << 5 | 9u); // ldrb w9, [x9]
            a.CmpImm(9, 0, false);
            TrapIf(NE, Trap::Interrupted);
            {
                a.Ldr32(9, CTX, kCtxClock);
                a.SubImm(9, 9, 1, false, true);
                a.Str32(9, CTX, kCtxClock);
                const std::size_t skip = a.Pos();
                a.I(0x54000000u | NE);
                a.Mov(0, CTX);
                a.CallAbs(reinterpret_cast<const void*>(&HelperClock));
                TrapIfW0();
                PatchBranch(a.w, skip, a.Pos(), 1);
            }
            break;
        case Copy: a.LoadSlot(0, p[2]); a.StoreSlot(p[1], 0); break;
        case Br: Branch(p[1]); break;
        case BrIf: case BrIfI32Nez: a.LoadSlot32(0, p[1]); a.CmpImm(0, 0, false); BranchIf(NE, p[2]); break;
        case BrUnless: case BrIfI32Eqz: a.LoadSlot32(0, p[1]); a.CmpImm(0, 0, false); BranchIf(EQ, p[2]); break;
        case BrIfI32Eq: brcmp(EQ); break;
        case BrIfI32Ne: brcmp(NE); break;
        case BrIfI32LtS: brcmp(LT); break;
        case BrIfI32LtU: brcmp(LO); break;
        case BrIfI32GtS: brcmp(GT); break;
        case BrIfI32GtU: brcmp(HI); break;
        case BrIfI32LeS: brcmp(LE); break;
        case BrIfI32LeU: brcmp(LS); break;
        case BrIfI32GeS: brcmp(GE); break;
        case BrIfI32GeU: brcmp(HS); break;
        case BrTable: {
            const std::uint32_t n = p[2];
            a.LoadSlot32(0, p[1]);
            a.MovImm(1, n, false);
            a.Cmp(0, 1, false);
            a.Reg3(0x1A800000u | std::uint32_t(LO) << 12, 0, 0, 1); // csel w0, w0, w1, lo
            const std::size_t adr = a.Pos();
            a.I(0x10000000u | 1u);                         // adr x1, table (patched)
            a.I(0xB8A07800u | 0u << 16 | 1u << 5 | 2u);    // ldrsw x2, [x1, x0, lsl #2]
            a.Reg3(0x8B000000u, 1, 1, 2);                  // add x1, x1, x2
            a.I(0xD61F0000u | 1u << 5);                    // br x1
            const std::size_t table = a.Pos();
            const std::uint32_t delta = std::uint32_t((table - adr) * 4);
            a.w[adr] |= (delta & 3u) << 29 | ((delta >> 2) & 0x7FFFFu) << 5;
            for (std::uint32_t i = 0; i <= n; ++i) { m_tables.push_back({a.Pos(), table, p[3 + i]}); a.I(0); }
            break;
        }
        case Return:
            a.Ldr32(9, CTX, kCtxDepth);
            a.AddImm(9, 9, 1, false);
            a.Str32(9, CTX, kCtxDepth);
            a.I(0xA8C17BFDu); // ldp x29, x30, [sp], #16
            a.Ret();
            break;
        case Call: {
            const std::uint32_t idx = p[1], off = p[2];
            if (idx < m_mod.numImportedFuncs) {
                a.Mov(0, CTX);
                a.MovImm(1, idx);
                a.AddImm(2, FP, std::uint64_t(off) * 8);
                a.CallAbs(reinterpret_cast<const void*>(&HelperCallImport));
                ReloadMemory();
                TrapIfW0();
            } else {
                a.AddImm(FP, FP, std::uint64_t(off) * 8);
                callFixups.push_back({a.Pos(), idx - m_mod.numImportedFuncs});
                a.I(0x94000000u); // bl
                a.SubImm(FP, FP, std::uint64_t(off) * 8);
                ReloadMemory();
            }
            break;
        }
        case CallIndirect: {
            const std::uint32_t typeId = p[1], table = p[2], idxSlot = p[3], off = p[4];
            a.Mov(0, CTX);
            a.MovImm(1, (std::uint64_t(table) << 32) | typeId);
            a.LoadSlot32(2, idxSlot);
            a.AddImm(3, FP, std::uint64_t(off) * 8);
            a.CallAbs(reinterpret_cast<const void*>(&HelperIndirect));
            m_ctxTrapJumps.push_back(a.Pos());
            a.I(0xB4000000u | 0u); // cbz x0 -> trap with ctx->trapCode
            a.CmpImm(0, 1, true);
            const std::size_t done = a.Pos();
            a.I(0x54000000u | EQ);
            a.AddImm(FP, FP, std::uint64_t(off) * 8);
            a.I(0xD63F0000u | 0u << 5); // blr x0
            a.SubImm(FP, FP, std::uint64_t(off) * 8);
            PatchBranch(a.w, done, a.Pos(), 1);
            ReloadMemory();
            break;
        }
        case Select:
            a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]); a.LoadSlot32(2, p[4]);
            a.CmpImm(2, 0, false);
            a.Reg3(0x9A800000u | std::uint32_t(NE) << 12, 0, 0, 1); // csel x0, x0, x1, ne
            a.StoreSlot(p[1], 0);
            break;
        case GlobalGet: a.Ldr(9, CTX, kCtxGlobals); a.Ldr(9, 9, p[2] * 8); a.Ldr(0, 9, 0); a.StoreSlot(p[1], 0); break;
        case GlobalSet: a.Ldr(9, CTX, kCtxGlobals); a.Ldr(9, 9, p[1] * 8); a.LoadSlot(0, p[2]); a.Str(0, 9, 0); break;
        case CanonF32: case CanonF64: {
            const bool d = op == CanonF64;
            if (d) { a.LdrD(0, FP, Asm::S(p[1])); } else { a.LdrS(0, FP, Asm::S(p[1])); }
            a.I(0x1E202000u | (d ? 1u << 22 : 0)); // fcmp v0, v0 (V set when NaN)
            const std::size_t skip = a.Pos();
            a.I(0x54000000u | VC);
            a.MovImm(0, d ? 0x7ff8000000000000ull : 0x7fc00000u);
            a.StoreSlot(p[1], 0);
            PatchBranch(a.w, skip, a.Pos(), 1);
            break;
        }
        case RefIsNull: a.LoadSlot(0, p[2]); a.CmpImm(0, 0, true); a.Cset(0, EQ); a.StoreSlot(p[1], 0); break;
        case MemorySize: a.I(0xD3400000u | 16u << 16 | 63u << 10 | std::uint32_t(MEMS) << 5 | 0u); a.StoreSlot(p[1], 0); break; // lsr x0, x21, #16
        case Load32: load(4, 0xB8606800u); break;
        case Load64: load(8, 0xF8606800u); break;
        case Load8S32: load(1, 0x38E06800u); break;
        case Load8U: load(1, 0x38606800u); break;
        case Load16S32: load(2, 0x78E06800u); break;
        case Load16U: load(2, 0x78606800u); break;
        case Load8S64: load(1, 0x38A06800u); break;
        case Load16S64: load(2, 0x78A06800u); break;
        case Load32S64: load(4, 0xB8A06800u); break;
        case Store8: store(1, 0x38206800u); break;
        case Store16: store(2, 0x78206800u); break;
        case Store32: store(4, 0xB8206800u); break;
        case Store64: store(8, 0xF8206800u); break;
        case I32Eqz: a.LoadSlot32(0, p[2]); a.CmpImm(0, 0, false); a.Cset(0, EQ); a.StoreSlot(p[1], 0); break;
        case I64Eqz: a.LoadSlot(0, p[2]); a.CmpImm(0, 0, true); a.Cset(0, EQ); a.StoreSlot(p[1], 0); break;
        case I32Eq: cmp(false, EQ); break;
        case I32Ne: cmp(false, NE); break;
        case I32LtS: cmp(false, LT); break;
        case I32LtU: cmp(false, LO); break;
        case I32GtS: cmp(false, GT); break;
        case I32GtU: cmp(false, HI); break;
        case I32LeS: cmp(false, LE); break;
        case I32LeU: cmp(false, LS); break;
        case I32GeS: cmp(false, GE); break;
        case I32GeU: cmp(false, HS); break;
        case I64Eq: cmp(true, EQ); break;
        case I64Ne: cmp(true, NE); break;
        case I64LtS: cmp(true, LT); break;
        case I64LtU: cmp(true, LO); break;
        case I64GtS: cmp(true, GT); break;
        case I64GtU: cmp(true, HI); break;
        case I64LeS: cmp(true, LE); break;
        case I64LeU: cmp(true, LS); break;
        case I64GeS: cmp(true, GE); break;
        case I64GeU: cmp(true, HS); break;
        case F32Eq: fcmp(false, EQ); break;
        case F32Ne: fcmp(false, NE); break;
        case F32Lt: fcmp(false, MI); break;
        case F32Gt: fcmp(false, GT); break;
        case F32Le: fcmp(false, LS); break;
        case F32Ge: fcmp(false, GE); break;
        case F64Eq: fcmp(true, EQ); break;
        case F64Ne: fcmp(true, NE); break;
        case F64Lt: fcmp(true, MI); break;
        case F64Gt: fcmp(true, GT); break;
        case F64Le: fcmp(true, LS); break;
        case F64Ge: fcmp(true, GE); break;
        case I32Clz: a.LoadSlot32(0, p[2]); a.I(0x5AC01000u); a.StoreSlot(p[1], 0); break;
        case I64Clz: a.LoadSlot(0, p[2]); a.I(0xDAC01000u); a.StoreSlot(p[1], 0); break;
        case I32Ctz: a.LoadSlot32(0, p[2]); a.I(0x5AC00000u); a.I(0x5AC01000u); a.StoreSlot(p[1], 0); break; // rbit; clz
        case I64Ctz: a.LoadSlot(0, p[2]); a.I(0xDAC00000u); a.I(0xDAC01000u); a.StoreSlot(p[1], 0); break;
        case I32Popcnt: case I64Popcnt:
            if (op == I32Popcnt) { a.LoadSlot32(0, p[2]); } else { a.LoadSlot(0, p[2]); }
            a.I(0x9E670000u);  // fmov d0, x0
            a.I(0x0E205800u);  // cnt v0.8b, v0.8b
            a.I(0x0E31B800u);  // addv b0, v0.8b
            a.I(0x1E260000u);  // fmov w0, s0
            a.StoreSlot(p[1], 0);
            break;
        case I32Add: bin(false, 0x0B000000u); break;
        case I32Sub: bin(false, 0x4B000000u); break;
        case I32Mul: bin(false, 0x1B007C00u); break; // madd w0, w0, w1, wzr
        case I32And: bin(false, 0x0A000000u); break;
        case I32Or: bin(false, 0x2A000000u); break;
        case I32Xor: bin(false, 0x4A000000u); break;
        case I64Add: bin(true, 0x0B000000u); break;
        case I64Sub: bin(true, 0x4B000000u); break;
        case I64Mul: bin(true, 0x1B007C00u); break;
        case I64And: bin(true, 0x0A000000u); break;
        case I64Or: bin(true, 0x2A000000u); break;
        case I64Xor: bin(true, 0x4A000000u); break;
        case I32DivS: div(false, true, false); break;
        case I32DivU: div(false, false, false); break;
        case I32RemS: div(false, true, true); break;
        case I32RemU: div(false, false, true); break;
        case I64DivS: div(true, true, false); break;
        case I64DivU: div(true, false, false); break;
        case I64RemS: div(true, true, true); break;
        case I64RemU: div(true, false, true); break;
        case I32Shl: shift(false, 0x1AC02000u, false); break;
        case I32ShrS: shift(false, 0x1AC02800u, false); break;
        case I32ShrU: shift(false, 0x1AC02400u, false); break;
        case I32Rotl: shift(false, 0x1AC02C00u, true); break;
        case I32Rotr: shift(false, 0x1AC02C00u, false); break;
        case I64Shl: shift(true, 0x1AC02000u, false); break;
        case I64ShrS: shift(true, 0x1AC02800u, false); break;
        case I64ShrU: shift(true, 0x1AC02400u, false); break;
        case I64Rotl: shift(true, 0x1AC02C00u, true); break;
        case I64Rotr: shift(true, 0x1AC02C00u, false); break;
        case F32Abs: case F32Neg: case F32Sqrt: case F32Ceil: case F32Floor: case F32Trunc: case F32Nearest:
        case F64Abs: case F64Neg: case F64Sqrt: case F64Ceil: case F64Floor: case F64Trunc: case F64Nearest: {
            const bool d = op >= F64Abs && op <= F64Sqrt; // (enum order: Abs Neg Ceil Floor Trunc Nearest Sqrt)
            const Op base = d ? Op(std::uint32_t(op) - std::uint32_t(F64Abs) + std::uint32_t(F32Abs)) : op;
            const std::uint32_t enc = base == F32Abs ? 0x1E20C000u : base == F32Neg ? 0x1E214000u : base == F32Sqrt ? 0x1E21C000u
                                    : base == F32Ceil ? 0x1E24C000u : base == F32Floor ? 0x1E254000u : base == F32Trunc ? 0x1E25C000u : 0x1E244000u;
            if (base == F32Abs || base == F32Neg) { // bit operations (keep NaN payloads exactly)
                a.LoadSlot(0, p[2]);
                a.MovImm(1, d ? 0x8000000000000000ull : 0x80000000u);
                if (base == F32Abs) { a.Reg3(0x8A200000u, 0, 0, 1); } // bic x0, x0, x1
                else { a.Reg3(0xCA000000u, 0, 0, 1); }               // eor x0, x0, x1
                a.StoreSlot(p[1], 0);
            } else {
                fun(d, enc);
            }
            break;
        }
        case F32Copysign: case F64Copysign: {
            const bool d = op == F64Copysign;
            a.LoadSlot(0, p[2]); a.LoadSlot(1, p[3]);
            a.MovImm(2, d ? 0x8000000000000000ull : 0x80000000u);
            a.Reg3(0x8A200000u, 0, 0, 2); // bic x0, x0, x2
            a.Reg3(0x8A000000u, 1, 1, 2); // and x1, x1, x2
            a.Reg3(0xAA000000u, 0, 0, 1); // orr x0, x0, x1
            a.StoreSlot(p[1], 0);
            break;
        }
        case F32Add: fbin(false, 0x1E202800u); break;
        case F32Sub: fbin(false, 0x1E203800u); break;
        case F32Mul: fbin(false, 0x1E200800u); break;
        case F32Div: fbin(false, 0x1E201800u); break;
        case F32Min: fbin(false, 0x1E205800u); break;
        case F32Max: fbin(false, 0x1E204800u); break;
        case F64Add: fbin(true, 0x1E202800u); break;
        case F64Sub: fbin(true, 0x1E203800u); break;
        case F64Mul: fbin(true, 0x1E200800u); break;
        case F64Div: fbin(true, 0x1E201800u); break;
        case F64Min: fbin(true, 0x1E205800u); break;
        case F64Max: fbin(true, 0x1E204800u); break;
        case I32WrapI64: a.LoadSlot32(0, p[2]); a.StoreSlot(p[1], 0); break;
        case I64ExtendI32S: case I64Extend32S: a.Mem(0xB9800000u, 0xB8A06800u, 4, 0, FP, Asm::S(p[2])); a.StoreSlot(p[1], 0); break;
        case I32Extend8S: a.Mem(0x39C00000u, 0x38E06800u, 1, 0, FP, Asm::S(p[2])); a.StoreSlot(p[1], 0); break;
        case I32Extend16S: a.Mem(0x79C00000u, 0x78E06800u, 2, 0, FP, Asm::S(p[2])); a.StoreSlot(p[1], 0); break;
        case I64Extend8S: a.Mem(0x39800000u, 0x38A06800u, 1, 0, FP, Asm::S(p[2])); a.StoreSlot(p[1], 0); break;
        case I64Extend16S: a.Mem(0x79800000u, 0x78A06800u, 2, 0, FP, Asm::S(p[2])); a.StoreSlot(p[1], 0); break;
        case F32ConvertI32S: case F32ConvertI32U: case F32ConvertI64S: case F32ConvertI64U:
        case F64ConvertI32S: case F64ConvertI32U: case F64ConvertI64S: case F64ConvertI64U: {
            const bool d = op >= F64ConvertI32S;
            const bool x = op == F32ConvertI64S || op == F32ConvertI64U || op == F64ConvertI64S || op == F64ConvertI64U;
            const bool u = op == F32ConvertI32U || op == F32ConvertI64U || op == F64ConvertI32U || op == F64ConvertI64U;
            if (x) { a.LoadSlot(0, p[2]); } else { a.LoadSlot32(0, p[2]); }
            a.I((x ? 0x80000000u : 0) | (u ? 0x1E230000u : 0x1E220000u) | (d ? 1u << 22 : 0)); // [su]cvtf v0, (w|x)0
            a.StrD(0, FP, Asm::S(p[1]));
            break;
        }
        case F32DemoteF64: a.LdrD(0, FP, Asm::S(p[2])); a.I(0x1E624000u); a.StrD(0, FP, Asm::S(p[1])); break;
        case F64PromoteF32: a.LdrS(0, FP, Asm::S(p[2])); a.I(0x1E22C000u); a.StrD(0, FP, Asm::S(p[1])); break;
        default: Slow(p); break;
        }
        pc += words;
    }
    m_irToNative[f.code.size()] = a.Pos();
    // trap stubs
    std::vector<std::pair<Trap, std::size_t>> stubs;
    for (const auto& [at, t] : m_trapJumps) {
        auto it = std::find_if(stubs.begin(), stubs.end(), [&](const auto& s) { return s.first == t; });
        if (it == stubs.end()) {
            stubs.push_back({t, a.Pos()});
            a.MovImm(0, std::uint32_t(t), false);
            const std::size_t j = a.Pos();
            a.I(0x14000000u);
            if (!Patch(j, trapCommon, 0)) { return false; }
            it = stubs.end() - 1;
        }
        if (!Patch(at, it->second, 1)) { return false; }
    }
    if (!m_ctxTrapJumps.empty()) {
        const std::size_t here = a.Pos();
        a.Ldr32(0, CTX, kCtxTrap);
        const std::size_t j = a.Pos();
        a.I(0x14000000u);
        if (!Patch(j, trapCommon, 0)) { return false; }
        for (std::size_t at : m_ctxTrapJumps) { if (!Patch(at, here, 1)) { return false; } }
    }
    if (!m_w0TrapJumps.empty()) {
        const std::size_t here = a.Pos();
        a.I(0x14000000u);
        if (!Patch(here, trapCommon, 0)) { return false; }
        for (std::size_t at : m_w0TrapJumps) { if (!Patch(at, here, 1)) { return false; } }
    }
    for (const Fixup& fx : m_fixups) {
        if (fx.target >= m_irToNative.size() || m_irToNative[fx.target] == SIZE_MAX) { return false; }
        if (!Patch(fx.at, m_irToNative[fx.target], fx.kind)) { return false; }
    }
    for (const TableFixup& t : m_tables) {
        if (t.target >= m_irToNative.size() || m_irToNative[t.target] == SIZE_MAX) { return false; }
        a.w[t.at] = std::uint32_t(std::int32_t((std::int64_t(m_irToNative[t.target]) - std::int64_t(t.base)) * 4));
    }
    return true;
}

} // namespace

bool JitCompileArm64(const Module& module, JitOutput& out, std::string* error) {
    Asm a;
    // trampoline: Trap entry(JitContext* ctx (x0), uint64_t* fp (x1), void* code (x2))
    const std::size_t entry = a.Pos();
    a.I(0xA9BA7BFDu);                                 // stp x29, x30, [sp, #-96]!
    for (int i = 0; i < 5; ++i) {                     // stp x19+2i, x20+2i, [sp, #16 + 16i]
        a.I(0xA9000000u | std::uint32_t(2 + 2 * i) << 15 | std::uint32_t(20 + 2 * i) << 10 | std::uint32_t(SP) << 5 | std::uint32_t(19 + 2 * i));
    }
    a.Mov(CTX, 0);
    a.Mov(FP, 1);
    a.I(0x91000000u | std::uint32_t(SP) << 5 | 9u);   // mov x9, sp
    a.Str(9, CTX, kCtxEntrySp);
    a.Ldr(MEMB, CTX, kCtxMemBase);
    a.Ldr(MEMS, CTX, kCtxMemSize);
    a.I(0xD63F0000u | 2u << 5);                       // blr x2
    a.MovImm(0, 0, false);
    const std::size_t exit = a.Pos();
    for (int i = 0; i < 5; ++i) {                     // ldp x19+2i, x20+2i, [sp, #16 + 16i]
        a.I(0xA9400000u | std::uint32_t(2 + 2 * i) << 15 | std::uint32_t(20 + 2 * i) << 10 | std::uint32_t(SP) << 5 | std::uint32_t(19 + 2 * i));
    }
    a.I(0xA8C67BFDu);                                 // ldp x29, x30, [sp], #96
    a.Ret();
    const std::size_t trapCommon = a.Pos();           // w0 = trap code
    a.Ldr(9, CTX, kCtxEntrySp);
    a.I(0x91000000u | 9u << 5 | std::uint32_t(SP));   // mov sp, x9
    a.I(0x14000000u | (std::uint32_t(std::int32_t(exit) - std::int32_t(a.Pos())) & 0x03FFFFFFu));

    Compiler c(module, a);
    c.trapCommon = trapCommon;
    std::vector<std::size_t> entries(module.funcs.size());
    for (std::size_t i = 0; i < module.funcs.size(); ++i) {
        if (!c.Function(module.funcs[i], entries[i])) { if (error) { *error = "jit: branch out of range"; } return false; }
    }
    for (const auto& [at, idx] : c.callFixups) {
        const std::int64_t delta = std::int64_t(entries[idx]) - std::int64_t(at);
        a.w[at] = 0x94000000u | (std::uint32_t(delta) & 0x03FFFFFFu);
    }
    out.bytes.resize(a.w.size() * 4);
    std::memcpy(out.bytes.data(), a.w.data(), out.bytes.size());
    out.entry = entry * 4;
    for (std::size_t e : entries) { out.funcs.push_back(e * 4); }
    return true;
}

#endif

} // namespace macro::wasm
