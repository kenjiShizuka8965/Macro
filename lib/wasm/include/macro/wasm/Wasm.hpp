#pragma once
// WebAssembly runtime for mods and scripts (no WASI: a module only sees the host functions it is given).
//
//   Module   - Decode() reads and validates a .wasm binary (WebAssembly 2.0 without SIMD: MVP, multi-value,
//              sign extension, saturating conversions, bulk memory, reference types) and compiles every function to
//              a register IR: wasm's operand stack is resolved at compile time into fixed frame slots, local.get /
//              constants are folded into operands, so most wasm instructions become one IR instruction.
//   Instance - Instantiate() links the imports, builds memory / tables / globals, runs the start function.
//              Call() runs an export in the interpreter; traps come back as a Trap code (never a C++ exception).
//   Budgets  - fuel (deterministic: charged at function entry and loop heads, cost = static instruction count) and an
//              interrupt flag another thread may set (time budgets); memory page and call depth caps per instance.
//   Determinism - CompileOptions::canonicalNaN makes every float result's NaN the canonical one, so the same inputs
//              give bit-identical results on every machine (for rollback netplay / replays).
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace macro::wasm {

enum class ValType : std::uint8_t { I32 = 0x7f, I64 = 0x7e, F32 = 0x7d, F64 = 0x7c, V128 = 0x7b, FuncRef = 0x70, ExternRef = 0x6f };

struct FuncType {
    std::vector<ValType> params, results;
    bool operator==(const FuncType&) const = default;
};
/// Process-wide id for a function type (structural): equal types get equal ids (call_indirect compares these).
std::uint32_t InternType(const FuncType& type);

enum class Trap : std::uint8_t {
    None, Unreachable, MemoryOutOfBounds, DivideByZero, IntegerOverflow, InvalidConversion, UndefinedElement,
    UninitializedElement, IndirectCallTypeMismatch, TableOutOfBounds, CallStackExhausted, OutOfFuel, Interrupted,
    HostError, NullReference
};
const char* TrapName(Trap trap);

enum class ExternKind : std::uint8_t { Func = 0, Table = 1, Memory = 2, Global = 3 };

/// A value as the host sees it: 64 raw bits plus its type. Refs: 0 = null; funcref = FuncInst*; externref = value+1.
struct Value {
    ValType type = ValType::I32;
    std::uint64_t bits = 0;
    static Value I32(std::int32_t v) { return {ValType::I32, std::uint32_t(v)}; }
    static Value I64(std::int64_t v) { return {ValType::I64, std::uint64_t(v)}; }
    static Value F32(float v) { std::uint32_t b; std::memcpy(&b, &v, 4); return {ValType::F32, b}; }
    static Value F64(double v) { std::uint64_t b; std::memcpy(&b, &v, 8); return {ValType::F64, b}; }
    std::int32_t i32() const { return std::int32_t(std::uint32_t(bits)); }
    std::int64_t i64() const { return std::int64_t(bits); }
    float f32() const { const std::uint32_t b = std::uint32_t(bits); float v; std::memcpy(&v, &b, 4); return v; }
    double f64() const { double v; std::memcpy(&v, &bits, 8); return v; }
};

struct CompileOptions {
    bool fuel = false;          ///< emit fuel checks (needed for fuel budgets and interrupts)
    bool canonicalNaN = false;  ///< determinism: every float arithmetic result with a NaN becomes the canonical NaN
    bool jit = true;            ///< compile to machine code where the CPU has a backend (x86-64); else interpret
    /// Web builds: run in the page's own WebAssembly engine (its JIT) instead of our interpreter. Function imports
    /// only; fuel works (InstrumentFuel), deadlines / interrupts and memory page caps do not; floats are not
    /// canonicalised (don't combine with canonicalNaN). Ignored on native builds. Instantiate fails if the page has
    /// no bridge (macro_web.js), so callers can fall back.
    bool browser = false;
    /// Spectre v1 masking of memory addresses in compiled code (a mispredicted bounds check cannot read outside the
    /// sandbox). Leave it on for code you do not trust; trusted code (the game's own scripts) may turn it off for one
    /// instruction less per load / store. The interpreter always masks.
    bool speculationSafe = true;
    /// The interpreter's fused instruction pairs (FuseForInterpreter). Off only to test the plain IR against them.
    bool superinstructions = true;
};
/// True on a web build whose page offers the browser engine bridge.
bool BrowserEngineAvailable();
/// True when this build / CPU can compile wasm to machine code.
bool JitSupported();

struct ImportDesc { std::string module, name; ExternKind kind; std::uint32_t typeIndex = 0; };
struct ExportDesc { std::string name; ExternKind kind; std::uint32_t index; };

class Module;
class Instance;
struct FuncInst;
struct MemoryInst;
struct TableInst;
struct GlobalInst;

/// Host function: arguments in slots[0..params), results written to slots[0..results). Return Trap::None or a trap.
using HostFn = std::function<Trap(Instance& caller, std::uint64_t* slots)>;

/// A copy of `bytes` that meters itself (for engines we cannot meter: the browser's): adds and exports a mutable i64
/// global "__macro_fuel"; each function entry and loop head subtracts its instruction count and runs `unreachable`
/// below zero. Empty (with *error) if the module cannot be read.
std::vector<std::uint8_t> InstrumentFuel(std::span<const std::uint8_t> bytes, std::string* error = nullptr);
/// The same module with every defined memory's / table's maximum lowered to at most these (an engine we do not
/// control - the browser's - then enforces our Limits); empty with `error` when a minimum is already above them.
std::vector<std::uint8_t> CapResources(std::span<const std::uint8_t> bytes, std::uint32_t maxMemoryPages, std::uint32_t maxTableSize, std::string* error = nullptr);

/// Decodes, validates and compiles. Null on error (message in *error).
std::shared_ptr<Module> Decode(std::span<const std::uint8_t> bytes, const CompileOptions& options = {}, std::string* error = nullptr);

struct ModuleInfo {
    std::vector<FuncType> types;
    std::vector<ImportDesc> imports;
    std::vector<ExportDesc> exports;
};
const ModuleInfo& Info(const Module& module);
/// The register IR of every defined function, one instruction a line (opcode name, operand words): for learning how
/// a module compiles and checking the interpreter's superinstructions.
std::string IrListing(const Module& module);
/// The type of an exported / imported function, by function index.
const FuncType& FunctionType(const Module& module, std::uint32_t funcIndex);

/// What instantiation links against: functions, memories, tables and globals, by "module" + "name".
class Imports {
public:
    void AddFunction(std::string module, std::string name, FuncType type, HostFn fn);
    void Add(std::string module, std::string name, std::shared_ptr<FuncInst> func);
    void Add(std::string module, std::string name, std::shared_ptr<MemoryInst> memory);
    void Add(std::string module, std::string name, std::shared_ptr<TableInst> table);
    void Add(std::string module, std::string name, std::shared_ptr<GlobalInst> global);
    /// Every export of `instance` under module name `as` (wasm-to-wasm linking).
    void AddInstance(std::string as, const Instance& instance);
    struct Entry { std::string module, name; ExternKind kind; std::shared_ptr<void> object; };
    const Entry* Find(std::string_view module, std::string_view name) const;
private:
    std::vector<Entry> m_entries;
};

struct Limits { std::uint32_t maxMemoryPages = 16384; std::uint32_t maxTableSize = 1u << 20; std::uint32_t maxCallDepth = 4000; std::uint32_t stackSlots = 1u << 18; };

struct MemoryInst {
    std::vector<std::uint8_t> bytes;
    std::uint32_t maxPages = 65536;
    bool hasMax = false;
    std::uint32_t Pages() const { return std::uint32_t(bytes.size() / 65536); }
    /// Old page count, or -1 if over the limit.
    std::int32_t Grow(std::uint32_t pages, std::uint32_t cap);
};
struct TableInst {
    ValType type = ValType::FuncRef;
    std::vector<std::uint64_t> elements;
    std::uint32_t max = 0xffffffffu;
    bool hasMax = false;
};
struct GlobalInst {
    ValType type = ValType::I32;
    bool mutable_ = false;
    std::uint64_t bits = 0;
};
struct FuncInst {
    std::uint32_t typeId = 0;        ///< InternType()
    FuncType type;
    Instance* owner = nullptr;       ///< wasm function: the instance that owns its code
    std::uint32_t index = 0;         ///< function index within the owner's module
    HostFn host;                     ///< host function when owner is null
};

class Instance {
public:
    /// Links and initialises; null on a link error or a trap during initialisation (message in *error).
    static std::unique_ptr<Instance> Instantiate(std::shared_ptr<Module> module, const Imports& imports,
                                                 const Limits& limits = {}, std::string* error = nullptr);
    ~Instance();

    /// Runs an exported function. Results are appended to *results (typed). Trap::None on success.
    Trap Call(std::string_view exportName, std::span<const Value> args, std::vector<Value>* results = nullptr);
    Trap Call(const FuncInst& func, std::span<const Value> args, std::vector<Value>* results = nullptr);
    std::shared_ptr<FuncInst> ExportedFunction(std::string_view name) const;
    std::shared_ptr<MemoryInst> ExportedMemory(std::string_view name) const;
    std::shared_ptr<TableInst> ExportedTable(std::string_view name) const;
    std::shared_ptr<GlobalInst> ExportedGlobal(std::string_view name) const;

    MemoryInst* Memory() { return m_memories.empty() ? nullptr : m_memories[0].get(); }
    const Module& GetModule() const { return *m_module; }

    // Budgets. Fuel only counts when the module was compiled with CompileOptions::fuel.
    void SetFuel(std::int64_t fuel) { m_fuel = fuel; }
    std::int64_t Fuel() const { return m_fuel; }
    /// Wall-clock budget: calls trap with Interrupted after `deadlineNs` (steady_clock ns; 0 = none). Checked at
    /// fuel points every 256 of them (needs CompileOptions::fuel), so the overshoot is tiny and no thread is needed.
    void SetDeadline(std::int64_t deadlineNs) { m_deadlineNs = deadlineNs, m_clockCountdown = 256; }
    static std::int64_t NowNs();
    void Interrupt() { m_interrupt.store(true, std::memory_order_relaxed); }
    void ClearInterrupt() { m_interrupt.store(false, std::memory_order_relaxed); }
    /// Message for the last trap / host error.
    const std::string& TrapMessage() const { return m_trapMessage; }
    void SetTrapMessage(std::string message) { m_trapMessage = std::move(message); }
    void* userData = nullptr;        ///< for host functions (the mod, its permissions...)
    /// Running in the browser's engine (CompileOptions::browser): Memory() is null; host functions reach the
    /// instance's memory through ExternalBytes (a copy, written back when the host function returns).
    bool IsExternal() const { return m_external > 0; }
    std::span<std::uint8_t> ExternalBytes(std::uint32_t address, std::uint32_t size);
    /// (web bridge) runs import `index` for the page; slots as for HostFn.
    Trap RunHostForBrowser(std::uint32_t index, std::uint64_t* slots);

private:
    friend struct Interpreter;
    friend struct JitAccess;
    friend class Imports;
    Instance() = default;
    Trap Run(const FuncInst& func, std::uint64_t* slots);
    bool BrowserCreate(std::string* error);
    Trap BrowserCall(const FuncInst& func, std::uint64_t* slots);
    void FlushExternal();

    std::shared_ptr<Module> m_module;
    Limits m_limits;
    std::vector<std::shared_ptr<FuncInst>> m_funcs;
    std::vector<std::shared_ptr<TableInst>> m_tables;
    std::vector<std::shared_ptr<MemoryInst>> m_memories;
    std::vector<std::shared_ptr<GlobalInst>> m_globals;
    std::vector<std::vector<std::uint64_t>> m_elemValues; ///< evaluated element segments (emptied by elem.drop)
    std::vector<bool> m_droppedData;
    std::vector<std::uint64_t*> m_globalBits; ///< per global: &bits (for jitted code)
    std::uint64_t* m_reentry = nullptr;   ///< while a host function runs: where a nested Call() may put its frame
    std::vector<std::uint64_t> m_stack;  ///< value stack (frames of slots)
    std::int64_t m_fuel = INT64_MAX;
    std::atomic<bool> m_interrupt{false};
    std::int64_t m_deadlineNs = 0;
    std::uint32_t m_clockCountdown = 256;
    std::string m_trapMessage;
    std::int32_t m_external = 0;    ///< browser engine handle (0 = ours)
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> m_externalCopies; ///< ExternalBytes during a host call
};

} // namespace macro::wasm
