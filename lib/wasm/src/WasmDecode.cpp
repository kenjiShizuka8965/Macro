// WebAssembly binary decoder, validator and compiler to the register IR (see WasmInternal.hpp).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include "WasmInternal.hpp"
#include "macro/core/SpinLock.hpp"
#include "WasmJit.hpp"

namespace macro::wasm {

std::uint32_t InternType(const FuncType& type) {
    static SpinLock lock; // (wasm-safe: no std::mutex)
    static std::vector<FuncType> types;
    std::lock_guard guard(lock);
    for (std::size_t i = 0; i < types.size(); ++i) {
        if (types[i] == type) { return std::uint32_t(i); }
    }
    types.push_back(type);
    return std::uint32_t(types.size() - 1);
}

const char* TrapName(Trap trap) {
    switch (trap) {
    case Trap::None: return "none";
    case Trap::Unreachable: return "unreachable";
    case Trap::MemoryOutOfBounds: return "out of bounds memory access";
    case Trap::DivideByZero: return "integer divide by zero";
    case Trap::IntegerOverflow: return "integer overflow";
    case Trap::InvalidConversion: return "invalid conversion to integer";
    case Trap::UndefinedElement: return "undefined element";
    case Trap::UninitializedElement: return "uninitialized element";
    case Trap::IndirectCallTypeMismatch: return "indirect call type mismatch";
    case Trap::TableOutOfBounds: return "out of bounds table access";
    case Trap::CallStackExhausted: return "call stack exhausted";
    case Trap::OutOfFuel: return "out of fuel";
    case Trap::Interrupted: return "interrupted";
    case Trap::HostError: return "host error";
    case Trap::NullReference: return "null reference";
    }
    return "?";
}

const ModuleInfo& Info(const Module& module) { return module.info; }
const FuncType& FunctionType(const Module& module, std::uint32_t funcIndex) {
    return module.info.types[module.funcTypes[funcIndex]];
}

namespace {

constexpr ValType kUnknown = ValType(0); // polymorphic stack entry (after unreachable / br)

bool IsNum(ValType t) { return t == ValType::I32 || t == ValType::I64 || t == ValType::F32 || t == ValType::F64; }
bool IsRef(ValType t) { return t == ValType::FuncRef || t == ValType::ExternRef; }

struct Reader {
    const std::uint8_t* p;
    const std::uint8_t* end;
    std::string* error;
    bool failed = false;

    bool Fail(const char* message) {
        if (!failed && error) { *error = message; }
        failed = true;
        p = end;
        return false;
    }
    bool Eof() const { return p >= end; }
    std::uint8_t U8() {
        if (p >= end) { Fail("unexpected end"); return 0; }
        return *p++;
    }
    template <typename T, int Bits, bool Signed>
    T Leb() {
        std::uint64_t result = 0;
        int shift = 0;
        constexpr int maxBytes = (Bits + 6) / 7;
        for (int i = 0; i < maxBytes; ++i) {
            if (p >= end) { Fail("unexpected end"); return 0; }
            const std::uint8_t byte = *p++;
            result |= std::uint64_t(byte & 0x7f) << shift;
            shift += 7;
            if ((byte & 0x80) == 0) {
                if (i == maxBytes - 1) { // the last byte may only use the remaining bits
                    const int used = Bits - 7 * (maxBytes - 1);
                    if constexpr (Signed) {
                        // the unused high bits must all be copies of the sign bit
                        const std::uint8_t rest = std::uint8_t(byte & 0x7f) >> (used - 1);
                        const std::uint8_t full = std::uint8_t(0x7f >> (used - 1));
                        if (rest != 0 && rest != full) { Fail("integer too large"); return 0; }
                    } else if ((byte & 0x7f) >> used) { Fail("integer too large"); return 0; }
                }
                if constexpr (Signed) {
                    if (shift < 64 && (byte & 0x40)) { result |= ~std::uint64_t(0) << shift; }
                    if constexpr (Bits < 64) {
                        const std::int64_t v = std::int64_t(result);
                        if (v < -(std::int64_t(1) << (Bits - 1)) || v >= (std::int64_t(1) << (Bits - 1))) { Fail("integer too large"); return 0; }
                    }
                }
                return T(result);
            }
        }
        Fail("integer representation too long");
        return 0;
    }
    std::uint32_t U32() { return Leb<std::uint32_t, 32, false>(); }
    std::int32_t S32() { return Leb<std::int32_t, 32, true>(); }
    std::int64_t S33() { return Leb<std::int64_t, 33, true>(); }
    std::int64_t S64() { return Leb<std::int64_t, 64, true>(); }
    std::uint32_t Fixed32() {
        if (end - p < 4) { Fail("unexpected end"); return 0; }
        std::uint32_t v; std::memcpy(&v, p, 4); p += 4; return v;
    }
    std::uint64_t Fixed64() {
        if (end - p < 8) { Fail("unexpected end"); return 0; }
        std::uint64_t v; std::memcpy(&v, p, 8); p += 8; return v;
    }
    std::string Name() {
        const std::uint32_t n = U32();
        if (failed) { return {}; }
        if (std::uint64_t(end - p) < n) { Fail("unexpected end"); return {}; }
        std::string s(reinterpret_cast<const char*>(p), n);
        p += n;
        if (!ValidUtf8(s)) { Fail("malformed UTF-8 encoding"); return {}; }
        return s;
    }
    static bool ValidUtf8(const std::string& s) {
        std::size_t i = 0;
        while (i < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            int n = 0;
            std::uint32_t cp = 0;
            if (c < 0x80) { ++i; continue; }
            if ((c & 0xe0) == 0xc0) { n = 1, cp = c & 0x1f; }
            else if ((c & 0xf0) == 0xe0) { n = 2, cp = c & 0x0f; }
            else if ((c & 0xf8) == 0xf0) { n = 3, cp = c & 0x07; }
            else { return false; }
            for (int k = 1; k <= n; ++k) {
                if (i + k >= s.size()) { return false; }
                const unsigned char d = static_cast<unsigned char>(s[i + k]);
                if ((d & 0xc0) != 0x80) { return false; }
                cp = (cp << 6) | (d & 0x3f);
            }
            if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000)) { return false; }
            if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) { return false; }
            i += std::size_t(n) + 1;
        }
        return true;
    }
};

bool ReadValType(Reader& r, ValType& out) {
    const std::uint8_t b = r.U8();
    switch (b) {
    case 0x7f: case 0x7e: case 0x7d: case 0x7c: case 0x70: case 0x6f: out = ValType(b); return true;
    case 0x7b: return r.Fail("SIMD (v128) is not supported");
    default: return r.Fail("malformed value type");
    }
}
bool ReadRefType(Reader& r, ValType& out) {
    const std::uint8_t b = r.U8();
    if (b != 0x70 && b != 0x6f) { return r.Fail("malformed reference type"); }
    out = ValType(b);
    return true;
}

struct Decoder {
    Module& m;
    Reader r;
    std::string* error;
    bool hasDataCount = false;
    std::uint32_t dataCount = 0;
    std::uint32_t declaredFuncs = 0; // function section count
    std::unordered_set<std::uint32_t> refs; // functions that ref.func may name (C.refs)

    bool Fail(const char* message) { return r.Fail(message); }

    bool Limits(Reader& r, std::uint32_t& min, std::uint32_t& max, bool& hasMax, std::uint64_t cap, const char* capMessage) {
        const std::uint8_t flag = r.U8();
        if (flag > 1) { return r.Fail(flag <= 3 ? "shared memories are not supported" : "integer too large"); }
        const std::uint32_t mn = r.U32();
        std::uint32_t mx = 0;
        if (flag == 1) { mx = r.U32(); }
        if (r.failed) { return false; }
        if (mn > cap || (flag == 1 && mx > cap)) { return r.Fail(capMessage); }
        if (flag == 1 && mx < mn) { return r.Fail("size minimum must not be greater than maximum"); }
        min = mn, max = flag == 1 ? mx : std::uint32_t(cap > 0xffffffffu ? 0xffffffffu : cap), hasMax = flag == 1;
        return true;
    }

    ValType GlobalType(std::uint32_t index) const { return m.globals[index].type; }

    /// Reads a constant expression of `type` ending in `end`.
    bool ConstExprOf(ValType type, ConstExpr& out) {
        const std::uint8_t op = r.U8();
        ValType got = ValType::I32;
        switch (op) {
        case 0x41: out = {ConstExpr::Value, std::uint32_t(r.S32())}; got = ValType::I32; break;
        case 0x42: out = {ConstExpr::Value, std::uint64_t(r.S64())}; got = ValType::I64; break;
        case 0x43: out = {ConstExpr::Value, r.Fixed32()}; got = ValType::F32; break;
        case 0x44: out = {ConstExpr::Value, r.Fixed64()}; got = ValType::F64; break;
        case 0xd0: { ValType t; if (!ReadRefType(r, t)) { return false; } out = {ConstExpr::RefNull, 0}; got = t; break; }
        case 0xd2: {
            const std::uint32_t f = r.U32();
            if (f >= m.funcTypes.size()) { return Fail("unknown function"); }
            refs.insert(f);
            out = {ConstExpr::RefFunc, f}, got = ValType::FuncRef;
            break;
        }
        case 0x23: {
            const std::uint32_t g = r.U32();
            if (r.failed) { return false; }
            if (g >= m.numImportedGlobals) { return Fail(g >= m.globals.size() ? "unknown global" : "unknown global"); }
            if (m.globals[g].mutable_) { return Fail("constant expression required"); }
            out = {ConstExpr::GlobalGet, g}, got = GlobalType(g);
            break;
        }
        default:
            if (r.failed) { return false; }
            // a known non-constant instruction is "constant expression required"; anything else is a type error
            return Fail(op == 0x0b ? "type mismatch" : "constant expression required");
        }
        if (r.failed) { return false; }
        const std::uint8_t e = r.U8();
        if (e != 0x0b) { return Fail(r.failed ? "unexpected end" : (e == 0x41 || e == 0x42 || e == 0x43 || e == 0x44 || e == 0x23 || e == 0xd0 || e == 0xd2 ? "type mismatch" : "constant expression required")); }
        if (got != type) { return Fail("type mismatch"); }
        return true;
    }

    bool Section(std::uint8_t id, Reader& s);
    bool Code(Reader& s);
};

// ---------------------------------------------------------------------------------------------------------------
// Function body compiler.

constexpr std::uint32_t kConstTag = 0x80000000u; // slot word = constant index (relocated at the end)
constexpr std::uint32_t kStackTag = 0x40000000u; // slot word = operand stack position (relocated at the end)

struct Compiler {
    Decoder& d;
    Module& m;
    Reader& r;
    CompiledFunc& f;
    const FuncType& type;
    std::vector<ValType> locals;
    std::unordered_map<std::uint64_t, std::uint32_t> constIndex;
    std::vector<std::uint32_t> relocs; // code positions of tagged slot words

    struct Opd { std::uint32_t slot; ValType type; };
    std::vector<Opd> stack;
    std::uint32_t maxHeight = 0;

    enum Kind : std::uint8_t { Block, Loop, If, Else, Func };
    struct Ctrl {
        Kind kind;
        std::vector<ValType> params, results;
        std::uint32_t height;
        bool unreachable = false; // validation: the operand stack is polymorphic
        bool deadCode = false;    // emission: the whole construct is unreachable (no code)
        std::uint32_t loopPc = 0;
        std::vector<std::uint32_t> patches; // forward branch target words
        std::int64_t elsePatch = -1;
        std::vector<std::uint32_t> savedParams; // if-with-params: copies for the else branch
        std::uint32_t fuelPos = 0, fuelStart = 0;
    };
    std::vector<Ctrl> ctrls;
    std::uint32_t instrCount = 0;
    std::int64_t lastDstWord = -1, lastInstr = -1; // last value-producing instruction (for peepholes)
    std::uint32_t lastDstPos = 0;

    Compiler(Decoder& dd, CompiledFunc& ff, const FuncType& t) : d(dd), m(dd.m), r(dd.r), f(ff), type(t) {}

    bool Fail(const char* message) { return r.Fail(message); }
    bool Dead() const { return ctrls.back().unreachable || ctrls.back().deadCode; }
    std::uint32_t Canon(std::uint32_t pos) const { return kStackTag | pos; }

    void Word(std::uint32_t w) { f.code.push_back(w); }
    void SlotWord(std::uint32_t s) {
        if (s & (kConstTag | kStackTag)) { relocs.push_back(std::uint32_t(f.code.size())); }
        f.code.push_back(s);
    }
    void Instr(Op op) { lastDstWord = -1, lastInstr = std::int64_t(f.code.size()); Word(std::uint32_t(op)); }

    std::uint32_t Const(std::uint64_t bits) {
        const auto it = constIndex.find(bits);
        if (it != constIndex.end()) { return kConstTag | it->second; }
        const std::uint32_t idx = std::uint32_t(f.consts.size());
        f.consts.push_back(bits);
        constIndex.emplace(bits, idx);
        return kConstTag | idx;
    }
    std::uint32_t Temp() { const std::uint32_t idx = std::uint32_t(f.consts.size()); f.consts.push_back(0); return kConstTag | idx; }

    void Push(Opd o) {
        stack.push_back(o);
        maxHeight = std::max<std::uint32_t>(maxHeight, std::uint32_t(stack.size()));
    }
    Opd PushCanon(ValType t) { const Opd o{Canon(std::uint32_t(stack.size())), t}; Push(o); return o; }
    bool Pop(ValType expect, Opd& out) {
        Ctrl& c = ctrls.back();
        if (stack.size() == c.height) {
            if (c.unreachable) { out = {0, expect}; return true; }
            return Fail("type mismatch");
        }
        out = stack.back();
        if (expect != kUnknown && out.type != kUnknown && out.type != expect) { return Fail("type mismatch"); }
        if (out.type == kUnknown) { out.type = expect; }
        stack.pop_back();
        return true;
    }
    bool PopAny(Opd& out) { return Pop(kUnknown, out); }

    void Materialize(std::size_t pos) {
        Opd& o = stack[pos];
        if (o.slot == Canon(std::uint32_t(pos))) { return; }
        if (!Dead()) { Instr(Op::Copy); SlotWord(Canon(std::uint32_t(pos))); SlotWord(o.slot); }
        o.slot = Canon(std::uint32_t(pos));
    }
    void MaterializeAll() { for (std::size_t i = 0; i < stack.size(); ++i) { Materialize(i); } }
    /// Before writing local `x`: operands still reading it must take a copy first. Returns copies made.
    int MaterializeRefs(std::uint32_t x) {
        int n = 0;
        for (std::size_t i = 0; i < stack.size(); ++i) {
            if (stack[i].slot == x) { Materialize(i), ++n; }
        }
        return n;
    }

    // value-producing instruction: dst is the canonical slot of the new top
    void Produce(Op op, ValType result, std::initializer_list<std::uint32_t> operands) {
        const std::uint32_t pos = std::uint32_t(stack.size());
        if (!Dead()) {
            Instr(op);
            lastDstWord = std::int64_t(f.code.size());
            SlotWord(Canon(pos));
            for (std::uint32_t s : operands) { SlotWord(s); }
            lastDstPos = pos;
            if (m.options.canonicalNaN && (result == ValType::F32 || result == ValType::F64) && op != Op::F32Abs && op != Op::F32Neg &&
                op != Op::F32Copysign && op != Op::F64Abs && op != Op::F64Neg && op != Op::F64Copysign && op != Op::Load32 && op != Op::Load64 &&
                op != Op::Select && op != Op::GlobalGet && op != Op::Copy && op != Op::TableGet) {
                const std::int64_t keep = lastInstr, keepDst = lastDstWord;
                Instr(result == ValType::F32 ? Op::CanonF32 : Op::CanonF64);
                SlotWord(Canon(pos));
                lastInstr = keep, lastDstWord = keepDst; // the peepholes may still retarget the pair... only the dst word
                lastDstWord = -1;                         // keep it simple: no retargeting across a canonicalisation
            }
        }
        Push({Canon(pos), result});
    }
    bool Unary(Op op, ValType in, ValType out) {
        Opd a;
        if (!Pop(in, a)) { return false; }
        Produce(op, out, {a.slot});
        return true;
    }
    /// Same bits, new type (reinterprets; i64.extend_i32_u, as i32 slots are kept zero-extended).
    bool Retype(ValType in, ValType out) {
        Opd a;
        if (!Pop(in, a)) { return false; }
        Push({a.slot, out});
        return true;
    }
    bool Binary(Op op, ValType in, ValType out) {
        Opd a, b;
        if (!Pop(in, b) || !Pop(in, a)) { return false; }
        Produce(op, out, {a.slot, b.slot});
        return true;
    }

    bool BlockType(std::vector<ValType>& params, std::vector<ValType>& results) {
        if (r.Eof()) { return Fail("unexpected end"); }
        const std::uint8_t b = *r.p;
        if (b == 0x40) { ++r.p; return true; }
        if (b == 0x7f || b == 0x7e || b == 0x7d || b == 0x7c || b == 0x70 || b == 0x6f || b == 0x7b) {
            ValType t;
            if (!ReadValType(r, t)) { return false; }
            results.push_back(t);
            return true;
        }
        const std::int64_t idx = r.S33();
        if (r.failed) { return false; }
        if (idx < 0 || std::uint64_t(idx) >= m.info.types.size()) { return Fail("unknown type"); }
        params = m.info.types[std::size_t(idx)].params, results = m.info.types[std::size_t(idx)].results;
        return true;
    }

    void PushCtrl(Kind kind, std::vector<ValType> params, std::vector<ValType> results) {
        Ctrl c;
        c.kind = kind, c.params = std::move(params), c.results = std::move(results);
        c.height = std::uint32_t(stack.size());
        c.unreachable = false;
        ctrls.push_back(std::move(c));
    }
    bool PopValues(const std::vector<ValType>& types, std::vector<Opd>* out) {
        std::vector<Opd> vals(types.size());
        for (std::size_t i = types.size(); i-- > 0;) {
            if (!Pop(types[i], vals[i])) { return false; }
        }
        if (out) { *out = std::move(vals); }
        return true;
    }
    void SetUnreachable() {
        Ctrl& c = ctrls.back();
        stack.resize(c.height);
        c.unreachable = true;
        lastDstWord = -1, lastInstr = -1;
    }
    const std::vector<ValType>& LabelTypes(const Ctrl& c) const { return c.kind == Loop ? c.params : c.results; }

    /// Moves `vals` (now on top, at positions [from, from+n)) to the label's canonical slots, as the branch carries them.
    bool NeedsMoves(const Ctrl& target, std::size_t from, const std::vector<Opd>& vals) const {
        if (from != target.height) { return true; }
        for (std::size_t i = 0; i < vals.size(); ++i) {
            if (vals[i].slot != Canon(std::uint32_t(from + i))) { return true; }
        }
        return false;
    }
    void EmitMoves(const Ctrl& target, const std::vector<Opd>& vals) {
        for (std::size_t i = 0; i < vals.size(); ++i) {
            const std::uint32_t dst = Canon(target.height + std::uint32_t(i));
            if (vals[i].slot != dst) { Instr(Op::Copy); SlotWord(dst); SlotWord(vals[i].slot); }
        }
    }
    void BranchTo(Ctrl& target) { // the target word of a branch just emitted
        if (target.kind == Loop) { Word(target.loopPc); }
        else { target.patches.push_back(std::uint32_t(f.code.size())); Word(0); }
    }
    void EmitReturn(std::vector<Opd> vals) {
        // results go to slots [0, n): materialise first (a result may read a local we are about to overwrite)
        const std::size_t from = stack.size();
        for (std::size_t i = 0; i < vals.size(); ++i) {
            const std::uint32_t canon = Canon(std::uint32_t(from + i));
            if (vals[i].slot != canon) { Instr(Op::Copy); SlotWord(canon); SlotWord(vals[i].slot); vals[i].slot = canon; }
        }
        for (std::size_t i = 0; i < vals.size(); ++i) { Instr(Op::Copy); Word(std::uint32_t(i)); SlotWord(vals[i].slot); }
        maxHeight = std::max<std::uint32_t>(maxHeight, std::uint32_t(from + vals.size()));
        Instr(Op::Return);
    }

    // i32 compare -> fused branch op
    static int CompareIndex(Op op) {
        switch (op) {
        case Op::I32Eqz: return 0; case Op::I32Eq: return 2; case Op::I32Ne: return 3; case Op::I32LtS: return 4;
        case Op::I32LtU: return 5; case Op::I32GtS: return 6; case Op::I32GtU: return 7; case Op::I32LeS: return 8;
        case Op::I32LeU: return 9; case Op::I32GeS: return 10; case Op::I32GeU: return 11; default: return -1;
        }
    }
    /// If the condition on top was just produced by an i32 compare, removes that compare and returns its fused
    /// branch op (inverted for BrUnless) and operands.
    bool TakeCompare(const Opd& cond, bool invert, Op& branchOp, std::vector<std::uint32_t>& operands) {
        if (lastDstWord < 0 || lastInstr < 0 || cond.slot != Canon(lastDstPos) || lastDstPos != stack.size()) { return false; }
        const int ci = CompareIndex(Op(f.code[std::size_t(lastInstr)]));
        if (ci < 0) { return false; }
        static const int inverse[12] = {1, 0, 3, 2, 10, 11, 8, 9, 6, 7, 4, 5};
        const int idx = invert ? inverse[ci] : ci;
        const std::size_t n = ci == 0 ? 1 : 2;
        operands.assign(f.code.begin() + lastInstr + 2, f.code.begin() + lastInstr + 2 + std::int64_t(n));
        f.code.resize(std::size_t(lastInstr));
        while (!relocs.empty() && relocs.back() >= f.code.size()) { relocs.pop_back(); }
        branchOp = Op(std::uint32_t(Op::BrIfI32Eqz) + std::uint32_t(idx));
        lastDstWord = -1, lastInstr = -1;
        return true;
    }

    bool MemArg(std::uint32_t naturalAlign, std::uint32_t& offset) {
        const std::uint32_t align = r.U32();
        offset = r.U32();
        if (r.failed) { return false; }
        if (m.memories.empty()) { return Fail("unknown memory 0"); }
        if (align > naturalAlign) { return Fail("alignment must not be larger than natural"); }
        return true;
    }
    bool Load(Op op, ValType t, std::uint32_t align) {
        std::uint32_t offset;
        if (!MemArg(align, offset)) { return false; }
        Opd a;
        if (!Pop(ValType::I32, a)) { return false; }
        const std::uint32_t pos = std::uint32_t(stack.size());
        if (!Dead()) {
            Instr(op);
            lastDstWord = std::int64_t(f.code.size()), lastDstPos = pos;
            SlotWord(Canon(pos)); SlotWord(a.slot); Word(offset);
        }
        Push({Canon(pos), t});
        return true;
    }
    bool Store(Op op, ValType t, std::uint32_t align) {
        std::uint32_t offset;
        if (!MemArg(align, offset)) { return false; }
        Opd v, a;
        if (!Pop(t, v) || !Pop(ValType::I32, a)) { return false; }
        if (!Dead()) { Instr(op); SlotWord(a.slot); SlotWord(v.slot); Word(offset); }
        return true;
    }
    bool CheckTable(std::uint32_t t) { if (t >= m.tables.size()) { return Fail("unknown table"); } return true; }

    bool Run();
    bool Instruction(std::uint8_t op);
    bool Prefixed();
    bool Finish();
};

bool Compiler::Run() {
    // locals
    const std::uint32_t groups = r.U32();
    locals = type.params;
    std::uint64_t total = locals.size();
    for (std::uint32_t g = 0; g < groups && !r.failed; ++g) {
        const std::uint32_t n = r.U32();
        ValType t;
        if (!ReadValType(r, t)) { return false; }
        total += n;
        if (total > 50000) { return Fail("too many locals"); }
        locals.insert(locals.end(), n, t);
    }
    if (r.failed) { return false; }
    f.numParams = std::uint32_t(type.params.size()), f.numResults = std::uint32_t(type.results.size());
    f.numLocals = std::uint32_t(locals.size());
    PushCtrl(Func, {}, type.results);
    if (m.options.fuel) { Instr(Op::Fuel); ctrls.back().fuelPos = std::uint32_t(f.code.size()); Word(0); }
    while (!ctrls.empty()) {
        if (r.Eof()) { return Fail("unexpected end"); }
        const std::uint8_t op = r.U8();
        ++instrCount;
        if (!Instruction(op)) { return false; }
    }
    if (!r.Eof()) { return Fail("section size mismatch"); }
    return Finish();
}

bool Compiler::Finish() {
    // layout: [locals | constants | operand stack]
    const std::uint32_t constBase = f.numLocals;
    const std::uint32_t stackBase = constBase + std::uint32_t(f.consts.size());
    for (std::uint32_t pos : relocs) {
        std::uint32_t& w = f.code[pos];
        w = (w & kConstTag) ? constBase + (w & ~kConstTag) : stackBase + (w & ~kStackTag);
    }
    f.constBase = constBase;
    f.frameSlots = stackBase + maxHeight + 1;
    return true;
}

bool Compiler::Instruction(std::uint8_t op) {
    switch (op) {
    case 0x00: // unreachable
        if (!Dead()) { Instr(Op::Unreachable); }
        SetUnreachable();
        return true;
    case 0x01: return true; // nop
    case 0x02: case 0x03: { // block, loop
        std::vector<ValType> params, results;
        if (!BlockType(params, results)) { return false; }
        std::vector<Opd> vals;
        if (!PopValues(params, &vals)) { return false; }
        for (const Opd& v : vals) { Push(v); }
        MaterializeAll();
        stack.resize(stack.size() - params.size());
        const bool dead = Dead();
        PushCtrl(op == 0x02 ? Block : Loop, params, results);
        ctrls.back().deadCode = dead; // code inside a dead block is dead too (no emission)
        for (ValType t : params) { PushCanon(t); }
        lastDstWord = -1, lastInstr = -1;
        if (op == 0x03) {
            ctrls.back().loopPc = std::uint32_t(f.code.size());
            if (m.options.fuel && !Dead()) { Instr(Op::Fuel); ctrls.back().fuelPos = std::uint32_t(f.code.size()); Word(0); }
            ctrls.back().fuelStart = instrCount;
        }
        return true;
    }
    case 0x04: { // if
        std::vector<ValType> params, results;
        if (!BlockType(params, results)) { return false; }
        Opd cond;
        if (!Pop(ValType::I32, cond)) { return false; }
        std::vector<Opd> vals;
        if (!PopValues(params, &vals)) { return false; }
        for (const Opd& v : vals) { Push(v); }
        // materialise everything below (and the params) before the branch; the condition may stay pending
        MaterializeAll();
        const bool dead = Dead();
        std::vector<std::uint32_t> saved;
        if (!dead) {
            for (std::size_t i = 0; i < params.size(); ++i) { // the else branch needs the params as they were
                const std::uint32_t t = Temp();
                Instr(Op::Copy); SlotWord(t); SlotWord(stack[stack.size() - params.size() + i].slot);
                saved.push_back(t);
            }
        }
        std::int64_t elsePatch = -1;
        if (!dead) {
            Op bop;
            std::vector<std::uint32_t> operands;
            if (saved.empty() && TakeCompare(cond, true, bop, operands)) {
                Instr(bop);
                for (std::uint32_t s : operands) { SlotWord(s); }
            } else {
                Instr(Op::BrUnless); SlotWord(cond.slot);
            }
            elsePatch = std::int64_t(f.code.size());
            Word(0);
        }
        stack.resize(stack.size() - params.size());
        PushCtrl(If, params, results);
        ctrls.back().elsePatch = elsePatch;
        ctrls.back().savedParams = std::move(saved);
        ctrls.back().deadCode = dead;
        for (ValType t : params) { PushCanon(t); }
        lastDstWord = -1, lastInstr = -1;
        return true;
    }
    case 0x05: { // else
        Ctrl& c = ctrls.back();
        if (c.kind != If) { return Fail("else without if"); }
        std::vector<Opd> vals;
        if (!PopValues(c.results, &vals)) { return false; }
        if (stack.size() != c.height) { return Fail("type mismatch"); }
        for (const Opd& v : vals) { Push(v); }
        if (!Dead()) {
            MaterializeAll();
            Instr(Op::Br);
            c.patches.push_back(std::uint32_t(f.code.size()));
            Word(0);
        }
        if (c.elsePatch >= 0) { f.code[std::size_t(c.elsePatch)] = std::uint32_t(f.code.size()); }
        c.kind = Else;
        stack.resize(c.height);
        c.unreachable = false;
        for (std::size_t i = 0; i < c.params.size(); ++i) {
            if (!c.savedParams.empty()) { Push({c.savedParams[i], c.params[i]}); }
            else { PushCanon(c.params[i]); }
        }
        lastDstWord = -1, lastInstr = -1;
        return true;
    }
    case 0x0b: { // end
        Ctrl& c = ctrls.back();
        std::vector<Opd> vals;
        if (!PopValues(c.results, &vals)) { return false; }
        if (stack.size() != c.height) { return Fail("type mismatch"); }
        if (c.kind == If && c.params != c.results) { return Fail("type mismatch"); }
        for (const Opd& v : vals) { Push(v); }
        if (c.kind == Func) {
            if (!Dead()) { stack.resize(c.height); EmitReturn(vals); }
            if (m.options.fuel) { f.code[c.fuelPos] = instrCount; }
            ctrls.pop_back();
            return true;
        }
        if (!Dead()) { MaterializeAll(); }
        const std::uint32_t here = std::uint32_t(f.code.size());
        if (c.kind == If && c.elsePatch >= 0) {
            // no else: the false path skips to here (params == results, already canonical)
            if (!c.savedParams.empty()) {
                // the false path must carry the saved params: emit them on that path
                Instr(Op::Br);
                c.patches.push_back(std::uint32_t(f.code.size()));
                Word(0);
                f.code[std::size_t(c.elsePatch)] = std::uint32_t(f.code.size());
                for (std::size_t i = 0; i < c.savedParams.size(); ++i) {
                    Instr(Op::Copy); SlotWord(Canon(c.height + std::uint32_t(i))); SlotWord(c.savedParams[i]);
                }
            } else {
                f.code[std::size_t(c.elsePatch)] = here;
            }
        }
        const std::uint32_t end = std::uint32_t(f.code.size());
        for (std::uint32_t p : c.patches) { f.code[p] = end; }
        if (c.kind == Loop && m.options.fuel && c.fuelPos) { f.code[c.fuelPos] = std::max<std::uint32_t>(1, instrCount - c.fuelStart); }
        const std::vector<ValType> results = c.results;
        const std::uint32_t height = c.height;
        ctrls.pop_back();
        stack.resize(height);
        for (ValType t : results) { PushCanon(t); }
        lastDstWord = -1, lastInstr = -1;
        return true;
    }
    case 0x0c: case 0x0d: { // br, br_if
        const std::uint32_t depth = r.U32();
        if (r.failed) { return false; }
        if (depth >= ctrls.size()) { return Fail("unknown label"); }
        Ctrl& target = ctrls[ctrls.size() - 1 - depth];
        const std::vector<ValType> types = LabelTypes(target);
        if (op == 0x0c) {
            std::vector<Opd> vals;
            if (!PopValues(types, &vals)) { return false; }
            if (!Dead()) {
                if (target.kind == Func) { EmitReturn(vals); }
                else { EmitMoves(target, vals); Instr(Op::Br); BranchTo(target); }
            }
            SetUnreachable();
            return true;
        }
        Opd cond;
        if (!Pop(ValType::I32, cond)) { return false; }
        const std::size_t condPos = stack.size();
        std::vector<Opd> vals;
        if (!PopValues(types, &vals)) { return false; }
        const std::size_t from = stack.size();
        for (const Opd& v : vals) { Push(v); }
        if (Dead()) { return true; }
        if (target.kind == Func || NeedsMoves(target, from, vals)) {
            Op bop;
            std::vector<std::uint32_t> operands;
            const bool fused = condPos == stack.size() && TakeCompare(cond, true, bop, operands);
            if (fused) { Instr(bop); for (std::uint32_t s : operands) { SlotWord(s); } }
            else { Instr(Op::BrUnless); SlotWord(cond.slot); }
            const std::uint32_t skip = std::uint32_t(f.code.size());
            Word(0);
            if (target.kind == Func) {
                const std::vector<Opd> keep = stack;
                stack.resize(from);
                EmitReturn(vals);
                stack = keep;
            } else {
                EmitMoves(target, vals);
                Instr(Op::Br); BranchTo(target);
            }
            f.code[skip] = std::uint32_t(f.code.size());
        } else {
            Op bop;
            std::vector<std::uint32_t> operands;
            if (condPos == stack.size() && TakeCompare(cond, false, bop, operands)) {
                Instr(bop);
                for (std::uint32_t s : operands) { SlotWord(s); }
            } else {
                Instr(Op::BrIf); SlotWord(cond.slot);
            }
            BranchTo(target);
        }
        lastDstWord = -1, lastInstr = -1;
        return true;
    }
    case 0x0e: { // br_table
        const std::uint32_t count = r.U32();
        if (r.failed) { return false; }
        if (count > 1000000) { return Fail("br_table too large"); }
        std::vector<std::uint32_t> depths(count + 1);
        for (std::uint32_t i = 0; i <= count && !r.failed; ++i) {
            depths[i] = r.U32();
            if (!r.failed && depths[i] >= ctrls.size()) { return Fail("unknown label"); }
        }
        if (r.failed) { return false; }
        Opd idx;
        if (!Pop(ValType::I32, idx)) { return false; }
        const Ctrl& def = ctrls[ctrls.size() - 1 - depths[count]];
        const std::size_t arity = LabelTypes(def).size();
        // every label must take the same number of values, each typed like the operands
        for (std::uint32_t i = 0; i <= count; ++i) {
            const Ctrl& t = ctrls[ctrls.size() - 1 - depths[i]];
            const std::vector<ValType>& types = LabelTypes(t);
            if (types.size() != arity) { return Fail("type mismatch"); }
            const Ctrl& cur = ctrls.back();
            for (std::size_t k = 0; k < arity; ++k) {
                const std::size_t avail = stack.size() - cur.height;
                if (k < avail) {
                    const ValType have = stack[stack.size() - 1 - k].type;
                    const ValType want = types[arity - 1 - k];
                    if (have != kUnknown && have != want) { return Fail("type mismatch"); }
                } else if (!cur.unreachable) {
                    return Fail("type mismatch");
                }
            }
        }
        std::vector<Opd> vals;
        {
            std::vector<ValType> anyTypes(arity, kUnknown);
            if (!PopValues(anyTypes, &vals)) { return false; }
        }
        const std::size_t from = stack.size();
        if (!Dead()) {
            Instr(Op::BrTable);
            SlotWord(idx.slot);
            Word(count);
            const std::size_t table = f.code.size();
            for (std::uint32_t i = 0; i <= count; ++i) { Word(0); }
            for (std::uint32_t i = 0; i <= count; ++i) {
                Ctrl& t = ctrls[ctrls.size() - 1 - depths[i]];
                if (t.kind == Func) {
                    f.code[table + i] = std::uint32_t(f.code.size());
                    EmitReturn(vals);
                } else if (NeedsMoves(t, from, vals)) {
                    f.code[table + i] = std::uint32_t(f.code.size());
                    EmitMoves(t, vals);
                    Instr(Op::Br); BranchTo(t);
                } else if (t.kind == Loop) {
                    f.code[table + i] = t.loopPc;
                } else {
                    t.patches.push_back(std::uint32_t(table + i));
                }
            }
        }
        SetUnreachable();
        return true;
    }
    case 0x0f: { // return
        std::vector<Opd> vals;
        if (!PopValues(type.results, &vals)) { return false; }
        if (!Dead()) { EmitReturn(vals); }
        SetUnreachable();
        return true;
    }
    case 0x10: case 0x11: { // call, call_indirect
        std::uint32_t funcOrType = r.U32();
        std::uint32_t table = 0;
        if (op == 0x11) { table = r.U32(); }
        if (r.failed) { return false; }
        const FuncType* ft;
        Opd idx{};
        if (op == 0x10) {
            if (funcOrType >= m.funcTypes.size()) { return Fail("unknown function"); }
            ft = &m.info.types[m.funcTypes[funcOrType]];
        } else {
            if (table >= m.tables.size()) { return Fail("unknown table"); }
            if (funcOrType >= m.info.types.size()) { return Fail("unknown type"); }
            if (m.tables[table].type != ValType::FuncRef) { return Fail("type mismatch"); }
            ft = &m.info.types[funcOrType];
            if (!Pop(ValType::I32, idx)) { return false; }
        }
        std::vector<Opd> args;
        if (!PopValues(ft->params, &args)) { return false; }
        const std::size_t base = stack.size();
        for (const Opd& a : args) { Push(a); }
        if (!Dead()) {
            for (std::size_t i = base; i < stack.size(); ++i) { Materialize(i); }
            if (op == 0x10) { Instr(Op::Call); Word(funcOrType); SlotWord(Canon(std::uint32_t(base))); }
            else { Instr(Op::CallIndirect); Word(m.typeIds[funcOrType]); Word(table); SlotWord(idx.slot); SlotWord(Canon(std::uint32_t(base))); }
        }
        stack.resize(base);
        for (ValType t : ft->results) { PushCanon(t); }
        lastDstWord = -1, lastInstr = -1;
        return true;
    }
    case 0x1a: { Opd a; return PopAny(a); } // drop
    case 0x1b: case 0x1c: { // select, select t
        ValType t = kUnknown;
        if (op == 0x1c) {
            const std::uint32_t n = r.U32();
            if (r.failed) { return false; }
            if (n != 1) { return Fail("invalid result arity"); }
            if (!ReadValType(r, t)) { return false; }
        }
        Opd c, b, a;
        if (!Pop(ValType::I32, c)) { return false; }
        if (op == 0x1c) {
            if (!Pop(t, b) || !Pop(t, a)) { return false; }
        } else {
            if (!PopAny(b) || !PopAny(a)) { return false; }
            if (a.type != kUnknown && b.type != kUnknown && a.type != b.type) { return Fail("type mismatch"); }
            t = a.type != kUnknown ? a.type : b.type;
            if (t != kUnknown && !IsNum(t)) { return Fail("type mismatch"); }
        }
        Produce(Op::Select, t, {a.slot, b.slot, c.slot});
        return true;
    }
    case 0x20: { // local.get
        const std::uint32_t x = r.U32();
        if (r.failed) { return false; }
        if (x >= locals.size()) { return Fail("unknown local"); }
        Push({x, locals[x]});
        return true;
    }
    case 0x21: case 0x22: { // local.set, local.tee
        const std::uint32_t x = r.U32();
        if (r.failed) { return false; }
        if (x >= locals.size()) { return Fail("unknown local"); }
        Opd v;
        if (!Pop(locals[x], v)) { return false; }
        if (Dead()) { if (op == 0x22) { Push({x, locals[x]}); } return true; }
        const bool producedTop = lastDstWord >= 0 && v.slot == Canon(lastDstPos) && lastDstPos == stack.size();
        const std::int64_t dstWord = lastDstWord;
        const int copies = MaterializeRefs(x);
        if (producedTop && copies == 0) {
            // retarget the instruction that produced the value to write the local directly
            f.code[std::size_t(dstWord)] = x;
            relocs.erase(std::find(relocs.begin(), relocs.end(), std::uint32_t(dstWord)));
        } else if (v.slot != x) {
            Instr(Op::Copy); Word(x); SlotWord(v.slot);
        }
        lastDstWord = -1, lastInstr = -1;
        if (op == 0x22) { Push({x, locals[x]}); }
        return true;
    }
    case 0x23: case 0x24: { // global.get, global.set
        const std::uint32_t g = r.U32();
        if (r.failed) { return false; }
        if (g >= m.globals.size()) { return Fail("unknown global"); }
        if (op == 0x23) { Produce(Op::GlobalGet, m.globals[g].type, {g}); return true; }
        if (!m.globals[g].mutable_) { return Fail("global is immutable"); }
        Opd v;
        if (!Pop(m.globals[g].type, v)) { return false; }
        if (!Dead()) { Instr(Op::GlobalSet); Word(g); SlotWord(v.slot); }
        return true;
    }
    case 0x25: case 0x26: { // table.get, table.set
        const std::uint32_t t = r.U32();
        if (r.failed || !CheckTable(t)) { return false; }
        const ValType et = m.tables[t].type;
        if (op == 0x25) {
            Opd i;
            if (!Pop(ValType::I32, i)) { return false; }
            const std::uint32_t pos = std::uint32_t(stack.size());
            if (!Dead()) { Instr(Op::TableGet); SlotWord(Canon(pos)); Word(t); SlotWord(i.slot); }
            Push({Canon(pos), et});
            return true;
        }
        Opd v, i;
        if (!Pop(et, v) || !Pop(ValType::I32, i)) { return false; }
        if (!Dead()) { Instr(Op::TableSet); Word(t); SlotWord(i.slot); SlotWord(v.slot); }
        return true;
    }
    case 0x28: return Load(Op::Load32, ValType::I32, 2);
    case 0x29: return Load(Op::Load64, ValType::I64, 3);
    case 0x2a: return Load(Op::Load32, ValType::F32, 2);
    case 0x2b: return Load(Op::Load64, ValType::F64, 3);
    case 0x2c: return Load(Op::Load8S32, ValType::I32, 0);
    case 0x2d: return Load(Op::Load8U, ValType::I32, 0);
    case 0x2e: return Load(Op::Load16S32, ValType::I32, 1);
    case 0x2f: return Load(Op::Load16U, ValType::I32, 1);
    case 0x30: return Load(Op::Load8S64, ValType::I64, 0);
    case 0x31: return Load(Op::Load8U, ValType::I64, 0);
    case 0x32: return Load(Op::Load16S64, ValType::I64, 1);
    case 0x33: return Load(Op::Load16U, ValType::I64, 1);
    case 0x34: return Load(Op::Load32S64, ValType::I64, 2);
    case 0x35: return Load(Op::Load32, ValType::I64, 2);
    case 0x36: return Store(Op::Store32, ValType::I32, 2);
    case 0x37: return Store(Op::Store64, ValType::I64, 3);
    case 0x38: return Store(Op::Store32, ValType::F32, 2);
    case 0x39: return Store(Op::Store64, ValType::F64, 3);
    case 0x3a: return Store(Op::Store8, ValType::I32, 0);
    case 0x3b: return Store(Op::Store16, ValType::I32, 1);
    case 0x3c: return Store(Op::Store8, ValType::I64, 0);
    case 0x3d: return Store(Op::Store16, ValType::I64, 1);
    case 0x3e: return Store(Op::Store32, ValType::I64, 2);
    case 0x3f: case 0x40: { // memory.size, memory.grow
        const std::uint8_t zero = r.U8();
        if (r.failed) { return false; }
        if (zero != 0) { return Fail("zero byte expected"); }
        if (m.memories.empty()) { return Fail("unknown memory 0"); }
        if (op == 0x3f) {
            const std::uint32_t pos = std::uint32_t(stack.size());
            if (!Dead()) { Instr(Op::MemorySize); SlotWord(Canon(pos)); }
            Push({Canon(pos), ValType::I32});
            return true;
        }
        return Unary(Op::MemoryGrow, ValType::I32, ValType::I32);
    }
    case 0x41: { const std::int32_t v = r.S32(); if (r.failed) { return false; } Push({Const(std::uint32_t(v)), ValType::I32}); return true; }
    case 0x42: { const std::int64_t v = r.S64(); if (r.failed) { return false; } Push({Const(std::uint64_t(v)), ValType::I64}); return true; }
    case 0x43: { const std::uint32_t v = r.Fixed32(); if (r.failed) { return false; } Push({Const(v), ValType::F32}); return true; }
    case 0x44: { const std::uint64_t v = r.Fixed64(); if (r.failed) { return false; } Push({Const(v), ValType::F64}); return true; }
    case 0xd0: { ValType t; if (!ReadRefType(r, t)) { return false; } Push({Const(0), t}); return true; }
    case 0xd1: {
        Opd a;
        if (!PopAny(a)) { return false; }
        if (a.type != kUnknown && !IsRef(a.type)) { return Fail("type mismatch"); }
        Produce(Op::RefIsNull, ValType::I32, {a.slot});
        return true;
    }
    case 0xd2: {
        const std::uint32_t x = r.U32();
        if (r.failed) { return false; }
        if (x >= m.funcTypes.size()) { return Fail("unknown function"); }
        if (!d.refs.count(x)) { return Fail("undeclared function reference"); }
        const std::uint32_t pos = std::uint32_t(stack.size());
        if (!Dead()) { Instr(Op::RefFunc); SlotWord(Canon(pos)); Word(x); }
        Push({Canon(pos), ValType::FuncRef});
        return true;
    }
    case 0xfc: return Prefixed();
    default: break;
    }
    using V = ValType;
    switch (op) {
    case 0x45: return Unary(Op::I32Eqz, V::I32, V::I32);
    case 0x46: return Binary(Op::I32Eq, V::I32, V::I32);
    case 0x47: return Binary(Op::I32Ne, V::I32, V::I32);
    case 0x48: return Binary(Op::I32LtS, V::I32, V::I32);
    case 0x49: return Binary(Op::I32LtU, V::I32, V::I32);
    case 0x4a: return Binary(Op::I32GtS, V::I32, V::I32);
    case 0x4b: return Binary(Op::I32GtU, V::I32, V::I32);
    case 0x4c: return Binary(Op::I32LeS, V::I32, V::I32);
    case 0x4d: return Binary(Op::I32LeU, V::I32, V::I32);
    case 0x4e: return Binary(Op::I32GeS, V::I32, V::I32);
    case 0x4f: return Binary(Op::I32GeU, V::I32, V::I32);
    case 0x50: return Unary(Op::I64Eqz, V::I64, V::I32);
    case 0x51: return Binary(Op::I64Eq, V::I64, V::I32);
    case 0x52: return Binary(Op::I64Ne, V::I64, V::I32);
    case 0x53: return Binary(Op::I64LtS, V::I64, V::I32);
    case 0x54: return Binary(Op::I64LtU, V::I64, V::I32);
    case 0x55: return Binary(Op::I64GtS, V::I64, V::I32);
    case 0x56: return Binary(Op::I64GtU, V::I64, V::I32);
    case 0x57: return Binary(Op::I64LeS, V::I64, V::I32);
    case 0x58: return Binary(Op::I64LeU, V::I64, V::I32);
    case 0x59: return Binary(Op::I64GeS, V::I64, V::I32);
    case 0x5a: return Binary(Op::I64GeU, V::I64, V::I32);
    case 0x5b: return Binary(Op::F32Eq, V::F32, V::I32);
    case 0x5c: return Binary(Op::F32Ne, V::F32, V::I32);
    case 0x5d: return Binary(Op::F32Lt, V::F32, V::I32);
    case 0x5e: return Binary(Op::F32Gt, V::F32, V::I32);
    case 0x5f: return Binary(Op::F32Le, V::F32, V::I32);
    case 0x60: return Binary(Op::F32Ge, V::F32, V::I32);
    case 0x61: return Binary(Op::F64Eq, V::F64, V::I32);
    case 0x62: return Binary(Op::F64Ne, V::F64, V::I32);
    case 0x63: return Binary(Op::F64Lt, V::F64, V::I32);
    case 0x64: return Binary(Op::F64Gt, V::F64, V::I32);
    case 0x65: return Binary(Op::F64Le, V::F64, V::I32);
    case 0x66: return Binary(Op::F64Ge, V::F64, V::I32);
    case 0x67: return Unary(Op::I32Clz, V::I32, V::I32);
    case 0x68: return Unary(Op::I32Ctz, V::I32, V::I32);
    case 0x69: return Unary(Op::I32Popcnt, V::I32, V::I32);
    case 0x6a: return Binary(Op::I32Add, V::I32, V::I32);
    case 0x6b: return Binary(Op::I32Sub, V::I32, V::I32);
    case 0x6c: return Binary(Op::I32Mul, V::I32, V::I32);
    case 0x6d: return Binary(Op::I32DivS, V::I32, V::I32);
    case 0x6e: return Binary(Op::I32DivU, V::I32, V::I32);
    case 0x6f: return Binary(Op::I32RemS, V::I32, V::I32);
    case 0x70: return Binary(Op::I32RemU, V::I32, V::I32);
    case 0x71: return Binary(Op::I32And, V::I32, V::I32);
    case 0x72: return Binary(Op::I32Or, V::I32, V::I32);
    case 0x73: return Binary(Op::I32Xor, V::I32, V::I32);
    case 0x74: return Binary(Op::I32Shl, V::I32, V::I32);
    case 0x75: return Binary(Op::I32ShrS, V::I32, V::I32);
    case 0x76: return Binary(Op::I32ShrU, V::I32, V::I32);
    case 0x77: return Binary(Op::I32Rotl, V::I32, V::I32);
    case 0x78: return Binary(Op::I32Rotr, V::I32, V::I32);
    case 0x79: return Unary(Op::I64Clz, V::I64, V::I64);
    case 0x7a: return Unary(Op::I64Ctz, V::I64, V::I64);
    case 0x7b: return Unary(Op::I64Popcnt, V::I64, V::I64);
    case 0x7c: return Binary(Op::I64Add, V::I64, V::I64);
    case 0x7d: return Binary(Op::I64Sub, V::I64, V::I64);
    case 0x7e: return Binary(Op::I64Mul, V::I64, V::I64);
    case 0x7f: return Binary(Op::I64DivS, V::I64, V::I64);
    case 0x80: return Binary(Op::I64DivU, V::I64, V::I64);
    case 0x81: return Binary(Op::I64RemS, V::I64, V::I64);
    case 0x82: return Binary(Op::I64RemU, V::I64, V::I64);
    case 0x83: return Binary(Op::I64And, V::I64, V::I64);
    case 0x84: return Binary(Op::I64Or, V::I64, V::I64);
    case 0x85: return Binary(Op::I64Xor, V::I64, V::I64);
    case 0x86: return Binary(Op::I64Shl, V::I64, V::I64);
    case 0x87: return Binary(Op::I64ShrS, V::I64, V::I64);
    case 0x88: return Binary(Op::I64ShrU, V::I64, V::I64);
    case 0x89: return Binary(Op::I64Rotl, V::I64, V::I64);
    case 0x8a: return Binary(Op::I64Rotr, V::I64, V::I64);
    case 0x8b: return Unary(Op::F32Abs, V::F32, V::F32);
    case 0x8c: return Unary(Op::F32Neg, V::F32, V::F32);
    case 0x8d: return Unary(Op::F32Ceil, V::F32, V::F32);
    case 0x8e: return Unary(Op::F32Floor, V::F32, V::F32);
    case 0x8f: return Unary(Op::F32Trunc, V::F32, V::F32);
    case 0x90: return Unary(Op::F32Nearest, V::F32, V::F32);
    case 0x91: return Unary(Op::F32Sqrt, V::F32, V::F32);
    case 0x92: return Binary(Op::F32Add, V::F32, V::F32);
    case 0x93: return Binary(Op::F32Sub, V::F32, V::F32);
    case 0x94: return Binary(Op::F32Mul, V::F32, V::F32);
    case 0x95: return Binary(Op::F32Div, V::F32, V::F32);
    case 0x96: return Binary(Op::F32Min, V::F32, V::F32);
    case 0x97: return Binary(Op::F32Max, V::F32, V::F32);
    case 0x98: return Binary(Op::F32Copysign, V::F32, V::F32);
    case 0x99: return Unary(Op::F64Abs, V::F64, V::F64);
    case 0x9a: return Unary(Op::F64Neg, V::F64, V::F64);
    case 0x9b: return Unary(Op::F64Ceil, V::F64, V::F64);
    case 0x9c: return Unary(Op::F64Floor, V::F64, V::F64);
    case 0x9d: return Unary(Op::F64Trunc, V::F64, V::F64);
    case 0x9e: return Unary(Op::F64Nearest, V::F64, V::F64);
    case 0x9f: return Unary(Op::F64Sqrt, V::F64, V::F64);
    case 0xa0: return Binary(Op::F64Add, V::F64, V::F64);
    case 0xa1: return Binary(Op::F64Sub, V::F64, V::F64);
    case 0xa2: return Binary(Op::F64Mul, V::F64, V::F64);
    case 0xa3: return Binary(Op::F64Div, V::F64, V::F64);
    case 0xa4: return Binary(Op::F64Min, V::F64, V::F64);
    case 0xa5: return Binary(Op::F64Max, V::F64, V::F64);
    case 0xa6: return Binary(Op::F64Copysign, V::F64, V::F64);
    case 0xa7: return Unary(Op::I32WrapI64, V::I64, V::I32);
    case 0xa8: return Unary(Op::I32TruncF32S, V::F32, V::I32);
    case 0xa9: return Unary(Op::I32TruncF32U, V::F32, V::I32);
    case 0xaa: return Unary(Op::I32TruncF64S, V::F64, V::I32);
    case 0xab: return Unary(Op::I32TruncF64U, V::F64, V::I32);
    case 0xac: return Unary(Op::I64ExtendI32S, V::I32, V::I64);
    case 0xad: return Retype(V::I32, V::I64); // i64.extend_i32_u: i32 slots are kept zero-extended
    case 0xae: return Unary(Op::I64TruncF32S, V::F32, V::I64);
    case 0xaf: return Unary(Op::I64TruncF32U, V::F32, V::I64);
    case 0xb0: return Unary(Op::I64TruncF64S, V::F64, V::I64);
    case 0xb1: return Unary(Op::I64TruncF64U, V::F64, V::I64);
    case 0xb2: return Unary(Op::F32ConvertI32S, V::I32, V::F32);
    case 0xb3: return Unary(Op::F32ConvertI32U, V::I32, V::F32);
    case 0xb4: return Unary(Op::F32ConvertI64S, V::I64, V::F32);
    case 0xb5: return Unary(Op::F32ConvertI64U, V::I64, V::F32);
    case 0xb6: return Unary(Op::F32DemoteF64, V::F64, V::F32);
    case 0xb7: return Unary(Op::F64ConvertI32S, V::I32, V::F64);
    case 0xb8: return Unary(Op::F64ConvertI32U, V::I32, V::F64);
    case 0xb9: return Unary(Op::F64ConvertI64S, V::I64, V::F64);
    case 0xba: return Unary(Op::F64ConvertI64U, V::I64, V::F64);
    case 0xbb: return Unary(Op::F64PromoteF32, V::F32, V::F64);
    case 0xbc: return Retype(V::F32, V::I32); // reinterprets: the bits are already right
    case 0xbd: return Retype(V::F64, V::I64);
    case 0xbe: return Retype(V::I32, V::F32);
    case 0xbf: return Retype(V::I64, V::F64);
    case 0xc0: return Unary(Op::I32Extend8S, V::I32, V::I32);
    case 0xc1: return Unary(Op::I32Extend16S, V::I32, V::I32);
    case 0xc2: return Unary(Op::I64Extend8S, V::I64, V::I64);
    case 0xc3: return Unary(Op::I64Extend16S, V::I64, V::I64);
    case 0xc4: return Unary(Op::I64Extend32S, V::I64, V::I64);
    default: break;
    }
    if (op == 0xfd) { return Fail("SIMD is not supported"); }
    return Fail("illegal opcode");
}

bool Compiler::Prefixed() {
    const std::uint32_t sub = r.U32();
    if (r.failed) { return false; }
    using V = ValType;
    switch (sub) {
    case 0: return Unary(Op::I32TruncSatF32S, V::F32, V::I32);
    case 1: return Unary(Op::I32TruncSatF32U, V::F32, V::I32);
    case 2: return Unary(Op::I32TruncSatF64S, V::F64, V::I32);
    case 3: return Unary(Op::I32TruncSatF64U, V::F64, V::I32);
    case 4: return Unary(Op::I64TruncSatF32S, V::F32, V::I64);
    case 5: return Unary(Op::I64TruncSatF32U, V::F32, V::I64);
    case 6: return Unary(Op::I64TruncSatF64S, V::F64, V::I64);
    case 7: return Unary(Op::I64TruncSatF64U, V::F64, V::I64);
    case 8: { // memory.init
        const std::uint32_t seg = r.U32();
        const std::uint8_t zero = r.U8();
        if (r.failed) { return false; }
        if (zero != 0) { return Fail("zero byte expected"); }
        if (m.memories.empty()) { return Fail("unknown memory 0"); }
        if (!d.hasDataCount) { return Fail("data count section required"); }
        if (seg >= d.dataCount) { return Fail("unknown data segment"); }
        Opd n, s, dst;
        if (!Pop(V::I32, n) || !Pop(V::I32, s) || !Pop(V::I32, dst)) { return false; }
        if (!Dead()) { Instr(Op::MemoryInit); Word(seg); SlotWord(dst.slot); SlotWord(s.slot); SlotWord(n.slot); }
        return true;
    }
    case 9: {
        const std::uint32_t seg = r.U32();
        if (r.failed) { return false; }
        if (!d.hasDataCount) { return Fail("data count section required"); }
        if (seg >= d.dataCount) { return Fail("unknown data segment"); }
        if (!Dead()) { Instr(Op::DataDrop); Word(seg); }
        return true;
    }
    case 10: case 11: { // memory.copy, memory.fill
        const std::uint8_t z0 = r.U8();
        const std::uint8_t z1 = sub == 10 ? r.U8() : 0;
        if (r.failed) { return false; }
        if (z0 != 0 || z1 != 0) { return Fail("zero byte expected"); }
        if (m.memories.empty()) { return Fail("unknown memory 0"); }
        Opd n, b, a;
        if (!Pop(V::I32, n) || !Pop(V::I32, b) || !Pop(V::I32, a)) { return false; }
        if (!Dead()) { Instr(sub == 10 ? Op::MemoryCopy : Op::MemoryFill); SlotWord(a.slot); SlotWord(b.slot); SlotWord(n.slot); }
        return true;
    }
    case 12: { // table.init
        const std::uint32_t seg = r.U32();
        const std::uint32_t t = r.U32();
        if (r.failed || !CheckTable(t)) { return false; }
        if (seg >= m.elems.size()) { return Fail("unknown elem segment"); }
        if (m.elems[seg].type != m.tables[t].type) { return Fail("type mismatch"); }
        Opd n, s, dst;
        if (!Pop(V::I32, n) || !Pop(V::I32, s) || !Pop(V::I32, dst)) { return false; }
        if (!Dead()) { Instr(Op::TableInit); Word(seg); Word(t); SlotWord(dst.slot); SlotWord(s.slot); SlotWord(n.slot); }
        return true;
    }
    case 13: {
        const std::uint32_t seg = r.U32();
        if (r.failed) { return false; }
        if (seg >= m.elems.size()) { return Fail("unknown elem segment"); }
        if (!Dead()) { Instr(Op::ElemDrop); Word(seg); }
        return true;
    }
    case 14: { // table.copy
        const std::uint32_t dt = r.U32();
        const std::uint32_t st = r.U32();
        if (r.failed || !CheckTable(dt) || !CheckTable(st)) { return false; }
        if (m.tables[dt].type != m.tables[st].type) { return Fail("type mismatch"); }
        Opd n, s, dst;
        if (!Pop(V::I32, n) || !Pop(V::I32, s) || !Pop(V::I32, dst)) { return false; }
        if (!Dead()) { Instr(Op::TableCopy); Word(dt); Word(st); SlotWord(dst.slot); SlotWord(s.slot); SlotWord(n.slot); }
        return true;
    }
    case 15: { // table.grow
        const std::uint32_t t = r.U32();
        if (r.failed || !CheckTable(t)) { return false; }
        Opd n, init;
        if (!Pop(V::I32, n) || !Pop(m.tables[t].type, init)) { return false; }
        const std::uint32_t pos = std::uint32_t(stack.size());
        if (!Dead()) { Instr(Op::TableGrow); SlotWord(Canon(pos)); Word(t); SlotWord(init.slot); SlotWord(n.slot); }
        Push({Canon(pos), V::I32});
        return true;
    }
    case 16: { // table.size
        const std::uint32_t t = r.U32();
        if (r.failed || !CheckTable(t)) { return false; }
        const std::uint32_t pos = std::uint32_t(stack.size());
        if (!Dead()) { Instr(Op::TableSize); SlotWord(Canon(pos)); Word(t); }
        Push({Canon(pos), V::I32});
        return true;
    }
    case 17: { // table.fill
        const std::uint32_t t = r.U32();
        if (r.failed || !CheckTable(t)) { return false; }
        Opd n, v, i;
        if (!Pop(V::I32, n) || !Pop(m.tables[t].type, v) || !Pop(V::I32, i)) { return false; }
        if (!Dead()) { Instr(Op::TableFill); Word(t); SlotWord(i.slot); SlotWord(v.slot); SlotWord(n.slot); }
        return true;
    }
    default: return Fail("illegal opcode");
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Sections.

bool Decoder::Code(Reader& s) {
    const std::uint32_t count = s.U32();
    if (s.failed) { return false; }
    if (count != declaredFuncs) { return Fail("function and code section have inconsistent lengths"); }
    m.funcs.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t size = s.U32();
        if (s.failed) { return false; }
        if (std::uint64_t(s.end - s.p) < size) { return Fail("unexpected end"); }
        const std::uint32_t funcIndex = m.numImportedFuncs + i;
        const std::uint32_t typeIndex = m.funcTypes[funcIndex];
        CompiledFunc& f = m.funcs[i];
        f.typeIndex = typeIndex;
        Reader body{s.p, s.p + size, error};
        Reader saved = r;
        r = body;
        Compiler c(*this, f, m.info.types[typeIndex]);
        const bool ok = c.Run();
        const bool failed = r.failed;
        r = saved;
        if (!ok || failed) { r.failed = true; return false; }
        s.p += size;
    }
    return true;
}

bool Decoder::Section(std::uint8_t id, Reader& s) {
    auto vecCount = [&](std::uint32_t& n) { n = s.U32(); return !s.failed; };
    std::uint32_t n = 0;
    switch (id) {
    case 1: { // type
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            if (s.U8() != 0x60) { return s.failed ? false : Fail("integer representation too long"); }
            FuncType t;
            std::uint32_t np = s.U32();
            for (std::uint32_t k = 0; k < np && !s.failed; ++k) { ValType v; if (!ReadValType(s, v)) { return false; } t.params.push_back(v); }
            std::uint32_t nr = s.U32();
            for (std::uint32_t k = 0; k < nr && !s.failed; ++k) { ValType v; if (!ReadValType(s, v)) { return false; } t.results.push_back(v); }
            if (s.failed) { return false; }
            m.typeIds.push_back(InternType(t));
            m.info.types.push_back(std::move(t));
        }
        return true;
    }
    case 2: { // import
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            ImportDesc imp;
            imp.module = s.Name();
            imp.name = s.Name();
            const std::uint8_t kind = s.U8();
            if (s.failed) { return false; }
            switch (kind) {
            case 0: {
                imp.kind = ExternKind::Func, imp.typeIndex = s.U32();
                if (s.failed) { return false; }
                if (imp.typeIndex >= m.info.types.size()) { return Fail("unknown type"); }
                m.funcTypes.push_back(imp.typeIndex);
                ++m.numImportedFuncs;
                break;
            }
            case 1: {
                TableDesc t;
                if (!ReadRefType(s, t.type) || !Limits(s, t.min, t.max, t.hasMax, 0xffffffffu, "table size")) { return false; }
                imp.kind = ExternKind::Table, imp.typeIndex = std::uint32_t(m.tables.size());
                m.tables.push_back(t), ++m.numImportedTables;
                break;
            }
            case 2: {
                MemoryDesc md;
                if (!Limits(s, md.min, md.max, md.hasMax, 65536, "memory size must be at most 65536 pages (4GiB)")) { return false; }
                imp.kind = ExternKind::Memory, imp.typeIndex = std::uint32_t(m.memories.size());
                m.memories.push_back(md), ++m.numImportedMemories;
                break;
            }
            case 3: {
                GlobalDesc g{};
                if (!ReadValType(s, g.type)) { return false; }
                const std::uint8_t mut = s.U8();
                if (s.failed) { return false; }
                if (mut > 1) { return Fail("malformed mutability"); }
                g.mutable_ = mut == 1;
                imp.kind = ExternKind::Global, imp.typeIndex = std::uint32_t(m.globals.size());
                m.globals.push_back(g), ++m.numImportedGlobals;
                break;
            }
            default: return Fail("malformed import kind");
            }
            m.info.imports.push_back(std::move(imp));
        }
        if (m.memories.size() > 1) { return Fail("multiple memories"); }
        return true;
    }
    case 3: { // function
        if (!vecCount(n)) { return false; }
        declaredFuncs = n;
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t t = s.U32();
            if (s.failed) { return false; }
            if (t >= m.info.types.size()) { return Fail("unknown type"); }
            m.funcTypes.push_back(t);
        }
        return true;
    }
    case 4: { // table
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            TableDesc t;
            if (!ReadRefType(s, t.type) || !Limits(s, t.min, t.max, t.hasMax, 0xffffffffu, "table size")) { return false; }
            m.tables.push_back(t);
        }
        return true;
    }
    case 5: { // memory
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            MemoryDesc md;
            if (!Limits(s, md.min, md.max, md.hasMax, 65536, "memory size must be at most 65536 pages (4GiB)")) { return false; }
            m.memories.push_back(md);
        }
        if (m.memories.size() > 1) { return Fail("multiple memories"); }
        return true;
    }
    case 6: { // global
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            GlobalDesc g{};
            if (!ReadValType(s, g.type)) { return false; }
            const std::uint8_t mut = s.U8();
            if (s.failed) { return false; }
            if (mut > 1) { return Fail("malformed mutability"); }
            g.mutable_ = mut == 1;
            Reader saved = r; r = s;
            const bool ok = ConstExprOf(g.type, g.init);
            s = r; r = saved;
            if (!ok) { r.failed = true; return false; }
            m.globals.push_back(g);
        }
        return true;
    }
    case 7: { // export
        if (!vecCount(n)) { return false; }
        std::unordered_set<std::string> names;
        for (std::uint32_t i = 0; i < n; ++i) {
            ExportDesc e;
            e.name = s.Name();
            const std::uint8_t kind = s.U8();
            e.index = s.U32();
            if (s.failed) { return false; }
            if (kind > 3) { return Fail("malformed export kind"); }
            e.kind = ExternKind(kind);
            const std::size_t limit = e.kind == ExternKind::Func ? m.funcTypes.size() : e.kind == ExternKind::Table ? m.tables.size()
                                    : e.kind == ExternKind::Memory ? m.memories.size() : m.globals.size();
            if (e.index >= limit) {
                return Fail(e.kind == ExternKind::Func ? "unknown function" : e.kind == ExternKind::Table ? "unknown table"
                          : e.kind == ExternKind::Memory ? "unknown memory" : "unknown global");
            }
            if (!names.insert(e.name).second) { return Fail("duplicate export name"); }
            if (e.kind == ExternKind::Func) { refs.insert(e.index); }
            m.info.exports.push_back(std::move(e));
        }
        return true;
    }
    case 8: { // start
        const std::uint32_t f = s.U32();
        if (s.failed) { return false; }
        if (f >= m.funcTypes.size()) { return Fail("unknown function"); }
        const FuncType& t = m.info.types[m.funcTypes[f]];
        if (!t.params.empty() || !t.results.empty()) { return Fail("start function"); }
        m.start = f;
        return true;
    }
    case 9: { // element
        if (!vecCount(n)) { return false; }
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t flags = s.U32();
            if (s.failed) { return false; }
            if (flags > 7) { return Fail("malformed elements segment kind"); }
            ElemSegment seg;
            const bool passiveOrDecl = flags & 1, explicitTable = flags & 2, exprs = flags & 4;
            seg.mode = !passiveOrDecl ? ElemSegment::Active : explicitTable ? ElemSegment::Declarative : ElemSegment::Passive;
            if (seg.mode == ElemSegment::Active) {
                if (explicitTable) { seg.table = s.U32(); }
                if (s.failed) { return false; }
                if (seg.table >= m.tables.size()) { return Fail("unknown table"); }
                Reader saved = r; r = s;
                const bool ok = ConstExprOf(ValType::I32, seg.offset);
                s = r; r = saved;
                if (!ok) { r.failed = true; return false; }
            }
            if (passiveOrDecl || explicitTable) {
                if (exprs) { if (!ReadRefType(s, seg.type)) { return false; } }
                else {
                    const std::uint8_t kind = s.U8();
                    if (s.failed) { return false; }
                    if (kind != 0) { return Fail("malformed element kind"); }
                    seg.type = ValType::FuncRef;
                }
            }
            const std::uint32_t count = s.U32();
            if (s.failed) { return false; }
            for (std::uint32_t k = 0; k < count; ++k) {
                ConstExpr e;
                if (exprs) {
                    Reader saved = r; r = s;
                    const bool ok = ConstExprOf(seg.type, e);
                    s = r; r = saved;
                    if (!ok) { r.failed = true; return false; }
                } else {
                    const std::uint32_t f = s.U32();
                    if (s.failed) { return false; }
                    if (f >= m.funcTypes.size()) { return Fail("unknown function"); }
                    refs.insert(f);
                    e = {ConstExpr::RefFunc, f};
                }
                seg.items.push_back(e);
            }
            if (seg.mode == ElemSegment::Active && m.tables[seg.table].type != seg.type) { return Fail("type mismatch"); }
            m.elems.push_back(std::move(seg));
        }
        return true;
    }
    case 12: { // data count
        dataCount = s.U32();
        if (s.failed) { return false; }
        hasDataCount = true;
        return true;
    }
    case 10: return Code(s);
    case 11: { // data
        if (!vecCount(n)) { return false; }
        if (hasDataCount && n != dataCount) { return Fail("data count and data section have inconsistent lengths"); }
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t flags = s.U32();
            if (s.failed) { return false; }
            if (flags > 2) { return Fail("malformed data segment kind"); }
            DataSegment seg;
            seg.active = flags != 1;
            if (seg.active) {
                std::uint32_t mem = 0;
                if (flags == 2) { mem = s.U32(); }
                if (s.failed) { return false; }
                if (mem >= m.memories.size()) { return Fail("unknown memory"); }
                Reader saved = r; r = s;
                const bool ok = ConstExprOf(ValType::I32, seg.offset);
                s = r; r = saved;
                if (!ok) { r.failed = true; return false; }
            }
            const std::uint32_t len = s.U32();
            if (s.failed) { return false; }
            if (std::uint64_t(s.end - s.p) < len) { return Fail("unexpected end of section or function"); }
            seg.bytes.assign(s.p, s.p + len);
            s.p += len;
            m.datas.push_back(std::move(seg));
        }
        return true;
    }
    default: return Fail("malformed section id");
    }
}

} // namespace

namespace {
constexpr const char* kOpNames[] = {
#define MACRO_WASM_NAME(name, n) #name,
    MACRO_WASM_OPS(MACRO_WASM_NAME)
#undef MACRO_WASM_NAME
};

/// Calls `f(at, op)` for each instruction of an IR stream (BrTable's length comes from its count).
template <class F> void ForEachInstr(const std::vector<std::uint32_t>& code, F&& f) {
    for (std::size_t at = 0; at < code.size();) {
        const Op op = Op(code[at]);
        f(at, op);
        at += op == Op::BrTable ? 4 + code[at + 2] : kOpWords[std::size_t(op)];
    }
}

/// MACRO_WASM_DUMP_IR=1: each function's IR, one instruction a line (opcode name, operand words).
void DumpIr(const Module& m) {
    for (std::size_t i = 0; i < m.funcs.size(); ++i) {
        const CompiledFunc& f = m.funcs[i];
        std::fprintf(stderr, "func %zu (locals %u, consts at %u):\n", i + m.numImportedFuncs, f.numLocals, f.constBase);
        ForEachInstr(f.code, [&](std::size_t at, Op op) {
            std::fprintf(stderr, "  %4zu %s", at, kOpNames[std::size_t(op)]);
            const std::size_t n = op == Op::BrTable ? 3 + f.code[at + 2] : kOpWords[std::size_t(op)] - 1u;
            for (std::size_t k = 1; k <= n; ++k) { std::fprintf(stderr, " %u", f.code[at + k]); }
            std::fprintf(stderr, "\n");
        });
    }
}
} // namespace

/// Interpreter superinstructions: frequent adjacent pairs become one instruction (one dispatch instead of two). The
/// pair keeps its words (the second opcode word is left unused), so branch targets stay valid; a pair is fused only
/// when nothing branches to its second half. Only for modules the interpreter runs (the JITs read the plain IR).
void FuseForInterpreter(CompiledFunc& f) {
    std::vector<std::uint32_t>& c = f.code;
    std::vector<bool> target(c.size() + 1, false);
    ForEachInstr(c, [&](std::size_t at, Op op) {
        switch (op) {
        case Op::Br: target[c[at + 1]] = true; break;
        case Op::BrIf: case Op::BrUnless: case Op::BrIfI32Eqz: case Op::BrIfI32Nez: target[c[at + 2]] = true; break;
        case Op::BrTable: for (std::uint32_t k = 0; k <= c[at + 2]; ++k) { target[c[at + 3 + k]] = true; } break;
        default:
            if (op >= Op::BrIfI32Eq && op <= Op::BrIfI32GeU) { target[c[at + 3]] = true; }
            break;
        }
    });
    std::vector<std::size_t> starts;
    ForEachInstr(c, [&](std::size_t at, Op) { starts.push_back(at); });
    for (std::size_t i = 0; i + 1 < starts.size(); ++i) {
        const std::size_t a = starts[i], b = starts[i + 1];
        if (target[b]) { continue; }
        const Op x = Op(c[a]), y = Op(c[b]);
        Op fused = Op::Count;
        if (x == Op::I32And && y == Op::Load32 && c[b + 2] == c[a + 1]) { fused = Op::I32AndLoad32; }
        else if (x == Op::Load32 && y == Op::I32Add) { fused = Op::Load32I32Add; }
        else if (x == Op::I32Add && y == Op::I32Add) { fused = Op::I32AddI32Add; }
        else if ((x == Op::I32Add || x == Op::I32Sub) && (y == Op::BrIf || y == Op::BrIfI32Nez) && c[b + 1] == c[a + 1]) { fused = x == Op::I32Add ? Op::I32AddBrIf : Op::I32SubBrIf; }
        if (fused == Op::Count) { continue; }
        c[a] = std::uint32_t(fused);
        ++i; // (the second half is taken)
    }
}

std::shared_ptr<Module> Decode(std::span<const std::uint8_t> bytes, const CompileOptions& options, std::string* error) {
    auto module = std::make_shared<Module>();
    module->options = options;
#if defined(__wasm__)
    if (options.browser) { module->browserBytes.assign(bytes.begin(), bytes.end()); }
#endif
    Decoder d{*module, Reader{bytes.data(), bytes.data() + bytes.size(), error}, error, false, 0, 0, {}};
    Reader& r = d.r;
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "\0asm", 4) != 0) { r.Fail("magic header not detected"); return nullptr; }
    r.p += 4;
    if (bytes.size() < 8 || r.Fixed32() != 1) { r.Fail("unknown binary version"); return nullptr; }
    // section order: type import function table memory global export start element datacount code data
    static const int rank[13] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 10};
    int lastRank = 0;
    bool sawCode = false;
    while (!r.Eof()) {
        const std::uint8_t id = r.U8();
        const std::uint32_t size = r.U32();
        if (r.failed) { return nullptr; }
        if (std::uint64_t(r.end - r.p) < size) { r.Fail("length out of bounds"); return nullptr; }
        if (id > 12) { r.Fail("malformed section id"); return nullptr; }
        Reader s{r.p, r.p + size, error};
        if (id == 0) { // custom section: a name, then anything
            s.Name();
            if (s.failed) { r.failed = true; if (error && error->empty()) { *error = "unexpected end"; } return nullptr; }
            r.p += size;
            continue;
        }
        if (rank[id] <= lastRank) { r.Fail("unexpected content after last section"); return nullptr; }
        lastRank = rank[id];
        sawCode |= id == 10;
        if (!d.Section(id, s)) { return nullptr; }
        if (!s.failed && s.p != s.end) { r.Fail("section size mismatch"); return nullptr; }
        if (s.failed || r.failed) { return nullptr; }
        r.p += size;
    }
    if (d.declaredFuncs != 0 && !sawCode) { r.Fail("function and code section have inconsistent lengths"); return nullptr; }
    if (d.hasDataCount && d.dataCount != module->datas.size()) { r.Fail("data count and data section have inconsistent lengths"); return nullptr; }
    if (options.jit && JitAvailable()) { module->jit = JitCompile(*module, nullptr); } // null: interpret
    if (!module->jit) { for (CompiledFunc& f : module->funcs) { FuseForInterpreter(f); } }
    if (std::getenv("MACRO_WASM_DUMP_IR")) { DumpIr(*module); }
    return module;
}

} // namespace macro::wasm
