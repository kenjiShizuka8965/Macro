#pragma once
// Internal: the machine-code backend of the wasm runtime. A baseline JIT: every IR instruction becomes a short
// native sequence reading and writing the same frame slots the interpreter uses, so the two can call each other
// and share frames. x86-64 (System V and Windows) for now; other CPUs use the interpreter.
//
// Registers in jitted code: rbx = frame (slot 0), r12 = memory base, r13 = memory size, r14 = JitContext.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "WasmInternal.hpp"

namespace macro::wasm {

struct JitContext {               // offsets are used by the generated code: keep the order
    std::uint8_t* memBase;        // 0
    std::uint64_t memSize;        // 8
    std::uint64_t* stackEnd;      // 16
    std::int64_t fuel;            // 24
    std::uint64_t entryRsp;       // 32
    std::int32_t depthLeft;       // 40
    std::int32_t clockCountdown;  // 44
    const std::atomic<bool>* interrupt; // 48
    std::uint64_t** globals;      // 56  per global index: its value
    std::uint32_t trapCode;       // 64
    std::uint32_t pad;
    Instance* root;               // 72
    Instance* inst;               // 80
};

class JitCode {
public:
    ~JitCode();
    void* entry = nullptr;                 ///< trampoline: Trap (*)(JitContext*, uint64_t* fp, void* code)
    std::vector<void*> funcs;              ///< native entry per defined function
    std::uint8_t* memory = nullptr;
    std::size_t size = 0;
};

// Lets the JIT's C++ helpers reach Instance internals.
struct JitAccess {
    static std::vector<std::shared_ptr<FuncInst>>& Funcs(Instance& i) { return i.m_funcs; }
    static std::vector<std::shared_ptr<TableInst>>& Tables(Instance& i) { return i.m_tables; }
    static std::vector<std::shared_ptr<MemoryInst>>& Memories(Instance& i) { return i.m_memories; }
    static std::vector<std::uint64_t*>& GlobalBits(Instance& i) { return i.m_globalBits; }
    static std::int64_t& Fuel(Instance& i) { return i.m_fuel; }
    static const std::atomic<bool>& InterruptFlag(Instance& i) { return i.m_interrupt; }
    static std::int64_t Deadline(Instance& i) { return i.m_deadlineNs; }
    static const Limits& GetLimits(Instance& i) { return i.m_limits; }
    static std::vector<std::uint64_t>& Stack(Instance& i) { return i.m_stack; }
    static std::uint64_t*& Reentry(Instance& i) { return i.m_reentry; }
    static const Module& Mod(Instance& i) { return *i.m_module; }
    static Trap RunFunc(Instance& runner, const FuncInst& f, std::uint64_t* slots) { return runner.Run(f, slots); }
    static Trap Step(Instance& root, Instance& inst, std::uint64_t* fp, const std::uint32_t* code);
};

/// What a backend produces: position-independent code (helpers by absolute address), the trampoline offset and
/// each defined function's offset.
struct JitOutput {
    std::vector<std::uint8_t> bytes;
    std::size_t entry = 0;
    std::vector<std::size_t> funcs;
};

namespace jit { // C++ helpers jitted code calls (platform C ABI); they return a Trap (0 = carry on) unless noted
void SyncMemory(JitContext* ctx);
std::uint32_t HelperSlow(JitContext* ctx, std::uint64_t* fp, const std::uint32_t* ir);
std::uint32_t HelperCallImport(JitContext* ctx, std::uint64_t index, std::uint64_t* calleeFp);
std::uint64_t HelperIndirect(JitContext* ctx, std::uint64_t typeAndTable, std::uint64_t elem, std::uint64_t* calleeFp);
std::uint32_t HelperClock(JitContext* ctx);
} // namespace jit

/// Null when this CPU has no backend (the interpreter runs instead).
std::shared_ptr<JitCode> JitCompile(const Module& module, std::string* error);
/// Runs defined function `index` of `inst` (its module jitted), frame at fp. Fuel lives in root.
Trap JitRun(Instance& root, Instance& inst, std::uint32_t funcIndex, std::uint64_t* fp);
bool JitAvailable();

} // namespace macro::wasm
