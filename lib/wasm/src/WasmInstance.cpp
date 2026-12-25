// WebAssembly instances: linking, initialisation and the register-IR interpreter.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include "WasmInternal.hpp"
#include "WasmJit.hpp"

static_assert(std::endian::native == std::endian::little, "the wasm runtime assumes a little-endian host");

namespace macro::wasm {

// ---------------------------------------------------------------------------------------------------------------
// Imports / objects

void Imports::AddFunction(std::string module, std::string name, FuncType type, HostFn fn) {
    auto f = std::make_shared<FuncInst>();
    f->typeId = InternType(type), f->type = std::move(type), f->host = std::move(fn);
    Add(std::move(module), std::move(name), std::move(f));
}
void Imports::Add(std::string module, std::string name, std::shared_ptr<FuncInst> func) { m_entries.push_back({std::move(module), std::move(name), ExternKind::Func, std::move(func)}); }
void Imports::Add(std::string module, std::string name, std::shared_ptr<MemoryInst> memory) { m_entries.push_back({std::move(module), std::move(name), ExternKind::Memory, std::move(memory)}); }
void Imports::Add(std::string module, std::string name, std::shared_ptr<TableInst> table) { m_entries.push_back({std::move(module), std::move(name), ExternKind::Table, std::move(table)}); }
void Imports::Add(std::string module, std::string name, std::shared_ptr<GlobalInst> global) { m_entries.push_back({std::move(module), std::move(name), ExternKind::Global, std::move(global)}); }
void Imports::AddInstance(std::string as, const Instance& instance) {
    for (const ExportDesc& e : instance.m_module->info.exports) {
        std::shared_ptr<void> object;
        switch (e.kind) {
        case ExternKind::Func: object = instance.m_funcs[e.index]; break;
        case ExternKind::Table: object = instance.m_tables[e.index]; break;
        case ExternKind::Memory: object = instance.m_memories[e.index]; break;
        case ExternKind::Global: object = instance.m_globals[e.index]; break;
        }
        // later entries shadow earlier ones with the same name (re-registering a module name)
        m_entries.insert(m_entries.begin(), {as, e.name, e.kind, std::move(object)});
    }
}
const Imports::Entry* Imports::Find(std::string_view module, std::string_view name) const {
    for (const Entry& e : m_entries) {
        if (e.module == module && e.name == name) { return &e; }
    }
    return nullptr;
}

std::int32_t MemoryInst::Grow(std::uint32_t pages, std::uint32_t cap) {
    const std::uint32_t old = Pages();
    const std::uint64_t want = std::uint64_t(old) + pages;
    if (want > std::min<std::uint32_t>(maxPages, cap)) { return -1; }
    bytes.resize(std::size_t(want) * 65536, 0);
    return std::int32_t(old);
}

Instance::~Instance() { if (m_external > 0) { BrowserDestroy(m_external); } }

std::int64_t Instance::NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

namespace {
std::uint64_t EvalConst(const ConstExpr& e, const std::vector<std::shared_ptr<GlobalInst>>& globals,
                        const std::vector<std::shared_ptr<FuncInst>>& funcs) {
    switch (e.kind) {
    case ConstExpr::Value: return e.bits;
    case ConstExpr::GlobalGet: return globals[std::size_t(e.bits)]->bits;
    case ConstExpr::RefFunc: return std::uint64_t(reinterpret_cast<std::uintptr_t>(funcs[std::size_t(e.bits)].get()));
    case ConstExpr::RefNull: return 0;
    }
    return 0;
}
// A deliberate leak (below) told to LeakSanitizer, so sanitizer runs still report every other leak.
#if defined(__SANITIZE_ADDRESS__)
#define MACRO_LSAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MACRO_LSAN 1
#endif
#endif
#if MACRO_LSAN
extern "C" void __lsan_ignore_object(const void* p);
void IgnoreLeak(const void* p) { __lsan_ignore_object(p); }
#else
void IgnoreLeak(const void*) {}
#endif
} // namespace

std::unique_ptr<Instance> Instance::Instantiate(std::shared_ptr<Module> module, const Imports& imports, const Limits& limits, std::string* error) {
    auto fail = [&](std::string message) -> std::unique_ptr<Instance> { if (error) { *error = std::move(message); } return nullptr; };
    std::unique_ptr<Instance> inst(new Instance());
    inst->m_module = module;
    inst->m_limits = limits;
    const Module& m = *module;
    // imports
    std::size_t tableImport = 0, memoryImport = 0, globalImport = 0;
    for (const ImportDesc& imp : m.info.imports) {
        const Imports::Entry* e = imports.Find(imp.module, imp.name);
        if (!e) { return fail("unknown import " + imp.module + "." + imp.name); }
        if (e->kind != imp.kind) { return fail("incompatible import type " + imp.module + "." + imp.name); }
        switch (imp.kind) {
        case ExternKind::Func: {
            auto f = std::static_pointer_cast<FuncInst>(e->object);
            if (f->typeId != m.typeIds[imp.typeIndex]) { return fail("incompatible import type " + imp.module + "." + imp.name); }
            inst->m_funcs.push_back(std::move(f));
            break;
        }
        case ExternKind::Table: {
            auto t = std::static_pointer_cast<TableInst>(e->object);
            const TableDesc& d = m.tables[tableImport++];
            if (t->type != d.type || t->elements.size() < d.min || (d.hasMax && (!t->hasMax || t->max > d.max))) {
                return fail("incompatible import type " + imp.module + "." + imp.name);
            }
            inst->m_tables.push_back(std::move(t));
            break;
        }
        case ExternKind::Memory: {
            auto mem = std::static_pointer_cast<MemoryInst>(e->object);
            const MemoryDesc& d = m.memories[memoryImport++];
            if (mem->Pages() < d.min || (d.hasMax && (!mem->hasMax || mem->maxPages > d.max))) {
                return fail("incompatible import type " + imp.module + "." + imp.name);
            }
            inst->m_memories.push_back(std::move(mem));
            break;
        }
        case ExternKind::Global: {
            auto g = std::static_pointer_cast<GlobalInst>(e->object);
            const GlobalDesc& d = m.globals[globalImport++];
            if (g->type != d.type || g->mutable_ != d.mutable_) { return fail("incompatible import type " + imp.module + "." + imp.name); }
            inst->m_globals.push_back(std::move(g));
            break;
        }
        }
    }
    // own functions, tables, memories, globals
    for (std::size_t i = 0; i < m.funcs.size(); ++i) {
        auto f = std::make_shared<FuncInst>();
        const std::uint32_t index = m.numImportedFuncs + std::uint32_t(i);
        f->typeId = m.typeIds[m.funcTypes[index]], f->type = m.info.types[m.funcTypes[index]];
        f->owner = inst.get(), f->index = index;
        inst->m_funcs.push_back(std::move(f));
    }
    if (!m.browserBytes.empty()) { // the page's engine runs it: nothing more to build here
        if (m.numImportedTables || m.numImportedMemories || m.numImportedGlobals) { return fail("browser engine: function imports only"); }
        std::string why;
        if (!inst->BrowserCreate(&why)) { return fail("browser engine: " + why); }
        return inst;
    }
    for (std::size_t i = m.numImportedTables; i < m.tables.size(); ++i) {
        const TableDesc& d = m.tables[i];
        if (d.min > limits.maxTableSize) { return fail("table too large for this host"); }
        auto t = std::make_shared<TableInst>();
        t->type = d.type, t->elements.assign(d.min, 0), t->max = d.max, t->hasMax = d.hasMax;
        inst->m_tables.push_back(std::move(t));
    }
    for (std::size_t i = m.numImportedMemories; i < m.memories.size(); ++i) {
        const MemoryDesc& d = m.memories[i];
        if (d.min > limits.maxMemoryPages) { return fail("memory too large for this host"); }
        auto mem = std::make_shared<MemoryInst>();
        mem->bytes.assign(std::size_t(d.min) * 65536, 0);
        mem->maxPages = d.hasMax ? d.max : 65536, mem->hasMax = d.hasMax;
        inst->m_memories.push_back(std::move(mem));
    }
    for (std::size_t i = m.numImportedGlobals; i < m.globals.size(); ++i) {
        const GlobalDesc& d = m.globals[i];
        auto g = std::make_shared<GlobalInst>();
        g->type = d.type, g->mutable_ = d.mutable_, g->bits = EvalConst(d.init, inst->m_globals, inst->m_funcs);
        inst->m_globals.push_back(std::move(g));
    }
    for (const auto& g : inst->m_globals) { inst->m_globalBits.push_back(&g->bits); }
    inst->m_stack.assign(limits.stackSlots, 0);
    // element segments: evaluate all, then apply the active ones in order
    inst->m_elemValues.resize(m.elems.size());
    for (std::size_t i = 0; i < m.elems.size(); ++i) {
        for (const ConstExpr& e : m.elems[i].items) { inst->m_elemValues[i].push_back(EvalConst(e, inst->m_globals, inst->m_funcs)); }
    }
    inst->m_droppedData.assign(m.datas.size(), false);
    auto trapOut = [&](Trap t) {
        // Segments already written to an imported table may hold this instance's functions (the spec keeps
        // them callable): keep the instance alive rather than leave dangling references (rare; costs a leak).
        if (m.numImportedTables) { IgnoreLeak(inst.release()); }
        return fail(TrapName(t));
    };
    for (std::size_t i = 0; i < m.elems.size(); ++i) {
        const ElemSegment& seg = m.elems[i];
        if (seg.mode == ElemSegment::Active) {
            const std::uint64_t offset = std::uint32_t(EvalConst(seg.offset, inst->m_globals, inst->m_funcs));
            TableInst& t = *inst->m_tables[seg.table];
            const std::vector<std::uint64_t>& vals = inst->m_elemValues[i];
            if (offset + vals.size() > t.elements.size()) { return trapOut(Trap::TableOutOfBounds); }
            std::copy(vals.begin(), vals.end(), t.elements.begin() + std::ptrdiff_t(offset));
        }
        if (seg.mode != ElemSegment::Passive) { inst->m_elemValues[i].clear(); }
    }
    for (std::size_t i = 0; i < m.datas.size(); ++i) {
        const DataSegment& seg = m.datas[i];
        if (!seg.active) { continue; }
        const std::uint64_t offset = std::uint32_t(EvalConst(seg.offset, inst->m_globals, inst->m_funcs));
        MemoryInst& mem = *inst->m_memories[0];
        if (offset + seg.bytes.size() > mem.bytes.size()) { return trapOut(Trap::MemoryOutOfBounds); }
        if (!seg.bytes.empty()) { std::memcpy(mem.bytes.data() + offset, seg.bytes.data(), seg.bytes.size()); }
        inst->m_droppedData[i] = true;
    }
    if (m.start >= 0) {
        const Trap t = inst->Call(*inst->m_funcs[std::size_t(m.start)], {}, nullptr);
        if (t != Trap::None) { return trapOut(t); }
    }
    return inst;
}

std::shared_ptr<FuncInst> Instance::ExportedFunction(std::string_view name) const {
    for (const ExportDesc& e : m_module->info.exports) { if (e.kind == ExternKind::Func && e.name == name) { return m_funcs[e.index]; } }
    return nullptr;
}
std::shared_ptr<MemoryInst> Instance::ExportedMemory(std::string_view name) const {
    for (const ExportDesc& e : m_module->info.exports) { if (e.kind == ExternKind::Memory && e.name == name) { return m_memories[e.index]; } }
    return nullptr;
}
std::shared_ptr<TableInst> Instance::ExportedTable(std::string_view name) const {
    for (const ExportDesc& e : m_module->info.exports) { if (e.kind == ExternKind::Table && e.name == name) { return m_tables[e.index]; } }
    return nullptr;
}
std::shared_ptr<GlobalInst> Instance::ExportedGlobal(std::string_view name) const {
    for (const ExportDesc& e : m_module->info.exports) { if (e.kind == ExternKind::Global && e.name == name) { return m_globals[e.index]; } }
    return nullptr;
}

Trap Instance::Call(std::string_view exportName, std::span<const Value> args, std::vector<Value>* results) {
    const std::shared_ptr<FuncInst> f = ExportedFunction(exportName);
    if (!f) { m_trapMessage = "no exported function " + std::string(exportName); return Trap::HostError; }
    return Call(*f, args, results);
}

Trap Instance::Call(const FuncInst& func, std::span<const Value> args, std::vector<Value>* results) {
    if (args.size() != func.type.params.size()) { m_trapMessage = "wrong argument count"; return Trap::HostError; }
    Instance& runner = func.owner ? *func.owner : *this;
    if (runner.m_external > 0) { // the page's engine
        std::uint64_t slots[64] = {};
        if (func.type.params.size() > 64 || func.type.results.size() > 64) { m_trapMessage = "too many values for the browser bridge"; return Trap::HostError; }
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i].type != func.type.params[i]) { m_trapMessage = "wrong argument type"; return Trap::HostError; }
            slots[i] = args[i].bits;
        }
        const Trap t = runner.BrowserCall(func, slots);
        if (t == Trap::None && results) {
            for (std::size_t i = 0; i < func.type.results.size(); ++i) { results->push_back({func.type.results[i], slots[i]}); }
        }
        return t;
    }
    std::uint64_t* slots = runner.m_reentry ? runner.m_reentry : runner.m_stack.data();
    const std::size_t need = std::max(func.type.params.size(), func.type.results.size());
    if (slots + need > runner.m_stack.data() + runner.m_stack.size()) { return Trap::CallStackExhausted; }
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i].type != func.type.params[i]) { m_trapMessage = "wrong argument type"; return Trap::HostError; }
        slots[i] = args[i].bits;
    }
    const Trap t = runner.Run(func, slots);
    if (t == Trap::None && results) {
        for (std::size_t i = 0; i < func.type.results.size(); ++i) {
            const ValType rt = func.type.results[i];
            std::uint64_t bits = slots[i];
            if (rt == ValType::I32 || rt == ValType::F32) { bits &= 0xffffffffu; }
            results->push_back({rt, bits});
        }
    }
    return t;
}

// ---------------------------------------------------------------------------------------------------------------
// Interpreter

namespace {
inline float F32Of(std::uint64_t s) { return std::bit_cast<float>(std::uint32_t(s)); }
inline double F64Of(std::uint64_t s) { return std::bit_cast<double>(s); }
inline std::uint64_t BitsF32(float f) { return std::bit_cast<std::uint32_t>(f); }
inline std::uint64_t BitsF64(double f) { return std::bit_cast<std::uint64_t>(f); }

template <typename F> F WasmMin(F a, F b) {
    if (a != a || b != b) { return a + b; }
    if (a == b) { return std::signbit(a) ? a : b; }
    return a < b ? a : b;
}
template <typename F> F WasmMax(F a, F b) {
    if (a != a || b != b) { return a + b; }
    if (a == b) { return std::signbit(a) ? b : a; }
    return a > b ? a : b;
}
template <typename F> F WasmNearest(F a) { return std::nearbyint(a); }
/// Rounding with wasm's NaN rule: a NaN comes out quiet. (Clang's roundss quiets a signalling NaN; GCC's and MSVC's
/// libm floor / ceil / trunc / nearbyint can hand it back unchanged.)
template <typename F, typename Fn> F Rounded(F a, Fn fn) { // (NaN tested on the bits: fast-math builds assume no NaNs)
    if constexpr (sizeof(F) == 4) {
        const std::uint32_t u = std::bit_cast<std::uint32_t>(a);
        if ((u & 0x7f800000u) == 0x7f800000u && (u & 0x007fffffu)) { return std::bit_cast<F>(u | 0x00400000u); }
    } else {
        const std::uint64_t u = std::bit_cast<std::uint64_t>(a);
        if ((u & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (u & 0x000fffffffffffffull)) { return std::bit_cast<F>(u | 0x0008000000000000ull); }
    }
    return fn(a);
}

// float -> int with range check: returns false when NaN (invalid) or out of range (overflow)
template <typename I, typename F> Trap TruncChecked(F x, I& out, F lo, F hi, bool loInclusive) {
    if (x != x) { return Trap::InvalidConversion; }
    if ((loInclusive ? x <= lo : x < lo) || x >= hi) { return Trap::IntegerOverflow; }
    out = I(x);
    return Trap::None;
}
template <typename I, typename F> I TruncSat(F x) {
    if (x != x) { return 0; }
    if (x <= F(std::numeric_limits<I>::min())) { return std::numeric_limits<I>::min(); }
    if (x >= F(std::numeric_limits<I>::max())) { return std::numeric_limits<I>::max(); }
    return I(x);
}
} // namespace

struct Interpreter {
    struct Frame {
        const std::uint32_t* code;
        const std::uint32_t* pc;
        std::uint64_t* fp;
        Instance* inst;
    };

    /// Runs function `entryFunc` of `entryInst`, or (raw != null) the IR at `raw` in the current frame until its Return.
    static Trap Execute(Instance* root, Instance* entryInst, std::uint32_t entryFunc, std::uint64_t* entryFp, const std::uint32_t* raw = nullptr);
};

Trap JitAccess::Step(Instance& root, Instance& inst, std::uint64_t* fp, const std::uint32_t* code) {
    return Interpreter::Execute(&root, &inst, 0, fp, code);
}

Trap Instance::Run(const FuncInst& func, std::uint64_t* slots) {
    if (!func.owner) {
        std::uint64_t* saved = m_reentry;
        m_reentry = slots + std::max(func.type.params.size(), func.type.results.size()) + 1;
        const Trap t = func.host(*this, slots);
        m_reentry = saved;
        return t;
    }
    if (func.owner->m_module->jit) { return JitRun(*this, *func.owner, func.index, slots); }
    return Interpreter::Execute(this, func.owner, func.index, slots);
}

Trap Interpreter::Execute(Instance* root, Instance* inst, std::uint32_t entryFunc, std::uint64_t* fp, const std::uint32_t* raw) {
    std::vector<Frame> frames;
    frames.reserve(64);
    std::uint64_t* const stackEnd = root->m_stack.data() + root->m_stack.size();
    const std::uint32_t maxDepth = root->m_limits.maxCallDepth;
    const Module* mod = inst->m_module.get();
    std::uint8_t* mem = nullptr;
    std::uint64_t memSize = 0;
    auto reloadMemory = [&] {
        if (inst->m_memories.empty()) { mem = nullptr, memSize = 0; return; }
        MemoryInst& mi = *inst->m_memories[0];
        mem = mi.bytes.data(), memSize = mi.bytes.size();
    };
    reloadMemory();
    const std::uint32_t* code = nullptr;
    const std::uint32_t* pc = nullptr;
    Trap trap = Trap::None;

    // enters wasm function `index` of `inst` with its frame at fp (arguments in place)
    auto enter = [&](std::uint32_t index) -> bool {
        const CompiledFunc& f = mod->funcs[index - mod->numImportedFuncs];
        if (fp + f.frameSlots > stackEnd || frames.size() >= maxDepth) { trap = Trap::CallStackExhausted; return false; }
        if (f.numLocals > f.numParams) { std::memset(fp + f.numParams, 0, (f.numLocals - f.numParams) * sizeof(std::uint64_t)); }
        if (!f.consts.empty()) { std::memcpy(fp + f.constBase, f.consts.data(), f.consts.size() * sizeof(std::uint64_t)); }
        code = f.code.data(), pc = code;
        return true;
    };
    if (raw) { code = pc = raw; }
    else if (!enter(entryFunc)) { return trap; }

#define S(i) fp[pc[i]]
#define U32(i) std::uint32_t(S(i))
#define I32(i) std::int32_t(std::uint32_t(S(i)))
#define I64(i) std::int64_t(S(i))
#define F32(i) F32Of(S(i))
#define F64(i) F64Of(S(i))
#define TRAP(t) do { trap = (t); goto trapped; } while (0)

#if defined(__GNUC__) || defined(__clang__)
#define MACRO_WASM_LABEL(name, n) &&L_##name,
    static void* const labels[] = {MACRO_WASM_OPS(MACRO_WASM_LABEL)};
#undef MACRO_WASM_LABEL
#define NEXT() goto *labels[*pc]
#define OP(name) L_##name:
    NEXT();
    {
#else
#define NEXT() continue
#define OP(name) case Op::name:
    for (;;) {
        switch (Op(*pc)) {
#endif

    OP(Unreachable) TRAP(Trap::Unreachable);
    OP(Fuel) {
        root->m_fuel -= std::int64_t(pc[1]);
        if (root->m_fuel < 0) { TRAP(Trap::OutOfFuel); }
        if (root->m_interrupt.load(std::memory_order_relaxed)) { TRAP(Trap::Interrupted); }
        if (root->m_deadlineNs && --root->m_clockCountdown == 0) {
            root->m_clockCountdown = 256;
            if (Instance::NowNs() > root->m_deadlineNs) { TRAP(Trap::Interrupted); }
        }
        pc += 2; NEXT();
    }
    OP(Copy) { S(1) = S(2); pc += 3; NEXT(); }
    OP(Br) { pc = code + pc[1]; NEXT(); }
    OP(BrIf) { pc = U32(1) ? code + pc[2] : pc + 3; NEXT(); }
    OP(BrUnless) { pc = U32(1) ? pc + 3 : code + pc[2]; NEXT(); }
    OP(BrTable) {
        const std::uint32_t i = U32(1), n = pc[2];
        pc = code + pc[3 + std::min(i, n)];
        NEXT();
    }
    OP(BrIfI32Eqz) { pc = U32(1) == 0 ? code + pc[2] : pc + 3; NEXT(); }
    OP(BrIfI32Nez) { pc = U32(1) != 0 ? code + pc[2] : pc + 3; NEXT(); }
    OP(BrIfI32Eq) { pc = U32(1) == U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32Ne) { pc = U32(1) != U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32LtS) { pc = I32(1) < I32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32LtU) { pc = U32(1) < U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32GtS) { pc = I32(1) > I32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32GtU) { pc = U32(1) > U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32LeS) { pc = I32(1) <= I32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32LeU) { pc = U32(1) <= U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32GeS) { pc = I32(1) >= I32(2) ? code + pc[3] : pc + 4; NEXT(); }
    OP(BrIfI32GeU) { pc = U32(1) >= U32(2) ? code + pc[3] : pc + 4; NEXT(); }
    // superinstructions (WasmDecode.cpp FuseForInterpreter): the second instruction's operands stay where they were,
    // after its (now unused) opcode word, so the pair is as long as before and no branch offset moved
    OP(I32AndLoad32) { // and d, a, b; load32 d2, d, off
        S(1) = std::uint32_t(U32(2) & U32(3));
        const std::uint64_t ea = std::uint64_t(U32(6)) + pc[7];
        if (ea + 4 > memSize) { TRAP(Trap::MemoryOutOfBounds); }
        std::uint32_t v;
        std::memcpy(&v, mem + IndexNoSpec(ea, memSize - 3), 4);
        S(5) = v; pc += 8; NEXT();
    }
    OP(Load32I32Add) { // load32 d, addr, off; add d2, x, y
        const std::uint64_t ea = std::uint64_t(U32(2)) + pc[3];
        if (ea + 4 > memSize) { TRAP(Trap::MemoryOutOfBounds); }
        std::uint32_t v;
        std::memcpy(&v, mem + IndexNoSpec(ea, memSize - 3), 4);
        S(1) = v;
        S(5) = std::uint32_t(U32(6) + U32(7)); pc += 8; NEXT();
    }
    OP(I32AddI32Add) { S(1) = std::uint32_t(U32(2) + U32(3)); S(5) = std::uint32_t(U32(6) + U32(7)); pc += 8; NEXT(); }
    OP(I32AddBrIf) { const std::uint32_t v = U32(2) + U32(3); S(1) = v; pc = v ? code + pc[6] : pc + 7; NEXT(); }
    OP(I32SubBrIf) { const std::uint32_t v = U32(2) - U32(3); S(1) = v; pc = v ? code + pc[6] : pc + 7; NEXT(); }
    OP(Return) {
        if (frames.empty()) { goto done; }
        const Frame& fr = frames.back();
        const bool switched = fr.inst != inst;
        code = fr.code, pc = fr.pc, fp = fr.fp, inst = fr.inst;
        frames.pop_back();
        if (switched) { mod = inst->m_module.get(); }
        reloadMemory(); // the callee may have grown the memory
        NEXT();
    }
    OP(Call) {
        FuncInst* callee = inst->m_funcs[pc[1]].get();
        std::uint64_t* const calleeFp = fp + pc[2];
        const std::uint32_t* const ret = pc + 3;
        if (callee->owner) {
            frames.push_back({code, ret, fp, inst});
            if (callee->owner != inst) { inst = callee->owner, mod = inst->m_module.get(); reloadMemory(); }
            fp = calleeFp;
            if (!enter(callee->index)) { goto trapped; }
        } else {
            std::uint64_t* saved = root->m_reentry;
            root->m_reentry = calleeFp + std::max(callee->type.params.size(), callee->type.results.size()) + 1;
            const Trap t = callee->host(*inst, calleeFp);
            root->m_reentry = saved;
            if (t != Trap::None) { TRAP(t); }
            reloadMemory();
            pc = ret;
        }
        NEXT();
    }
    OP(CallIndirect) {
        const TableInst& t = *inst->m_tables[pc[2]];
        const std::uint32_t i = U32(3);
        if (i >= t.elements.size()) { TRAP(Trap::UndefinedElement); }
        FuncInst* callee = reinterpret_cast<FuncInst*>(std::uintptr_t(t.elements[IndexNoSpec(i, t.elements.size())]));
        if (!callee) { TRAP(Trap::UninitializedElement); }
        if (callee->typeId != pc[1]) { TRAP(Trap::IndirectCallTypeMismatch); }
        std::uint64_t* const calleeFp = fp + pc[4];
        const std::uint32_t* const ret = pc + 5;
        if (callee->owner) {
            frames.push_back({code, ret, fp, inst});
            if (callee->owner != inst) { inst = callee->owner, mod = inst->m_module.get(); reloadMemory(); }
            fp = calleeFp;
            if (!enter(callee->index)) { goto trapped; }
        } else {
            std::uint64_t* saved = root->m_reentry;
            root->m_reentry = calleeFp + std::max(callee->type.params.size(), callee->type.results.size()) + 1;
            const Trap tr = callee->host(*inst, calleeFp);
            root->m_reentry = saved;
            if (tr != Trap::None) { TRAP(tr); }
            reloadMemory();
            pc = ret;
        }
        NEXT();
    }
    OP(Select) { S(1) = U32(4) ? S(2) : S(3); pc += 5; NEXT(); }
    OP(GlobalGet) { S(1) = inst->m_globals[pc[2]]->bits; pc += 3; NEXT(); }
    OP(GlobalSet) { inst->m_globals[pc[1]]->bits = S(2); pc += 3; NEXT(); }
    OP(CanonF32) { if (F32(1) != F32(1)) { S(1) = 0x7fc00000u; } pc += 2; NEXT(); }
    OP(CanonF64) { if (F64(1) != F64(1)) { S(1) = 0x7ff8000000000000ull; } pc += 2; NEXT(); }
    OP(RefIsNull) { S(1) = S(2) == 0 ? 1 : 0; pc += 3; NEXT(); }
    OP(RefFunc) { S(1) = std::uint64_t(reinterpret_cast<std::uintptr_t>(inst->m_funcs[pc[2]].get())); pc += 3; NEXT(); }
    OP(TableGet) {
        const TableInst& t = *inst->m_tables[pc[2]];
        const std::uint32_t i = U32(3);
        if (i >= t.elements.size()) { TRAP(Trap::TableOutOfBounds); }
        S(1) = t.elements[IndexNoSpec(i, t.elements.size())];
        pc += 4; NEXT();
    }
    OP(TableSet) {
        TableInst& t = *inst->m_tables[pc[1]];
        const std::uint32_t i = U32(2);
        if (i >= t.elements.size()) { TRAP(Trap::TableOutOfBounds); }
        t.elements[IndexNoSpec(i, t.elements.size())] = S(3);
        pc += 4; NEXT();
    }
    OP(TableSize) { S(1) = std::uint32_t(inst->m_tables[pc[2]]->elements.size()); pc += 3; NEXT(); }
    OP(TableGrow) {
        TableInst& t = *inst->m_tables[pc[2]];
        const std::uint64_t old = t.elements.size(), want = old + U32(4);
        const std::uint64_t cap = std::min<std::uint64_t>(t.hasMax ? t.max : 0xffffffffu, root->m_limits.maxTableSize);
        if (want > cap) { S(1) = 0xffffffffu; }
        else { t.elements.resize(std::size_t(want), S(3)); S(1) = std::uint32_t(old); }
        pc += 5; NEXT();
    }
    OP(TableFill) {
        TableInst& t = *inst->m_tables[pc[1]];
        const std::uint64_t i = U32(2), n = U32(4);
        if (i + n > t.elements.size()) { TRAP(Trap::TableOutOfBounds); }
        std::fill_n(t.elements.begin() + std::ptrdiff_t(i), std::size_t(n), S(3));
        pc += 5; NEXT();
    }
    OP(TableCopy) {
        TableInst& dt = *inst->m_tables[pc[1]];
        const TableInst& st = *inst->m_tables[pc[2]];
        const std::uint64_t d = U32(3), s = U32(4), n = U32(5);
        if (s + n > st.elements.size() || d + n > dt.elements.size()) { TRAP(Trap::TableOutOfBounds); }
        if (n) { std::memmove(dt.elements.data() + d, st.elements.data() + s, std::size_t(n) * sizeof(std::uint64_t)); }
        pc += 6; NEXT();
    }
    OP(TableInit) {
        const std::vector<std::uint64_t>& seg = inst->m_elemValues[pc[1]];
        TableInst& t = *inst->m_tables[pc[2]];
        const std::uint64_t d = U32(3), s = U32(4), n = U32(5);
        if (s + n > seg.size() || d + n > t.elements.size()) { TRAP(Trap::TableOutOfBounds); }
        std::copy_n(seg.begin() + std::ptrdiff_t(s), std::size_t(n), t.elements.begin() + std::ptrdiff_t(d));
        pc += 6; NEXT();
    }
    OP(ElemDrop) { inst->m_elemValues[pc[1]].clear(); inst->m_elemValues[pc[1]].shrink_to_fit(); pc += 2; NEXT(); }
    OP(MemorySize) { S(1) = std::uint32_t(memSize / 65536); pc += 2; NEXT(); }
    OP(MemoryGrow) {
        const std::int32_t old = inst->m_memories[0]->Grow(U32(2), root->m_limits.maxMemoryPages);
        S(1) = std::uint32_t(old);
        reloadMemory();
        pc += 3; NEXT();
    }
    OP(MemoryInit) {
        const std::uint32_t seg = pc[1];
        const std::vector<std::uint8_t>& bytes = mod->datas[seg].bytes;
        const std::uint64_t segSize = inst->m_droppedData[seg] ? 0 : bytes.size();
        const std::uint64_t d = U32(2), s = U32(3), n = U32(4);
        if (s + n > segSize || d + n > memSize) { TRAP(Trap::MemoryOutOfBounds); }
        if (n) { std::memcpy(mem + d, bytes.data() + s, std::size_t(n)); }
        pc += 5; NEXT();
    }
    OP(DataDrop) { inst->m_droppedData[pc[1]] = true; pc += 2; NEXT(); }
    OP(MemoryCopy) {
        const std::uint64_t d = U32(1), s = U32(2), n = U32(3);
        if (s + n > memSize || d + n > memSize) { TRAP(Trap::MemoryOutOfBounds); }
        if (n) { std::memmove(mem + d, mem + s, std::size_t(n)); }
        pc += 4; NEXT();
    }
    OP(MemoryFill) {
        const std::uint64_t d = U32(1), n = U32(3);
        if (d + n > memSize) { TRAP(Trap::MemoryOutOfBounds); }
        if (n) { std::memset(mem + d, int(U32(2) & 0xff), std::size_t(n)); }
        pc += 4; NEXT();
    }

#define EA() (std::uint64_t(U32(2)) + pc[3])
#define LOAD(name, T, size, expr) OP(name) { \
        const std::uint64_t ea = EA(); \
        if (ea + size > memSize) { TRAP(Trap::MemoryOutOfBounds); } \
        T v; std::memcpy(&v, mem + IndexNoSpec(ea, memSize + 1 - size), size); S(1) = (expr); pc += 4; NEXT(); }
    LOAD(Load32, std::uint32_t, 4, v)
    LOAD(Load64, std::uint64_t, 8, v)
    LOAD(Load8S32, std::int8_t, 1, std::uint32_t(std::int32_t(v)))
    LOAD(Load8U, std::uint8_t, 1, v)
    LOAD(Load16S32, std::int16_t, 2, std::uint32_t(std::int32_t(v)))
    LOAD(Load16U, std::uint16_t, 2, v)
    LOAD(Load8S64, std::int8_t, 1, std::uint64_t(std::int64_t(v)))
    LOAD(Load16S64, std::int16_t, 2, std::uint64_t(std::int64_t(v)))
    LOAD(Load32S64, std::int32_t, 4, std::uint64_t(std::int64_t(v)))
#undef LOAD
#define STORE(name, T, size) OP(name) { \
        const std::uint64_t ea = std::uint64_t(std::uint32_t(S(1))) + pc[3]; \
        if (ea + size > memSize) { TRAP(Trap::MemoryOutOfBounds); } \
        const T v = T(S(2)); std::memcpy(mem + IndexNoSpec(ea, memSize + 1 - size), &v, size); pc += 4; NEXT(); }
    STORE(Store8, std::uint8_t, 1)
    STORE(Store16, std::uint16_t, 2)
    STORE(Store32, std::uint32_t, 4)
    STORE(Store64, std::uint64_t, 8)
#undef STORE
#undef EA

#define UN(name, expr) OP(name) { S(1) = (expr); pc += 3; NEXT(); }
#define BIN(name, expr) OP(name) { S(1) = (expr); pc += 4; NEXT(); }
    UN(I32Eqz, U32(2) == 0 ? 1u : 0u)
    BIN(I32Eq, U32(2) == U32(3) ? 1u : 0u)
    BIN(I32Ne, U32(2) != U32(3) ? 1u : 0u)
    BIN(I32LtS, I32(2) < I32(3) ? 1u : 0u)
    BIN(I32LtU, U32(2) < U32(3) ? 1u : 0u)
    BIN(I32GtS, I32(2) > I32(3) ? 1u : 0u)
    BIN(I32GtU, U32(2) > U32(3) ? 1u : 0u)
    BIN(I32LeS, I32(2) <= I32(3) ? 1u : 0u)
    BIN(I32LeU, U32(2) <= U32(3) ? 1u : 0u)
    BIN(I32GeS, I32(2) >= I32(3) ? 1u : 0u)
    BIN(I32GeU, U32(2) >= U32(3) ? 1u : 0u)
    UN(I64Eqz, S(2) == 0 ? 1u : 0u)
    BIN(I64Eq, S(2) == S(3) ? 1u : 0u)
    BIN(I64Ne, S(2) != S(3) ? 1u : 0u)
    BIN(I64LtS, I64(2) < I64(3) ? 1u : 0u)
    BIN(I64LtU, S(2) < S(3) ? 1u : 0u)
    BIN(I64GtS, I64(2) > I64(3) ? 1u : 0u)
    BIN(I64GtU, S(2) > S(3) ? 1u : 0u)
    BIN(I64LeS, I64(2) <= I64(3) ? 1u : 0u)
    BIN(I64LeU, S(2) <= S(3) ? 1u : 0u)
    BIN(I64GeS, I64(2) >= I64(3) ? 1u : 0u)
    BIN(I64GeU, S(2) >= S(3) ? 1u : 0u)
    BIN(F32Eq, F32(2) == F32(3) ? 1u : 0u)
    BIN(F32Ne, F32(2) != F32(3) ? 1u : 0u)
    BIN(F32Lt, F32(2) < F32(3) ? 1u : 0u)
    BIN(F32Gt, F32(2) > F32(3) ? 1u : 0u)
    BIN(F32Le, F32(2) <= F32(3) ? 1u : 0u)
    BIN(F32Ge, F32(2) >= F32(3) ? 1u : 0u)
    BIN(F64Eq, F64(2) == F64(3) ? 1u : 0u)
    BIN(F64Ne, F64(2) != F64(3) ? 1u : 0u)
    BIN(F64Lt, F64(2) < F64(3) ? 1u : 0u)
    BIN(F64Gt, F64(2) > F64(3) ? 1u : 0u)
    BIN(F64Le, F64(2) <= F64(3) ? 1u : 0u)
    BIN(F64Ge, F64(2) >= F64(3) ? 1u : 0u)

    UN(I32Clz, std::uint32_t(std::countl_zero(U32(2))))
    UN(I32Ctz, std::uint32_t(std::countr_zero(U32(2))))
    UN(I32Popcnt, std::uint32_t(std::popcount(U32(2))))
    BIN(I32Add, std::uint32_t(U32(2) + U32(3)))
    BIN(I32Sub, std::uint32_t(U32(2) - U32(3)))
    BIN(I32Mul, std::uint32_t(U32(2) * U32(3)))
    OP(I32DivS) {
        const std::int32_t a = I32(2), b = I32(3);
        if (b == 0) { TRAP(Trap::DivideByZero); }
        if (a == std::numeric_limits<std::int32_t>::min() && b == -1) { TRAP(Trap::IntegerOverflow); }
        S(1) = std::uint32_t(a / b); pc += 4; NEXT();
    }
    OP(I32DivU) { if (U32(3) == 0) { TRAP(Trap::DivideByZero); } S(1) = U32(2) / U32(3); pc += 4; NEXT(); }
    OP(I32RemS) {
        const std::int32_t a = I32(2), b = I32(3);
        if (b == 0) { TRAP(Trap::DivideByZero); }
        S(1) = b == -1 ? 0u : std::uint32_t(a % b); pc += 4; NEXT();
    }
    OP(I32RemU) { if (U32(3) == 0) { TRAP(Trap::DivideByZero); } S(1) = U32(2) % U32(3); pc += 4; NEXT(); }
    BIN(I32And, U32(2) & U32(3))
    BIN(I32Or, U32(2) | U32(3))
    BIN(I32Xor, U32(2) ^ U32(3))
    BIN(I32Shl, std::uint32_t(U32(2) << (U32(3) & 31)))
    BIN(I32ShrS, std::uint32_t(I32(2) >> (U32(3) & 31)))
    BIN(I32ShrU, U32(2) >> (U32(3) & 31))
    BIN(I32Rotl, std::rotl(U32(2), int(U32(3) & 31)))
    BIN(I32Rotr, std::rotr(U32(2), int(U32(3) & 31)))

    UN(I64Clz, std::uint64_t(std::countl_zero(S(2))))
    UN(I64Ctz, std::uint64_t(std::countr_zero(S(2))))
    UN(I64Popcnt, std::uint64_t(std::popcount(S(2))))
    BIN(I64Add, S(2) + S(3))
    BIN(I64Sub, S(2) - S(3))
    BIN(I64Mul, S(2) * S(3))
    OP(I64DivS) {
        const std::int64_t a = I64(2), b = I64(3);
        if (b == 0) { TRAP(Trap::DivideByZero); }
        if (a == std::numeric_limits<std::int64_t>::min() && b == -1) { TRAP(Trap::IntegerOverflow); }
        S(1) = std::uint64_t(a / b); pc += 4; NEXT();
    }
    OP(I64DivU) { if (S(3) == 0) { TRAP(Trap::DivideByZero); } S(1) = S(2) / S(3); pc += 4; NEXT(); }
    OP(I64RemS) {
        const std::int64_t a = I64(2), b = I64(3);
        if (b == 0) { TRAP(Trap::DivideByZero); }
        S(1) = b == -1 ? 0u : std::uint64_t(a % b); pc += 4; NEXT();
    }
    OP(I64RemU) { if (S(3) == 0) { TRAP(Trap::DivideByZero); } S(1) = S(2) % S(3); pc += 4; NEXT(); }
    BIN(I64And, S(2) & S(3))
    BIN(I64Or, S(2) | S(3))
    BIN(I64Xor, S(2) ^ S(3))
    BIN(I64Shl, S(2) << (S(3) & 63))
    BIN(I64ShrS, std::uint64_t(I64(2) >> (S(3) & 63)))
    BIN(I64ShrU, S(2) >> (S(3) & 63))
    BIN(I64Rotl, std::rotl(S(2), int(S(3) & 63)))
    BIN(I64Rotr, std::rotr(S(2), int(S(3) & 63)))

    UN(F32Abs, U32(2) & 0x7fffffffu)
    UN(F32Neg, U32(2) ^ 0x80000000u)
    UN(F32Ceil, BitsF32(Rounded(F32(2), [](auto v) { return std::ceil(v); })))
    UN(F32Floor, BitsF32(Rounded(F32(2), [](auto v) { return std::floor(v); })))
    UN(F32Trunc, BitsF32(Rounded(F32(2), [](auto v) { return std::trunc(v); })))
    UN(F32Nearest, BitsF32(Rounded(F32(2), [](auto v) { return WasmNearest(v); })))
    UN(F32Sqrt, BitsF32(std::sqrt(F32(2))))
    BIN(F32Add, BitsF32(F32(2) + F32(3)))
    BIN(F32Sub, BitsF32(F32(2) - F32(3)))
    BIN(F32Mul, BitsF32(F32(2) * F32(3)))
    BIN(F32Div, BitsF32(F32(2) / F32(3)))
    BIN(F32Min, BitsF32(WasmMin(F32(2), F32(3))))
    BIN(F32Max, BitsF32(WasmMax(F32(2), F32(3))))
    BIN(F32Copysign, (U32(2) & 0x7fffffffu) | (U32(3) & 0x80000000u))
    UN(F64Abs, S(2) & 0x7fffffffffffffffull)
    UN(F64Neg, S(2) ^ 0x8000000000000000ull)
    UN(F64Ceil, BitsF64(Rounded(F64(2), [](auto v) { return std::ceil(v); })))
    UN(F64Floor, BitsF64(Rounded(F64(2), [](auto v) { return std::floor(v); })))
    UN(F64Trunc, BitsF64(Rounded(F64(2), [](auto v) { return std::trunc(v); })))
    UN(F64Nearest, BitsF64(Rounded(F64(2), [](auto v) { return WasmNearest(v); })))
    UN(F64Sqrt, BitsF64(std::sqrt(F64(2))))
    BIN(F64Add, BitsF64(F64(2) + F64(3)))
    BIN(F64Sub, BitsF64(F64(2) - F64(3)))
    BIN(F64Mul, BitsF64(F64(2) * F64(3)))
    BIN(F64Div, BitsF64(F64(2) / F64(3)))
    BIN(F64Min, BitsF64(WasmMin(F64(2), F64(3))))
    BIN(F64Max, BitsF64(WasmMax(F64(2), F64(3))))
    BIN(F64Copysign, (S(2) & 0x7fffffffffffffffull) | (S(3) & 0x8000000000000000ull))

    UN(I32WrapI64, std::uint32_t(S(2)))
#define TRUNC(name, I, U, F, get, lo, hi, loInc) OP(name) { \
        I v; const Trap t = TruncChecked<I, F>(get(2), v, lo, hi, loInc); \
        if (t != Trap::None) { TRAP(t); } \
        S(1) = U(v); pc += 3; NEXT(); }
    TRUNC(I32TruncF32S, std::int32_t, std::uint32_t, float, F32, -2147483648.0f, 2147483648.0f, false)
    TRUNC(I32TruncF32U, std::uint32_t, std::uint32_t, float, F32, -1.0f, 4294967296.0f, true)
    TRUNC(I32TruncF64S, std::int32_t, std::uint32_t, double, F64, -2147483649.0, 2147483648.0, true)
    TRUNC(I32TruncF64U, std::uint32_t, std::uint32_t, double, F64, -1.0, 4294967296.0, true)
    TRUNC(I64TruncF32S, std::int64_t, std::uint64_t, float, F32, -9223372036854775808.0f, 9223372036854775808.0f, false)
    TRUNC(I64TruncF32U, std::uint64_t, std::uint64_t, float, F32, -1.0f, 18446744073709551616.0f, true)
    TRUNC(I64TruncF64S, std::int64_t, std::uint64_t, double, F64, -9223372036854775808.0, 9223372036854775808.0, false)
    TRUNC(I64TruncF64U, std::uint64_t, std::uint64_t, double, F64, -1.0, 18446744073709551616.0, true)
#undef TRUNC
    UN(I64ExtendI32S, std::uint64_t(std::int64_t(I32(2))))
    UN(F32ConvertI32S, BitsF32(float(I32(2))))
    UN(F32ConvertI32U, BitsF32(float(U32(2))))
    UN(F32ConvertI64S, BitsF32(float(I64(2))))
    UN(F32ConvertI64U, BitsF32(float(S(2))))
    UN(F32DemoteF64, BitsF32(float(F64(2))))
    UN(F64ConvertI32S, BitsF64(double(I32(2))))
    UN(F64ConvertI32U, BitsF64(double(U32(2))))
    UN(F64ConvertI64S, BitsF64(double(I64(2))))
    UN(F64ConvertI64U, BitsF64(double(S(2))))
    UN(F64PromoteF32, BitsF64(double(F32(2))))
    UN(I32Extend8S, std::uint32_t(std::int32_t(std::int8_t(U32(2)))))
    UN(I32Extend16S, std::uint32_t(std::int32_t(std::int16_t(U32(2)))))
    UN(I64Extend8S, std::uint64_t(std::int64_t(std::int8_t(S(2)))))
    UN(I64Extend16S, std::uint64_t(std::int64_t(std::int16_t(S(2)))))
    UN(I64Extend32S, std::uint64_t(std::int64_t(std::int32_t(S(2)))))
    UN(I32TruncSatF32S, std::uint32_t(TruncSat<std::int32_t>(F32(2))))
    UN(I32TruncSatF32U, std::uint32_t(TruncSat<std::uint32_t>(F32(2))))
    UN(I32TruncSatF64S, std::uint32_t(TruncSat<std::int32_t>(F64(2))))
    UN(I32TruncSatF64U, std::uint32_t(TruncSat<std::uint32_t>(F64(2))))
    UN(I64TruncSatF32S, std::uint64_t(TruncSat<std::int64_t>(F32(2))))
    UN(I64TruncSatF32U, std::uint64_t(TruncSat<std::uint64_t>(F32(2))))
    UN(I64TruncSatF64S, std::uint64_t(TruncSat<std::int64_t>(F64(2))))
    UN(I64TruncSatF64U, std::uint64_t(TruncSat<std::uint64_t>(F64(2))))
#undef UN
#undef BIN

#if defined(__GNUC__) || defined(__clang__)
    }
#else
        default: TRAP(Trap::Unreachable);
        }
    }
#endif
trapped:
    return trap;
done:
    return Trap::None;
#undef S
#undef U32
#undef I32
#undef I64
#undef F32
#undef F64
#undef TRAP
#undef NEXT
#undef OP
}

} // namespace macro::wasm
