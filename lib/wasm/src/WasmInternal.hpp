#pragma once
// Internal to the wasm runtime: the decoded module and the register IR the interpreter (and later the JIT) run.
//
// IR: a function is a stream of 32-bit words: an opcode then its operands. Operands are frame slot indices (64-bit
// slots: [params+locals | operand stack | constants]) or immediates. The frame of a call overlays the caller's
// operand stack at the first argument, so arguments are already in place and results come back where the caller
// expects them.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "macro/wasm/Wasm.hpp"

namespace macro::wasm {

/// `i` when it is below `n`, else 0 - with no branch the CPU could mispredict, so code after a bounds check cannot
/// speculatively touch memory past the sandbox (Spectre v1 index masking; the JITs do the same in machine code).
inline std::uint64_t IndexNoSpec(std::uint64_t i, std::uint64_t n) {
    std::uint64_t mask = 0 - std::uint64_t(i < n);
#if defined(__GNUC__) || defined(__clang__)
    __asm__("" : "+r"(mask)); // (stops the compiler turning the mask back into a branch)
#endif
    return i & mask;
}

// X(name, operand words)
#define MACRO_WASM_OPS(X) \
    X(Unreachable, 0) X(Fuel, 1) X(Copy, 2) X(Br, 1) X(BrIf, 2) X(BrUnless, 2) X(BrTable, 0) X(Return, 0) \
    X(Call, 2) X(CallIndirect, 4) X(Select, 4) X(GlobalGet, 2) X(GlobalSet, 2) X(CanonF32, 1) X(CanonF64, 1) \
    X(RefIsNull, 2) X(RefFunc, 2) X(TableGet, 3) X(TableSet, 3) X(TableSize, 2) X(TableGrow, 4) X(TableFill, 4) \
    X(TableCopy, 5) X(TableInit, 5) X(ElemDrop, 1) X(MemorySize, 1) X(MemoryGrow, 2) X(MemoryInit, 4) X(DataDrop, 1) \
    X(MemoryCopy, 3) X(MemoryFill, 3) \
    X(Load32, 3) X(Load64, 3) X(Load8S32, 3) X(Load8U, 3) X(Load16S32, 3) X(Load16U, 3) X(Load8S64, 3) \
    X(Load16S64, 3) X(Load32S64, 3) X(Store8, 3) X(Store16, 3) X(Store32, 3) X(Store64, 3) \
    X(I32Eqz, 2) X(I32Eq, 3) X(I32Ne, 3) X(I32LtS, 3) X(I32LtU, 3) X(I32GtS, 3) X(I32GtU, 3) X(I32LeS, 3) \
    X(I32LeU, 3) X(I32GeS, 3) X(I32GeU, 3) \
    X(I64Eqz, 2) X(I64Eq, 3) X(I64Ne, 3) X(I64LtS, 3) X(I64LtU, 3) X(I64GtS, 3) X(I64GtU, 3) X(I64LeS, 3) \
    X(I64LeU, 3) X(I64GeS, 3) X(I64GeU, 3) \
    X(F32Eq, 3) X(F32Ne, 3) X(F32Lt, 3) X(F32Gt, 3) X(F32Le, 3) X(F32Ge, 3) \
    X(F64Eq, 3) X(F64Ne, 3) X(F64Lt, 3) X(F64Gt, 3) X(F64Le, 3) X(F64Ge, 3) \
    X(I32Clz, 2) X(I32Ctz, 2) X(I32Popcnt, 2) X(I32Add, 3) X(I32Sub, 3) X(I32Mul, 3) X(I32DivS, 3) X(I32DivU, 3) \
    X(I32RemS, 3) X(I32RemU, 3) X(I32And, 3) X(I32Or, 3) X(I32Xor, 3) X(I32Shl, 3) X(I32ShrS, 3) X(I32ShrU, 3) \
    X(I32Rotl, 3) X(I32Rotr, 3) \
    X(I64Clz, 2) X(I64Ctz, 2) X(I64Popcnt, 2) X(I64Add, 3) X(I64Sub, 3) X(I64Mul, 3) X(I64DivS, 3) X(I64DivU, 3) \
    X(I64RemS, 3) X(I64RemU, 3) X(I64And, 3) X(I64Or, 3) X(I64Xor, 3) X(I64Shl, 3) X(I64ShrS, 3) X(I64ShrU, 3) \
    X(I64Rotl, 3) X(I64Rotr, 3) \
    X(F32Abs, 2) X(F32Neg, 2) X(F32Ceil, 2) X(F32Floor, 2) X(F32Trunc, 2) X(F32Nearest, 2) X(F32Sqrt, 2) \
    X(F32Add, 3) X(F32Sub, 3) X(F32Mul, 3) X(F32Div, 3) X(F32Min, 3) X(F32Max, 3) X(F32Copysign, 3) \
    X(F64Abs, 2) X(F64Neg, 2) X(F64Ceil, 2) X(F64Floor, 2) X(F64Trunc, 2) X(F64Nearest, 2) X(F64Sqrt, 2) \
    X(F64Add, 3) X(F64Sub, 3) X(F64Mul, 3) X(F64Div, 3) X(F64Min, 3) X(F64Max, 3) X(F64Copysign, 3) \
    X(I32WrapI64, 2) X(I32TruncF32S, 2) X(I32TruncF32U, 2) X(I32TruncF64S, 2) X(I32TruncF64U, 2) \
    X(I64ExtendI32S, 2) X(I64TruncF32S, 2) X(I64TruncF32U, 2) X(I64TruncF64S, 2) X(I64TruncF64U, 2) \
    X(F32ConvertI32S, 2) X(F32ConvertI32U, 2) X(F32ConvertI64S, 2) X(F32ConvertI64U, 2) X(F32DemoteF64, 2) \
    X(F64ConvertI32S, 2) X(F64ConvertI32U, 2) X(F64ConvertI64S, 2) X(F64ConvertI64U, 2) X(F64PromoteF32, 2) \
    X(I32Extend8S, 2) X(I32Extend16S, 2) X(I64Extend8S, 2) X(I64Extend16S, 2) X(I64Extend32S, 2) \
    X(I32TruncSatF32S, 2) X(I32TruncSatF32U, 2) X(I32TruncSatF64S, 2) X(I32TruncSatF64U, 2) \
    X(I64TruncSatF32S, 2) X(I64TruncSatF32U, 2) X(I64TruncSatF64S, 2) X(I64TruncSatF64U, 2) \
    X(BrIfI32Eqz, 2) X(BrIfI32Nez, 2) X(BrIfI32Eq, 3) X(BrIfI32Ne, 3) X(BrIfI32LtS, 3) X(BrIfI32LtU, 3) \
    X(BrIfI32GtS, 3) X(BrIfI32GtU, 3) X(BrIfI32LeS, 3) X(BrIfI32LeU, 3) X(BrIfI32GeS, 3) X(BrIfI32GeU, 3) \
    /* interpreter superinstructions (FuseForInterpreter): two instructions in their own words, one dispatch */ \
    X(I32AndLoad32, 7) X(Load32I32Add, 7) X(I32AddI32Add, 7) X(I32AddBrIf, 6) X(I32SubBrIf, 6)

enum class Op : std::uint32_t {
#define MACRO_WASM_ENUM(name, n) name,
    MACRO_WASM_OPS(MACRO_WASM_ENUM)
#undef MACRO_WASM_ENUM
    Count
};

struct CompiledFunc {
    std::uint32_t typeIndex = 0;
    std::uint32_t numParams = 0, numResults = 0;
    std::uint32_t numLocals = 0;     ///< params + declared locals
    std::uint32_t frameSlots = 0;    ///< locals + max operand stack + constants
    std::uint32_t constBase = 0;     ///< first constant slot
    std::vector<std::uint64_t> consts;
    std::vector<std::uint32_t> code;
};

struct ConstExpr {                    ///< global / segment initialisers
    enum Kind : std::uint8_t { Value, GlobalGet, RefFunc, RefNull } kind = Value;
    std::uint64_t bits = 0;           ///< Value: the bits; GlobalGet / RefFunc: the index
};

struct GlobalDesc { ValType type; bool mutable_; ConstExpr init; };
struct TableDesc { ValType type; std::uint32_t min; std::uint32_t max; bool hasMax; };
struct MemoryDesc { std::uint32_t min; std::uint32_t max; bool hasMax; };
struct ElemSegment {
    enum Mode : std::uint8_t { Passive, Active, Declarative } mode = Passive;
    ValType type = ValType::FuncRef;
    std::uint32_t table = 0;
    ConstExpr offset;
    std::vector<ConstExpr> items;
};
struct DataSegment {
    bool active = false;
    ConstExpr offset;
    std::vector<std::uint8_t> bytes;
};

class JitCode;

/// Words of each IR instruction including the opcode (BrTable: 0, variable).
inline constexpr std::uint8_t kOpWords[] = {
#define MACRO_WASM_WORDS(name, n) std::uint8_t(n + 1),
    MACRO_WASM_OPS(MACRO_WASM_WORDS)
#undef MACRO_WASM_WORDS
};

class Module {
public:
    ModuleInfo info;
    CompileOptions options;
    std::vector<std::uint32_t> typeIds;          ///< InternType per type index
    std::vector<std::uint32_t> funcTypes;        ///< type index per function (imports first)
    std::uint32_t numImportedFuncs = 0, numImportedTables = 0, numImportedMemories = 0, numImportedGlobals = 0;
    std::vector<TableDesc> tables;               ///< imports first
    std::vector<MemoryDesc> memories;
    std::vector<GlobalDesc> globals;
    std::vector<ElemSegment> elems;
    std::vector<DataSegment> datas;
    std::vector<CompiledFunc> funcs;             ///< defined functions (index - numImportedFuncs)
    std::int64_t start = -1;
    std::shared_ptr<JitCode> jit;                ///< machine code, when compiled
    std::vector<std::uint8_t> browserBytes;      ///< CompileOptions::browser: the binary for the page's engine
};

void BrowserDestroy(std::int32_t handle); ///< WasmBrowser.cpp

} // namespace macro::wasm
