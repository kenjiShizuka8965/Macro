// Shared parts of the wasm JIT backends: executable memory, the C++ helpers jitted code calls, and JitRun.
#include "WasmJit.hpp"
#include <algorithm>
#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#elif !defined(__wasm__)
#include <sys/mman.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

namespace macro::wasm {

#if defined(__x86_64__) || defined(_M_X64)
bool JitCompileX64(const Module& module, JitOutput& out, std::string* error);
#define MACRO_WASM_JIT_BACKEND JitCompileX64
#elif defined(__aarch64__) || defined(_M_ARM64)
bool JitCompileArm64(const Module& module, JitOutput& out, std::string* error);
#define MACRO_WASM_JIT_BACKEND JitCompileArm64
#endif

JitCode::~JitCode() {
    if (!memory) { return; }
#if defined(_WIN32)
    VirtualFree(memory, 0, MEM_RELEASE);
#elif !defined(__wasm__)
    munmap(memory, size);
#endif
}

#if !defined(MACRO_WASM_JIT_BACKEND) || defined(__wasm__)

bool JitAvailable() { return false; }
bool JitSupported() { return false; }
std::shared_ptr<JitCode> JitCompile(const Module&, std::string* error) { if (error) { *error = "no JIT for this CPU"; } return nullptr; }
Trap JitRun(Instance&, Instance&, std::uint32_t, std::uint64_t*) { return Trap::HostError; }

#else

namespace jit {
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
    const FuncInst* f = reinterpret_cast<const FuncInst*>(std::uintptr_t(t.elements[IndexNoSpec(i, t.elements.size())]));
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

} // namespace jit

bool JitAvailable() { return true; }
bool JitSupported() { return true; }

std::shared_ptr<JitCode> JitCompile(const Module& module, std::string* error) {
    JitOutput out;
    if (!MACRO_WASM_JIT_BACKEND(module, out, error)) { return nullptr; }
    auto code = std::make_shared<JitCode>();
    const std::size_t size = (out.bytes.size() + 16383) & ~std::size_t(16383);
#if defined(_WIN32)
    void* mem = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { if (error) { *error = "jit: no memory"; } return nullptr; }
    std::memcpy(mem, out.bytes.data(), out.bytes.size());
    DWORD old;
    VirtualProtect(mem, size, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), mem, size);
#elif defined(__APPLE__) && defined(__aarch64__)
    // Apple silicon: JIT pages are MAP_JIT and toggled writable per thread
    void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (mem == MAP_FAILED) { if (error) { *error = "jit: no memory (MAP_JIT)"; } return nullptr; }
    pthread_jit_write_protect_np(0);
    std::memcpy(mem, out.bytes.data(), out.bytes.size());
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(mem, out.bytes.size());
#else
    void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { if (error) { *error = "jit: no memory"; } return nullptr; }
    std::memcpy(mem, out.bytes.data(), out.bytes.size());
    if (mprotect(mem, size, PROT_READ | PROT_EXEC) != 0) { munmap(mem, size); if (error) { *error = "jit: cannot make code executable"; } return nullptr; }
    __builtin___clear_cache(static_cast<char*>(mem), static_cast<char*>(mem) + out.bytes.size());
#endif
    code->memory = static_cast<std::uint8_t*>(mem), code->size = size;
    code->entry = code->memory + out.entry;
    for (std::size_t e : out.funcs) { code->funcs.push_back(code->memory + e); }
    return code;
}

#if defined(__clang__)
// (UBSan's -fsanitize=function reads a signature word in front of every indirect call target: generated code has
// none, and the word before a page-aligned entry is unmapped - the fuzz build crashed there, not in the JIT)
__attribute__((no_sanitize("function")))
#endif
Trap JitRun(Instance& root, Instance& inst, std::uint32_t funcIndex, std::uint64_t* fp) {
    const Module& m = JitAccess::Mod(inst);
    JitContext ctx{};
    ctx.root = &root, ctx.inst = &inst;
    jit::SyncMemory(&ctx);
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
