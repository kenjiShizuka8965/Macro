// x86-64 baseline JIT for the wasm register IR (see WasmJit.hpp). Frame slots stay in memory; each IR instruction
// becomes a few instructions (load operands, operate, store a full 64-bit slot). Rare / complex instructions call
// back into the interpreter for that one instruction ("slow ops"), so every IR instruction is covered.
#include "WasmJit.hpp"
#include <algorithm>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#define MACRO_WASM_JIT_X64 1
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace macro::wasm {

JitCode::~JitCode() {
#if defined(MACRO_WASM_JIT_X64)
    if (memory) {
#if defined(_WIN32)
        VirtualFree(memory, 0, MEM_RELEASE);
#else
        munmap(memory, size);
#endif
    }
#endif
}

#if !defined(MACRO_WASM_JIT_X64)

bool JitAvailable() { return false; }
bool JitSupported() { return false; }
std::shared_ptr<JitCode> JitCompile(const Module&, std::string* error) { if (error) { *error = "no JIT for this CPU"; } return nullptr; }
Trap JitRun(Instance&, Instance&, std::uint32_t, std::uint64_t*) { return Trap::HostError; }

#else

namespace {

struct CpuFeatures { bool lzcnt = false, bmi1 = false, popcnt = false, sse41 = false; };
const CpuFeatures& Features() {
    static const CpuFeatures f = [] {
        CpuFeatures c;
        unsigned a = 0, b = 0, cx = 0, d = 0;
#if defined(_MSC_VER)
        int r[4];
        __cpuid(r, 1); cx = unsigned(r[2]);
        c.popcnt = (cx >> 23) & 1, c.sse41 = (cx >> 19) & 1;
        __cpuidex(r, 7, 0); b = unsigned(r[1]);
        c.bmi1 = (b >> 3) & 1;
        __cpuid(r, 0x80000001); cx = unsigned(r[2]);
        c.lzcnt = (cx >> 5) & 1;
#else
        if (__get_cpuid(1, &a, &b, &cx, &d)) { c.popcnt = (cx >> 23) & 1, c.sse41 = (cx >> 19) & 1; }
        if (__get_cpuid_count(7, 0, &a, &b, &cx, &d)) { c.bmi1 = (b >> 3) & 1; }
        if (__get_cpuid(0x80000001, &a, &b, &cx, &d)) { c.lzcnt = (cx >> 5) & 1; }
#endif
        return c;
    }();
    return f;
}

enum Reg : std::uint8_t { RAX = 0, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
constexpr Reg FP = RBX, MEMB = R12, MEMS = R13, CTX = R14;
#if defined(_WIN32)
constexpr Reg ARG0 = RCX, ARG1 = RDX, ARG2 = R8, ARG3 = R9;
constexpr int kShadow = 32;
#else
constexpr Reg ARG0 = RDI, ARG1 = RSI, ARG2 = RDX, ARG3 = RCX;
constexpr int kShadow = 0;
#endif
enum Cond : std::uint8_t { O = 0, NO, B, AE, E, NE, BE, A, S, NS, P, NP, L, GE, LE, G };

struct Asm {
    std::vector<std::uint8_t> c;
    void B(std::uint8_t b) { c.push_back(b); }
    void D32(std::uint32_t v) { for (int i = 0; i < 4; ++i) { c.push_back(std::uint8_t(v >> (8 * i))); } }
    void D64(std::uint64_t v) { for (int i = 0; i < 8; ++i) { c.push_back(std::uint8_t(v >> (8 * i))); } }
    std::size_t Pos() const { return c.size(); }
    void Patch32(std::size_t at, std::uint32_t v) { std::memcpy(&c[at], &v, 4); }

    void Rex(bool w, int reg, int index, int base, bool force = false) {
        const std::uint8_t r = std::uint8_t(0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((index & 8) ? 2 : 0) | ((base & 8) ? 1 : 0));
        if (r != 0x40 || force) { B(r); }
    }
    // ModRM for [base + disp] (base != none), reg field = reg
    void Mem(int reg, int base, std::int32_t disp) {
        const int mod = disp == 0 && (base & 7) != 5 ? 0 : (disp >= -128 && disp <= 127) ? 1 : 2;
        B(std::uint8_t((mod << 6) | ((reg & 7) << 3) | (base & 7)));
        if ((base & 7) == 4) { B(0x24); } // SIB: [rsp/r12]
        if (mod == 1) { B(std::uint8_t(std::int8_t(disp))); }
        else if (mod == 2) { D32(std::uint32_t(disp)); }
    }
    // [base + index*1 + disp]
    void MemIdx(int reg, int base, int index, std::int32_t disp) {
        const int mod = disp == 0 && (base & 7) != 5 ? 0 : (disp >= -128 && disp <= 127) ? 1 : 2;
        B(std::uint8_t((mod << 6) | ((reg & 7) << 3) | 4));
        B(std::uint8_t(((index & 7) << 3) | (base & 7)));
        if (mod == 1) { B(std::uint8_t(std::int8_t(disp))); }
        else if (mod == 2) { D32(std::uint32_t(disp)); }
    }
    void RR(int reg, int rm) { B(std::uint8_t(0xc0 | ((reg & 7) << 3) | (rm & 7))); }

    // op r, [base+disp] / [base+disp], r with a one- or two-byte opcode
    void OpRM(bool w, std::initializer_list<std::uint8_t> op, int reg, int base, std::int32_t disp, int prefix = -1) {
        if (prefix >= 0) { B(std::uint8_t(prefix)); }
        Rex(w, reg, 0, base);
        for (std::uint8_t o : op) { B(o); }
        Mem(reg, base, disp);
    }
    void OpRR(bool w, std::initializer_list<std::uint8_t> op, int reg, int rm, int prefix = -1) {
        if (prefix >= 0) { B(std::uint8_t(prefix)); }
        Rex(w, reg, 0, rm);
        for (std::uint8_t o : op) { B(o); }
        RR(reg, rm);
    }
    // slots
    static std::int32_t S(std::uint32_t slot) { return std::int32_t(slot * 8); }
    void Load64(Reg r, std::uint32_t slot) { OpRM(true, {0x8b}, r, FP, S(slot)); }
    void Load32(Reg r, std::uint32_t slot) { OpRM(false, {0x8b}, r, FP, S(slot)); }
    void Store64(std::uint32_t slot, Reg r) { OpRM(true, {0x89}, r, FP, S(slot)); }
    void MovRR(bool w, Reg dst, Reg src) { OpRR(w, {0x8b}, dst, src); }
    void MovImm64(Reg r, std::uint64_t v) {
        if (v <= 0xffffffffu) { Rex(false, 0, 0, r); B(std::uint8_t(0xb8 + (r & 7))); D32(std::uint32_t(v)); }
        else { Rex(true, 0, 0, r); B(std::uint8_t(0xb8 + (r & 7))); D64(v); }
    }
    void LoadCtx64(Reg r, std::int32_t off) { OpRM(true, {0x8b}, r, CTX, off); }
    void Lea(Reg r, Reg base, std::int32_t disp) { OpRM(true, {0x8d}, r, base, disp); }
    void AluRM(bool w, std::uint8_t op, Reg r, std::uint32_t slot) { OpRM(w, {op}, r, FP, S(slot)); } // 03 add, 2b sub, 23 and, 0b or, 33 xor, 3b cmp
    void AluRR(bool w, std::uint8_t op, Reg r, Reg rm) { OpRR(w, {op}, r, rm); }
    void AluImm(bool w, int ext, Reg r, std::int32_t imm) { // 81 /ext imm32 (0 add, 5 sub, 7 cmp, 4 and)
        Rex(w, 0, 0, r);
        if (imm >= -128 && imm <= 127) { B(0x83); RR(ext, r); B(std::uint8_t(std::int8_t(imm))); }
        else { B(0x81); RR(ext, r); D32(std::uint32_t(imm)); }
    }
    void Setcc(Cond cc, Reg r) { Rex(false, 0, 0, r, r >= 4); B(0x0f); B(std::uint8_t(0x90 + cc)); RR(0, r); }
    void Movzx8(Reg dst, Reg src) { Rex(false, dst, 0, src, src >= 4); B(0x0f); B(0xb6); RR(dst, src); }
    void Jmp32(std::size_t& at) { B(0xe9); at = Pos(); D32(0); }
    void Jcc32(Cond cc, std::size_t& at) { B(0x0f); B(std::uint8_t(0x80 + cc)); at = Pos(); D32(0); }
    void CallAbs(const void* fn) {
        MovImm64(RAX, std::uint64_t(reinterpret_cast<std::uintptr_t>(fn)));
        if (kShadow) { AluImm(true, 5, RSP, kShadow); }
        B(0xff); RR(2, RAX); // call rax
        if (kShadow) { AluImm(true, 0, RSP, kShadow); }
    }
    void Ret() { B(0xc3); }
    void Push(Reg r) { Rex(false, 0, 0, r); B(std::uint8_t(0x50 + (r & 7))); }
    void Pop(Reg r) { Rex(false, 0, 0, r); B(std::uint8_t(0x58 + (r & 7))); }
    // SSE: prefix 0f op xmm, [slot]
    void Sse(int prefix, std::uint8_t op, int xmm, std::uint32_t slot, bool w = false) {
        if (prefix >= 0) { B(std::uint8_t(prefix)); }
        Rex(w, xmm, 0, FP);
        B(0x0f); B(op); Mem(xmm, FP, S(slot));
    }
    void SseRR(int prefix, std::uint8_t op, int dst, int src, bool w = false) {
        if (prefix >= 0) { B(std::uint8_t(prefix)); }
        Rex(w, dst, 0, src);
        B(0x0f); B(op); RR(dst, src);
    }
    void StoreXmm64(std::uint32_t slot, int xmm) { B(0x66); Rex(false, xmm, 0, FP); B(0x0f); B(0xd6); Mem(xmm, FP, S(slot)); } // movq [m], xmm
};

constexpr std::int32_t kCtxMemBase = 0, kCtxMemSize = 8, kCtxStackEnd = 16, kCtxFuel = 24, kCtxEntryRsp = 32, kCtxDepth = 40,
                       kCtxClock = 44, kCtxInterrupt = 48, kCtxGlobals = 56, kCtxTrap = 64;
static_assert(offsetof(JitContext, memSize) == kCtxMemSize && offsetof(JitContext, stackEnd) == kCtxStackEnd &&
              offsetof(JitContext, fuel) == kCtxFuel && offsetof(JitContext, entryRsp) == kCtxEntryRsp &&
              offsetof(JitContext, depthLeft) == kCtxDepth && offsetof(JitContext, clockCountdown) == kCtxClock &&
              offsetof(JitContext, interrupt) == kCtxInterrupt && offsetof(JitContext, globals) == kCtxGlobals &&
              offsetof(JitContext, trapCode) == kCtxTrap, "JitContext layout");

// ---- helpers called from jitted code (platform C ABI). They return a Trap (0 = carry on) unless noted.
void SyncMemory(JitContext* ctx) {
    auto& mems = JitAccess::Memories(*ctx->inst);
    if (mems.empty()) { ctx->memBase = nullptr, ctx->memSize = 0; return; }
    ctx->memBase = mems[0]->bytes.data(), ctx->memSize = mems[0]->bytes.size();
}
std::uint32_t HelperSlow(JitContext* ctx, std::uint64_t* fp, const std::uint32_t* ir) {
    std::uint32_t code[12];
    const Op op = Op(ir[0]);
    const std::size_t n = kOpWords[std::size_t(op)];
    std::copy_n(ir, n, code);
    code[n] = std::uint32_t(Op::Return);
    JitAccess::Fuel(*ctx->root) = ctx->fuel;
    const Trap t = JitAccess::Step(*ctx->root, *ctx->inst, fp, code);
    SyncMemory(ctx);
    return std::uint32_t(t);
}
// calls function `index` of the instance (an import: host or another instance)
std::uint32_t HelperCallImport(JitContext* ctx, std::uint64_t index, std::uint64_t* calleeFp) {
    const FuncInst& f = *JitAccess::Funcs(*ctx->inst)[std::size_t(index)];
    JitAccess::Fuel(*ctx->root) = ctx->fuel;
    std::uint64_t*& reentry = JitAccess::Reentry(*ctx->root);
    std::uint64_t* saved = reentry;
    reentry = calleeFp + std::max(f.type.params.size(), f.type.results.size()) + 1;
    const Trap t = f.owner ? JitAccess::RunFunc(*ctx->root, f, calleeFp) : f.host(*ctx->inst, calleeFp);
    reentry = saved;
    ctx->fuel = JitAccess::Fuel(*ctx->root);
    SyncMemory(ctx);
    return std::uint32_t(t);
}
// call_indirect: returns 0 = trapped (ctx->trapCode), 1 = called here, else the native entry to call
std::uint64_t HelperIndirect(JitContext* ctx, std::uint64_t typeAndTable, std::uint64_t elem, std::uint64_t* calleeFp) {
    const TableInst& t = *JitAccess::Tables(*ctx->inst)[std::size_t(typeAndTable >> 32)];
    const std::uint32_t typeId = std::uint32_t(typeAndTable);
    const std::uint32_t i = std::uint32_t(elem);
    if (i >= t.elements.size()) { ctx->trapCode = std::uint32_t(Trap::UndefinedElement); return 0; }
    const FuncInst* f = reinterpret_cast<const FuncInst*>(std::uintptr_t(t.elements[i]));
    if (!f) { ctx->trapCode = std::uint32_t(Trap::UninitializedElement); return 0; }
    if (f->typeId != typeId) { ctx->trapCode = std::uint32_t(Trap::IndirectCallTypeMismatch); return 0; }
    if (f->owner == ctx->inst) {
        const Module& m = JitAccess::Mod(*ctx->inst);
        return reinterpret_cast<std::uint64_t>(m.jit->funcs[f->index - m.numImportedFuncs]);
    }
    JitAccess::Fuel(*ctx->root) = ctx->fuel;
    std::uint64_t*& reentry = JitAccess::Reentry(*ctx->root);
    std::uint64_t* saved = reentry;
    reentry = calleeFp + std::max(f->type.params.size(), f->type.results.size()) + 1;
    const Trap tr = f->owner ? JitAccess::RunFunc(*ctx->root, *f, calleeFp) : f->host(*ctx->inst, calleeFp);
    reentry = saved;
    ctx->fuel = JitAccess::Fuel(*ctx->root);
    SyncMemory(ctx);
    if (tr != Trap::None) { ctx->trapCode = std::uint32_t(tr); return 0; }
    return 1;
}
std::uint32_t HelperClock(JitContext* ctx) {
    const std::int64_t deadline = JitAccess::Deadline(*ctx->root);
    ctx->clockCountdown = deadline ? 256 : 0x7fffffff;
    if (deadline && Instance::NowNs() > deadline) { return std::uint32_t(Trap::Interrupted); }
    return 0;
}

struct Fixup { std::size_t at; std::uint32_t irTarget; };

class Compiler {
public:
    Compiler(const Module& m, Asm& a) : m_mod(m), a(a) {}
    std::size_t trapCommon = 0;

    bool Function(const CompiledFunc& f, std::size_t& entry);
    const std::vector<std::pair<std::size_t, std::uint32_t>>& CallFixups() const { return m_callFixups; }

private:
    std::vector<std::pair<std::size_t, std::uint32_t>> m_callFixups; // rel32 of calls -> defined function index
    struct TableFixup { std::size_t at, base; std::uint32_t irTarget; };
    std::vector<TableFixup> m_tableFixups;
    const Module& m_mod;
    Asm& a;
    std::vector<std::size_t> m_irToNative;
    std::vector<Fixup> m_fixups;
    std::vector<std::pair<std::size_t, Trap>> m_trapJumps;     // jumps to a trap stub
    std::vector<std::size_t> m_ctxTrapJumps;                   // jumps to "trap with ctx->trapCode"
    std::vector<std::size_t> m_epilogueJumps;

    void TrapIf(Cond cc, Trap t) { std::size_t at; a.Jcc32(cc, at); m_trapJumps.push_back({at, t}); }
    void TrapIfEax() { a.AluRR(false, 0x85, RAX, RAX); TrapIfCode(); } // test eax,eax ; jnz trap(eax)
    std::vector<std::size_t> m_eaxTrapJumps;
    void TrapIfCode() { std::size_t at; a.Jcc32(NE, at); m_eaxTrapJumps.push_back(at); }
    void Branch(std::uint32_t target) { std::size_t at; a.Jmp32(at); m_fixups.push_back({at, target}); }
    void BranchIf(Cond cc, std::uint32_t target) { std::size_t at; a.Jcc32(cc, at); m_fixups.push_back({at, target}); }
    void ReloadMemory() { a.LoadCtx64(MEMB, kCtxMemBase); a.LoadCtx64(MEMS, kCtxMemSize); }

    void Slow(const std::uint32_t* ir, std::uint32_t pcIndex);
    // effective address check: leaves (ea + size) in rcx; the access is [r12 + rcx - size]
    void Address(std::uint32_t addrSlot, std::uint32_t offset, int size) {
        a.Load32(RCX, addrSlot);
        const std::uint64_t add = std::uint64_t(offset) + std::uint64_t(size);
        if (add <= 0x7fffffff) { a.Lea(RCX, RCX, std::int32_t(add)); }
        else { a.MovImm64(RDX, add); a.AluRR(true, 0x03, RCX, RDX); }
        a.AluRR(true, 0x3b, RCX, MEMS); // cmp rcx, r13
        TrapIf(A, Trap::MemoryOutOfBounds);
    }
    void CompareStore(Cond cc, std::uint32_t dst) { a.Setcc(cc, RAX); a.Movzx8(RAX, RAX); a.Store64(dst, RAX); }
};

void Compiler::Slow(const std::uint32_t* ir, std::uint32_t) {
    a.MovRR(true, ARG0, CTX);
    a.MovRR(true, ARG1, FP);
    a.MovImm64(ARG2, std::uint64_t(reinterpret_cast<std::uintptr_t>(ir)));
    a.CallAbs(reinterpret_cast<const void*>(&HelperSlow));
    ReloadMemory();
    TrapIfEax();
}

bool Compiler::Function(const CompiledFunc& f, std::size_t& entry) {
    m_irToNative.assign(f.code.size() + 1, SIZE_MAX);
    m_fixups.clear(), m_trapJumps.clear(), m_ctxTrapJumps.clear(), m_eaxTrapJumps.clear(), m_epilogueJumps.clear();
    entry = a.Pos();
    // prologue: align the stack for helper calls, depth and frame-size checks, zero locals, constants
    a.AluImm(true, 5, RSP, 8);
    a.OpRM(false, {0xff}, 1, CTX, kCtxDepth); // dec dword [r14+depth]
    TrapIf(S, Trap::CallStackExhausted);
    a.Lea(RAX, FP, std::int32_t(f.frameSlots * 8));
    a.OpRM(true, {0x3b}, RAX, CTX, kCtxStackEnd);
    TrapIf(A, Trap::CallStackExhausted);
    if (f.numLocals > f.numParams || !f.consts.empty()) { a.AluRR(false, 0x33, RAX, RAX); }
    for (std::uint32_t i = f.numParams; i < f.numLocals; ++i) { a.Store64(i, RAX); }
    for (std::size_t k = 0; k < f.consts.size(); ++k) {
        if (f.consts[k] == 0) { a.AluRR(false, 0x33, RAX, RAX); }
        else { a.MovImm64(RAX, f.consts[k]); }
        a.Store64(f.constBase + std::uint32_t(k), RAX);
    }
    const std::uint32_t* code = f.code.data();
    std::uint32_t pc = 0;
    const CpuFeatures& cpu = Features();
    while (pc < f.code.size()) {
        m_irToNative[pc] = a.Pos();
        const std::uint32_t* p = code + pc;
        const Op op = Op(p[0]);
        std::uint32_t words = kOpWords[std::size_t(op)];
        if (op == Op::BrTable) { words = 3 + p[2] + 1; }
        using enum Op;
        // integer binary ops: rax = a op b; store
        auto bin32 = [&](std::uint8_t aluOp) { a.Load32(RAX, p[2]); a.AluRM(false, aluOp, RAX, p[3]); a.Store64(p[1], RAX); };
        auto bin64 = [&](std::uint8_t aluOp) { a.Load64(RAX, p[2]); a.AluRM(true, aluOp, RAX, p[3]); a.Store64(p[1], RAX); };
        auto cmp32 = [&](Cond cc) { a.Load32(RCX, p[2]); a.AluRR(false, 0x33, RAX, RAX); a.AluRM(false, 0x3b, RCX, p[3]); a.Setcc(cc, RAX); a.Store64(p[1], RAX); };
        auto cmp64 = [&](Cond cc) { a.Load64(RCX, p[2]); a.AluRR(false, 0x33, RAX, RAX); a.AluRM(true, 0x3b, RCX, p[3]); a.Setcc(cc, RAX); a.Store64(p[1], RAX); };
        auto shift = [&](bool w, int ext) { a.Load64(RAX, p[2]); a.Load32(RCX, p[3]); a.Rex(w, 0, 0, RAX); a.B(0xd3); a.RR(ext, RAX); if (!w) { a.MovRR(false, RAX, RAX); } a.Store64(p[1], RAX); };
        auto brcmp = [&](Cond cc) { a.Load32(RAX, p[1]); a.AluRM(false, 0x3b, RAX, p[2]); BranchIf(cc, p[3]); };
        // float binary: xmm0 = a op b ; movq store (upper lanes stay zero: movss/movsd loads clear them)
        auto fbin = [&](bool d, std::uint8_t sseOp) { a.Sse(d ? 0xf2 : 0xf3, 0x10, 0, p[2]); a.Sse(d ? 0xf2 : 0xf3, sseOp, 0, p[3]); a.StoreXmm64(p[1], 0); };
        auto fcmp = [&](bool d, bool swap, Cond cc) { // ucomis[sd] x, y ; setcc
            a.Sse(d ? 0xf2 : 0xf3, 0x10, 0, swap ? p[3] : p[2]);
            a.AluRR(false, 0x33, RAX, RAX);
            a.Sse(d ? 0x66 : -1, 0x2e, 0, swap ? p[2] : p[3]);
            a.Setcc(cc, RAX);
            a.Store64(p[1], RAX);
        };
        auto feq = [&](bool d, bool ne) {
            a.Sse(d ? 0xf2 : 0xf3, 0x10, 0, p[2]);
            a.AluRR(false, 0x33, RAX, RAX);
            a.AluRR(false, 0x33, RCX, RCX);
            a.Sse(d ? 0x66 : -1, 0x2e, 0, p[3]);
            a.Setcc(ne ? NE : E, RAX);
            a.Setcc(ne ? P : NP, RCX);
            a.AluRR(false, ne ? 0x0b : 0x23, RAX, RCX);
            a.Store64(p[1], RAX);
        };
        auto round = [&](bool d, int mode) {
            if (!cpu.sse41) { Slow(p, pc); return; }
            a.Sse(d ? 0xf2 : 0xf3, 0x10, 0, p[2]);
            a.B(0x66); a.B(0x0f); a.B(0x3a); a.B(d ? 0x0b : 0x0a); a.RR(0, 0); a.B(std::uint8_t(mode | 8)); // round, no precision exception
            a.StoreXmm64(p[1], 0);
        };
        auto load = [&](int size, std::initializer_list<std::uint8_t> opc, bool w) {
            Address(p[2], p[3], size);
            a.Rex(w, RAX, RCX, MEMB);
            for (std::uint8_t o : opc) { a.B(o); }
            a.MemIdx(RAX, MEMB, RCX, -size);
            a.Store64(p[1], RAX);
        };
        auto store = [&](int size) {
            Address(p[1], p[3], size);
            a.Load64(RAX, p[2]);
            if (size == 2) { a.B(0x66); }
            a.Rex(size == 8, RAX, RCX, MEMB);
            a.B(size == 1 ? 0x88 : 0x89);
            a.MemIdx(RAX, MEMB, RCX, -size);
        };
        auto div = [&](bool w, bool isSigned, bool rem) {
            a.Load64(RAX, p[2]);
            a.Load64(RCX, p[3]);
            a.AluRR(w, 0x85, RCX, RCX);
            TrapIf(E, Trap::DivideByZero);
            std::size_t skipOverflow = SIZE_MAX, doneJump = SIZE_MAX;
            if (isSigned) {
                // INT_MIN / -1 traps (div) or is 0 (rem)
                a.AluImm(w, 7, RCX, -1);
                std::size_t notMinus1;
                a.Jcc32(NE, notMinus1);
                if (rem) { a.AluRR(false, 0x33, RAX, RAX); a.Jmp32(doneJump); }
                else {
                    if (w) { a.MovImm64(RDX, 0x8000000000000000ull); a.AluRR(true, 0x3b, RAX, RDX); }
                    else { a.AluImm(false, 7, RAX, std::int32_t(0x80000000u)); }
                    TrapIf(E, Trap::IntegerOverflow);
                }
                a.Patch32(notMinus1, std::uint32_t(a.Pos() - (notMinus1 + 4)));
                skipOverflow = 0;
                if (w) { a.B(0x48); } a.B(0x99);              // cqo / cdq
                a.Rex(w, 0, 0, RCX); a.B(0xf7); a.RR(7, RCX); // idiv rcx
            } else {
                a.AluRR(false, 0x33, RDX, RDX);
                a.Rex(w, 0, 0, RCX); a.B(0xf7); a.RR(6, RCX); // div rcx
            }
            if (rem) { a.MovRR(w, RAX, RDX); }
            else if (!w) { a.MovRR(false, RAX, RAX); }
            if (doneJump != SIZE_MAX) { a.Patch32(doneJump, std::uint32_t(a.Pos() - (doneJump + 4))); }
            if (!w) { a.MovRR(false, RAX, RAX); }
            a.Store64(p[1], RAX);
            (void)skipOverflow;
        };
        switch (op) {
        case Unreachable: { std::size_t at; a.Jmp32(at); m_trapJumps.push_back({at, Trap::Unreachable}); break; }
        case Fuel:
            a.Rex(true, 0, 0, CTX); a.B(0x81); a.Mem(5, CTX, kCtxFuel); a.D32(p[1]); // sub qword [r14+fuel], cost
            TrapIf(S, Trap::OutOfFuel);
            a.LoadCtx64(RAX, kCtxInterrupt);
            a.B(0x80); a.Mem(7, RAX, 0); a.B(0); // cmp byte [rax], 0
            TrapIf(NE, Trap::Interrupted);
            {
                a.OpRM(false, {0xff}, 1, CTX, kCtxClock); // dec dword [r14+clock]
                std::size_t skip;
                a.Jcc32(NE, skip);
                a.MovRR(true, ARG0, CTX);
                a.CallAbs(reinterpret_cast<const void*>(&HelperClock));
                TrapIfEax();
                a.Patch32(skip, std::uint32_t(a.Pos() - (skip + 4)));
            }
            break;
        case Copy: a.Load64(RAX, p[2]); a.Store64(p[1], RAX); break;
        case Br: Branch(p[1]); break;
        case BrIf: a.Load32(RAX, p[1]); a.AluRR(false, 0x85, RAX, RAX); BranchIf(NE, p[2]); break;
        case BrUnless: a.Load32(RAX, p[1]); a.AluRR(false, 0x85, RAX, RAX); BranchIf(E, p[2]); break;
        case BrIfI32Eqz: a.Load32(RAX, p[1]); a.AluRR(false, 0x85, RAX, RAX); BranchIf(E, p[2]); break;
        case BrIfI32Nez: a.Load32(RAX, p[1]); a.AluRR(false, 0x85, RAX, RAX); BranchIf(NE, p[2]); break;
        case BrIfI32Eq: brcmp(E); break;
        case BrIfI32Ne: brcmp(NE); break;
        case BrIfI32LtS: brcmp(L); break;
        case BrIfI32LtU: brcmp(B); break;
        case BrIfI32GtS: brcmp(G); break;
        case BrIfI32GtU: brcmp(A); break;
        case BrIfI32LeS: brcmp(LE); break;
        case BrIfI32LeU: brcmp(BE); break;
        case BrIfI32GeS: brcmp(GE); break;
        case BrIfI32GeU: brcmp(AE); break;
        case BrTable: {
            const std::uint32_t n = p[2];
            a.Load32(RAX, p[1]);
            a.AluImm(false, 7, RAX, std::int32_t(std::min<std::uint32_t>(n, 0x7fffffff)));
            a.MovImm64(RCX, n);
            a.OpRR(false, {0x0f, 0x43}, RAX, RCX); // cmovae eax, ecx  (index >= n -> default)
            // lea rcx, [rip + table]; movsxd rax, [rcx + rax*4]; add rax, rcx; jmp rax
            a.B(0x48); a.B(0x8d); a.B(0x0d); const std::size_t leaAt = a.Pos(); a.D32(0);
            a.B(0x48); a.B(0x63); a.B(0x04); a.B(0x81);
            a.B(0x48); a.B(0x01); a.B(0xc8);
            a.B(0xff); a.B(0xe0);
            const std::size_t table = a.Pos();
            a.Patch32(leaAt, std::uint32_t(table - (leaAt + 4)));
            for (std::uint32_t i = 0; i <= n; ++i) {
                // entries hold target - table: written once targets are known (fixups with the table as base)
                m_tableFixups.push_back({a.Pos(), table, p[3 + i]});
                a.D32(0);
            }
            break;
        }
        case Return:
            a.OpRM(false, {0xff}, 0, CTX, kCtxDepth); // inc dword [r14+depth]
            a.AluImm(true, 0, RSP, 8);
            a.Ret();
            break;
        case Call: {
            const std::uint32_t idx = p[1], off = p[2];
            if (idx < m_mod.numImportedFuncs) {
                a.MovRR(true, ARG0, CTX);
                a.MovImm64(ARG1, idx);
                a.Lea(ARG2, FP, std::int32_t(off * 8));
                a.CallAbs(reinterpret_cast<const void*>(&HelperCallImport));
                ReloadMemory();
                TrapIfEax();
            } else {
                a.Lea(FP, FP, std::int32_t(off * 8));
                a.B(0xe8); m_callFixups.push_back({a.Pos(), idx - m_mod.numImportedFuncs}); a.D32(0);
                a.Lea(FP, FP, -std::int32_t(off * 8));
                ReloadMemory();
            }
            break;
        }
        case CallIndirect: {
            const std::uint32_t typeId = p[1], table = p[2], idxSlot = p[3], off = p[4];
            a.MovRR(true, ARG0, CTX);
            a.MovImm64(ARG1, (std::uint64_t(table) << 32) | typeId);
            a.Load32(ARG2, idxSlot);
            a.Lea(ARG3, FP, std::int32_t(off * 8));
            a.CallAbs(reinterpret_cast<const void*>(&HelperIndirect));
            a.AluRR(true, 0x85, RAX, RAX);
            { std::size_t at; a.Jcc32(E, at); m_ctxTrapJumps.push_back(at); }
            a.AluImm(true, 7, RAX, 1);
            std::size_t done;
            a.Jcc32(E, done);
            a.Lea(FP, FP, std::int32_t(off * 8));
            a.B(0xff); a.RR(2, RAX); // call rax
            a.Lea(FP, FP, -std::int32_t(off * 8));
            a.Patch32(done, std::uint32_t(a.Pos() - (done + 4)));
            ReloadMemory();
            break;
        }
        case Select:
            a.Load64(RAX, p[3]);
            a.Load32(RCX, p[4]);
            a.AluRR(false, 0x85, RCX, RCX);
            a.OpRM(true, {0x0f, 0x45}, RAX, FP, Asm::S(p[2])); // cmovne rax, [a]
            a.Store64(p[1], RAX);
            break;
        case GlobalGet:
            a.LoadCtx64(RCX, kCtxGlobals);
            a.OpRM(true, {0x8b}, RCX, RCX, std::int32_t(p[2] * 8));
            a.OpRM(true, {0x8b}, RAX, RCX, 0);
            a.Store64(p[1], RAX);
            break;
        case GlobalSet:
            a.LoadCtx64(RCX, kCtxGlobals);
            a.OpRM(true, {0x8b}, RCX, RCX, std::int32_t(p[1] * 8));
            a.Load64(RAX, p[2]);
            a.OpRM(true, {0x89}, RAX, RCX, 0);
            break;
        case CanonF32: case CanonF64: {
            const bool d = op == CanonF64;
            a.Sse(d ? 0xf2 : 0xf3, 0x10, 0, p[1]);
            a.SseRR(d ? 0x66 : -1, 0x2e, 0, 0); // ucomis x, x: PF set only for NaN
            std::size_t skip;
            a.Jcc32(NP, skip);
            a.MovImm64(RAX, d ? 0x7ff8000000000000ull : 0x7fc00000u);
            a.Store64(p[1], RAX);
            a.Patch32(skip, std::uint32_t(a.Pos() - (skip + 4)));
            break;
        }
        case RefIsNull: a.AluRR(false, 0x33, RAX, RAX); a.OpRM(true, {0x83}, 7, FP, Asm::S(p[2])); a.B(0); a.Setcc(E, RAX); a.Store64(p[1], RAX); break;
        case MemorySize: a.MovRR(true, RAX, MEMS); a.Rex(true, 0, 0, RAX); a.B(0xc1); a.RR(5, RAX); a.B(16); a.Store64(p[1], RAX); break;
        case Load32: load(4, {0x8b}, false); break;
        case Load64: load(8, {0x8b}, true); break;
        case Load8S32: load(1, {0x0f, 0xbe}, false); break;
        case Load8U: load(1, {0x0f, 0xb6}, false); break;
        case Load16S32: load(2, {0x0f, 0xbf}, false); break;
        case Load16U: load(2, {0x0f, 0xb7}, false); break;
        case Load8S64: load(1, {0x0f, 0xbe}, true); break;
        case Load16S64: load(2, {0x0f, 0xbf}, true); break;
        case Load32S64: load(4, {0x63}, true); break;
        case Store8: store(1); break;
        case Store16: store(2); break;
        case Store32: store(4); break;
        case Store64: store(8); break;
        case I32Eqz: a.Load32(RCX, p[2]); a.AluRR(false, 0x33, RAX, RAX); a.AluRR(false, 0x85, RCX, RCX); a.Setcc(E, RAX); a.Store64(p[1], RAX); break;
        case I32Eq: cmp32(E); break;
        case I32Ne: cmp32(NE); break;
        case I32LtS: cmp32(L); break;
        case I32LtU: cmp32(B); break;
        case I32GtS: cmp32(G); break;
        case I32GtU: cmp32(A); break;
        case I32LeS: cmp32(LE); break;
        case I32LeU: cmp32(BE); break;
        case I32GeS: cmp32(GE); break;
        case I32GeU: cmp32(AE); break;
        case I64Eqz: a.Load64(RCX, p[2]); a.AluRR(false, 0x33, RAX, RAX); a.AluRR(true, 0x85, RCX, RCX); a.Setcc(E, RAX); a.Store64(p[1], RAX); break;
        case I64Eq: cmp64(E); break;
        case I64Ne: cmp64(NE); break;
        case I64LtS: cmp64(L); break;
        case I64LtU: cmp64(B); break;
        case I64GtS: cmp64(G); break;
        case I64GtU: cmp64(A); break;
        case I64LeS: cmp64(LE); break;
        case I64LeU: cmp64(BE); break;
        case I64GeS: cmp64(GE); break;
        case I64GeU: cmp64(AE); break;
        case F32Eq: feq(false, false); break;
        case F32Ne: feq(false, true); break;
        case F32Lt: fcmp(false, true, A); break;
        case F32Gt: fcmp(false, false, A); break;
        case F32Le: fcmp(false, true, AE); break;
        case F32Ge: fcmp(false, false, AE); break;
        case F64Eq: feq(true, false); break;
        case F64Ne: feq(true, true); break;
        case F64Lt: fcmp(true, true, A); break;
        case F64Gt: fcmp(true, false, A); break;
        case F64Le: fcmp(true, true, AE); break;
        case F64Ge: fcmp(true, false, AE); break;
        case I32Clz: case I64Clz: case I32Ctz: case I64Ctz: case I32Popcnt: case I64Popcnt: {
            const bool w = op == I64Clz || op == I64Ctz || op == I64Popcnt;
            const bool ok = (op == I32Clz || op == I64Clz) ? cpu.lzcnt : (op == I32Ctz || op == I64Ctz) ? cpu.bmi1 : cpu.popcnt;
            if (!ok) { Slow(p, pc); break; }
            const std::uint8_t opc = (op == I32Clz || op == I64Clz) ? 0xbd : (op == I32Ctz || op == I64Ctz) ? 0xbc : 0xb8;
            a.OpRM(w, {0x0f, opc}, RAX, FP, Asm::S(p[2]), 0xf3);
            a.Store64(p[1], RAX);
            break;
        }
        case I32Add: bin32(0x03); break;
        case I32Sub: bin32(0x2b); break;
        case I32Mul: a.Load32(RAX, p[2]); a.OpRM(false, {0x0f, 0xaf}, RAX, FP, Asm::S(p[3])); a.Store64(p[1], RAX); break;
        case I32DivS: div(false, true, false); break;
        case I32DivU: div(false, false, false); break;
        case I32RemS: div(false, true, true); break;
        case I32RemU: div(false, false, true); break;
        case I32And: bin32(0x23); break;
        case I32Or: bin32(0x0b); break;
        case I32Xor: bin32(0x33); break;
        case I32Shl: shift(false, 4); break;
        case I32ShrS: shift(false, 7); break;
        case I32ShrU: shift(false, 5); break;
        case I32Rotl: shift(false, 0); break;
        case I32Rotr: shift(false, 1); break;
        case I64Add: bin64(0x03); break;
        case I64Sub: bin64(0x2b); break;
        case I64Mul: a.Load64(RAX, p[2]); a.OpRM(true, {0x0f, 0xaf}, RAX, FP, Asm::S(p[3])); a.Store64(p[1], RAX); break;
        case I64DivS: div(true, true, false); break;
        case I64DivU: div(true, false, false); break;
        case I64RemS: div(true, true, true); break;
        case I64RemU: div(true, false, true); break;
        case I64And: bin64(0x23); break;
        case I64Or: bin64(0x0b); break;
        case I64Xor: bin64(0x33); break;
        case I64Shl: shift(true, 4); break;
        case I64ShrS: shift(true, 7); break;
        case I64ShrU: shift(true, 5); break;
        case I64Rotl: shift(true, 0); break;
        case I64Rotr: shift(true, 1); break;
        case F32Abs: a.Load32(RAX, p[2]); a.AluImm(false, 4, RAX, 0x7fffffff); a.Store64(p[1], RAX); break;
        case F32Neg: a.Load32(RAX, p[2]); a.AluImm(false, 6, RAX, std::int32_t(0x80000000u)); a.Store64(p[1], RAX); break;
        case F32Copysign:
            a.Load32(RAX, p[2]); a.AluImm(false, 4, RAX, 0x7fffffff);
            a.Load32(RCX, p[3]); a.AluImm(false, 4, RCX, std::int32_t(0x80000000u));
            a.AluRR(false, 0x0b, RAX, RCX); a.Store64(p[1], RAX);
            break;
        case F64Abs: a.Load64(RAX, p[2]); a.MovImm64(RCX, 0x7fffffffffffffffull); a.AluRR(true, 0x23, RAX, RCX); a.Store64(p[1], RAX); break;
        case F64Neg: a.Load64(RAX, p[2]); a.MovImm64(RCX, 0x8000000000000000ull); a.AluRR(true, 0x33, RAX, RCX); a.Store64(p[1], RAX); break;
        case F64Copysign:
            a.Load64(RAX, p[2]); a.MovImm64(RDX, 0x7fffffffffffffffull); a.AluRR(true, 0x23, RAX, RDX);
            a.Load64(RCX, p[3]); a.Rex(true, 0, 0, RDX); a.B(0xf7); a.RR(2, RDX); // not rdx
            a.AluRR(true, 0x23, RCX, RDX); a.AluRR(true, 0x0b, RAX, RCX); a.Store64(p[1], RAX);
            break;
        case F32Ceil: round(false, 2); break;
        case F32Floor: round(false, 1); break;
        case F32Trunc: round(false, 3); break;
        case F32Nearest: round(false, 0); break;
        case F64Ceil: round(true, 2); break;
        case F64Floor: round(true, 1); break;
        case F64Trunc: round(true, 3); break;
        case F64Nearest: round(true, 0); break;
        case F32Sqrt: a.Sse(0xf3, 0x10, 0, p[2]); a.SseRR(0xf3, 0x51, 0, 0); a.StoreXmm64(p[1], 0); break;
        case F64Sqrt: a.Sse(0xf2, 0x10, 0, p[2]); a.SseRR(0xf2, 0x51, 0, 0); a.StoreXmm64(p[1], 0); break;
        case F32Add: fbin(false, 0x58); break;
        case F32Sub: fbin(false, 0x5c); break;
        case F32Mul: fbin(false, 0x59); break;
        case F32Div: fbin(false, 0x5e); break;
        case F64Add: fbin(true, 0x58); break;
        case F64Sub: fbin(true, 0x5c); break;
        case F64Mul: fbin(true, 0x59); break;
        case F64Div: fbin(true, 0x5e); break;
        case I32WrapI64: a.Load32(RAX, p[2]); a.Store64(p[1], RAX); break;
        case I64ExtendI32S: a.OpRM(true, {0x63}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case I32Extend8S: a.OpRM(false, {0x0f, 0xbe}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case I32Extend16S: a.OpRM(false, {0x0f, 0xbf}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case I64Extend8S: a.OpRM(true, {0x0f, 0xbe}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case I64Extend16S: a.OpRM(true, {0x0f, 0xbf}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case I64Extend32S: a.OpRM(true, {0x63}, RAX, FP, Asm::S(p[2])); a.Store64(p[1], RAX); break;
        case F32ConvertI32S: case F64ConvertI32S: case F32ConvertI64S: case F64ConvertI64S: case F32ConvertI32U: case F64ConvertI32U: {
            const bool d = op == F64ConvertI32S || op == F64ConvertI64S || op == F64ConvertI32U;
            const bool w = op == F32ConvertI64S || op == F64ConvertI64S || op == F32ConvertI32U || op == F64ConvertI32U; // u32 -> as i64
            if (w) { a.Load64(RAX, p[2]); } else { a.Load32(RAX, p[2]); }
            a.SseRR(0x66, 0xef, 0, 0);                       // pxor xmm0, xmm0 (clean upper lanes)
            a.SseRR(d ? 0xf2 : 0xf3, 0x2a, 0, RAX, w);       // cvtsi2s[sd] xmm0, (r)eax
            a.StoreXmm64(p[1], 0);
            break;
        }
        case F32DemoteF64: a.SseRR(0x66, 0xef, 0, 0); a.Sse(0xf2, 0x5a, 0, p[2]); a.StoreXmm64(p[1], 0); break;
        case F64PromoteF32: a.SseRR(0x66, 0xef, 0, 0); a.Sse(0xf3, 0x5a, 0, p[2]); a.StoreXmm64(p[1], 0); break;
        default:
            Slow(p, pc); // everything else: one interpreted instruction
            break;
        }
        pc += words;
    }
    m_irToNative[f.code.size()] = a.Pos();
    // trap stubs
    auto stub = [&](std::size_t at, std::size_t target) { a.Patch32(at, std::uint32_t(target - (at + 4))); };
    std::vector<std::pair<Trap, std::size_t>> stubs;
    for (const auto& [at, t] : m_trapJumps) {
        auto it = std::find_if(stubs.begin(), stubs.end(), [&](const auto& s) { return s.first == t; });
        if (it == stubs.end()) {
            stubs.push_back({t, a.Pos()});
            a.MovImm64(RAX, std::uint32_t(t));
            std::size_t j; a.Jmp32(j); stub(j, trapCommon);
            it = stubs.end() - 1;
        }
        stub(at, it->second);
    }
    if (!m_ctxTrapJumps.empty()) {
        const std::size_t here = a.Pos();
        a.OpRM(false, {0x8b}, RAX, CTX, kCtxTrap);
        std::size_t j; a.Jmp32(j); stub(j, trapCommon);
        for (std::size_t at : m_ctxTrapJumps) { stub(at, here); }
    }
    if (!m_eaxTrapJumps.empty()) {
        const std::size_t here = a.Pos();
        std::size_t j; a.Jmp32(j); stub(j, trapCommon);
        for (std::size_t at : m_eaxTrapJumps) { stub(at, here); }
    }
    for (const Fixup& fx : m_fixups) {
        if (fx.irTarget >= m_irToNative.size() || m_irToNative[fx.irTarget] == SIZE_MAX) { return false; }
        stub(fx.at, m_irToNative[fx.irTarget]);
    }
    for (const auto& t : m_tableFixups) {
        if (t.irTarget >= m_irToNative.size() || m_irToNative[t.irTarget] == SIZE_MAX) { return false; }
        a.Patch32(t.at, std::uint32_t(std::int32_t(m_irToNative[t.irTarget] - t.base)));
    }
    m_tableFixups.clear();
    return true;
}

} // namespace

bool JitAvailable() { return true; }
bool JitSupported() { return true; }

std::shared_ptr<JitCode> JitCompile(const Module& module, std::string* error) {
    Asm a;
    // trampoline: Trap entry(JitContext* ctx, uint64_t* fp, void* code)
    const std::size_t entry = a.Pos();
    for (Reg r : {RBP, RBX, R12, R13, R14, R15}) { a.Push(r); }
#if defined(_WIN32)
    a.Push(RDI); a.Push(RSI);
#endif
    a.AluImm(true, 5, RSP, 8);
    a.MovRR(true, CTX, ARG0);
    a.MovRR(true, FP, ARG1);
    a.OpRM(true, {0x89}, RSP, CTX, kCtxEntryRsp);
    a.LoadCtx64(MEMB, kCtxMemBase);
    a.LoadCtx64(MEMS, kCtxMemSize);
    a.B(0xff); a.RR(2, ARG2); // call code
    a.AluRR(false, 0x33, RAX, RAX);
    const std::size_t exit = a.Pos();
    a.AluImm(true, 0, RSP, 8);
#if defined(_WIN32)
    a.Pop(RSI); a.Pop(RDI);
#endif
    for (Reg r : {R15, R14, R13, R12, RBX, RBP}) { a.Pop(r); }
    a.Ret();
    const std::size_t trapCommon = a.Pos(); // eax = trap code
    a.OpRM(true, {0x8b}, RSP, CTX, kCtxEntryRsp);
    { std::size_t j; a.Jmp32(j); a.Patch32(j, std::uint32_t(exit - (j + 4))); }

    Compiler c(module, a);
    c.trapCommon = trapCommon;
    std::vector<std::size_t> entries(module.funcs.size());
    for (std::size_t i = 0; i < module.funcs.size(); ++i) {
        if (!c.Function(module.funcs[i], entries[i])) { if (error) { *error = "jit: bad branch target"; } return nullptr; }
    }
    for (const auto& [at, idx] : c.CallFixups()) { a.Patch32(at, std::uint32_t(entries[idx] - (at + 4))); }

    auto code = std::make_shared<JitCode>();
    const std::size_t size = (a.c.size() + 4095) & ~std::size_t(4095);
#if defined(_WIN32)
    void* mem = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { if (error) { *error = "jit: no memory"; } return nullptr; }
    std::memcpy(mem, a.c.data(), a.c.size());
    DWORD old;
    VirtualProtect(mem, size, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), mem, size);
#else
    void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { if (error) { *error = "jit: no memory"; } return nullptr; }
    std::memcpy(mem, a.c.data(), a.c.size());
    if (mprotect(mem, size, PROT_READ | PROT_EXEC) != 0) { munmap(mem, size); if (error) { *error = "jit: cannot make code executable"; } return nullptr; }
#endif
    code->memory = static_cast<std::uint8_t*>(mem), code->size = size;
    code->entry = code->memory + entry;
    for (std::size_t e : entries) { code->funcs.push_back(code->memory + e); }
    return code;
}

Trap JitRun(Instance& root, Instance& inst, std::uint32_t funcIndex, std::uint64_t* fp) {
    const Module& m = JitAccess::Mod(inst);
    JitContext ctx{};
    ctx.root = &root, ctx.inst = &inst;
    SyncMemory(&ctx);
    std::vector<std::uint64_t>& stack = JitAccess::Stack(root);
    ctx.stackEnd = stack.data() + stack.size();
    ctx.fuel = JitAccess::Fuel(root);
    ctx.depthLeft = std::int32_t(JitAccess::GetLimits(root).maxCallDepth);
    ctx.clockCountdown = JitAccess::Deadline(root) ? 256 : 0x7fffffff;
    ctx.interrupt = &JitAccess::InterruptFlag(root);
    ctx.globals = JitAccess::GlobalBits(inst).data();
    using Entry = std::uint32_t (*)(JitContext*, std::uint64_t*, void*);
    const Entry enter = reinterpret_cast<Entry>(m.jit->entry);
    const std::uint32_t t = enter(&ctx, fp, m.jit->funcs[funcIndex - m.numImportedFuncs]);
    JitAccess::Fuel(root) = ctx.fuel;
    return Trap(t);
}

#endif

} // namespace macro::wasm
