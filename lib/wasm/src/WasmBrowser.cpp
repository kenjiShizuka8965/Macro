// The browser engine bridge (CompileOptions::browser): on web builds a module can run in the page's own WebAssembly
// engine. macro_web.js provides the "macro" imports below; it calls back into macro_wasm_host for the instance's
// host functions. Values cross as 64-bit slots in our memory; the instance's memory stays in the page and host
// functions see copies (Instance::ExternalBytes), written back when they return.
#include <cstring>
#include "WasmInternal.hpp"

namespace macro::wasm {

#if defined(__wasm__)
#define MACRO_WASM_BRIDGE(name) __attribute__((import_module("macro"), import_name(#name)))
extern "C" {
MACRO_WASM_BRIDGE(wasm_available) int macro_wasm_available();
/// Instantiates `bytes` with one import per function import (signature text per import, ";"-separated).
/// Returns a handle > 0, or 0 (and writes up to errorCap bytes of message).
MACRO_WASM_BRIDGE(wasm_create) int macro_wasm_create(const void* bytes, int size, void* instance, const char* sigs, int sigsLen, char* error, int errorCap);
/// Calls export `name` with the slots (params in, results out); signature text as above; fuel: in / out (or null).
MACRO_WASM_BRIDGE(wasm_call) int macro_wasm_call(int handle, const char* name, int nameLen, std::uint64_t* slots, const char* sig, int sigLen, std::int64_t* fuel);
MACRO_WASM_BRIDGE(wasm_mem_size) std::uint32_t macro_wasm_mem_size(int handle);
MACRO_WASM_BRIDGE(wasm_mem_read) void macro_wasm_mem_read(int handle, std::uint32_t address, std::uint32_t size, void* dst);
MACRO_WASM_BRIDGE(wasm_mem_write) void macro_wasm_mem_write(int handle, std::uint32_t address, std::uint32_t size, const void* src);
MACRO_WASM_BRIDGE(wasm_destroy) void macro_wasm_destroy(int handle);

/// The page runs an import: returns a Trap code (0 = none).
__attribute__((export_name("macro_wasm_host"))) int macro_wasm_host(void* instance, int index, std::uint64_t* slots) {
    return int(static_cast<Instance*>(instance)->RunHostForBrowser(std::uint32_t(index), slots));
}
}

namespace {
std::string Signature(const FuncType& t) {
    auto c = [](ValType v) { return v == ValType::I32 ? 'i' : v == ValType::I64 ? 'I' : v == ValType::F32 ? 'f' : v == ValType::F64 ? 'd' : '?'; };
    std::string s;
    for (ValType v : t.params) { s += c(v); }
    s += ':';
    for (ValType v : t.results) { s += c(v); }
    return s;
}
} // namespace

bool BrowserEngineAvailable() { return macro_wasm_available() != 0; }
void BrowserDestroy(std::int32_t handle) { macro_wasm_destroy(handle); }

bool Instance::BrowserCreate(std::string* error) {
    const Module& m = *m_module;
    std::string sigs;
    for (std::uint32_t i = 0; i < m.numImportedFuncs; ++i) {
        const std::string s = Signature(m_funcs[i]->type);
        if (s.find('?') != std::string::npos) { if (error) { *error = "reference-typed import"; } return false; }
        sigs += (i ? ";" : "") + s;
    }
    std::vector<std::uint8_t> bytes = m.options.fuel ? InstrumentFuel(m.browserBytes, error) : m.browserBytes;
    if (!bytes.empty()) { bytes = CapResources(bytes, m_limits.maxMemoryPages, m_limits.maxTableSize, error); } // (the page's engine keeps to our caps)
    if (bytes.empty()) { return false; }
    char message[256] = {};
    m_external = macro_wasm_create(bytes.data(), int(bytes.size()), this, sigs.data(), int(sigs.size()), message, int(sizeof message) - 1);
    if (m_external <= 0) { if (error) { *error = message[0] ? message : "the page has no WebAssembly bridge"; } m_external = 0; return false; }
    return true;
}

Trap Instance::BrowserCall(const FuncInst& func, std::uint64_t* slots) {
    std::string name;
    for (const ExportDesc& e : m_module->info.exports) { if (e.kind == ExternKind::Func && e.index == func.index) { name = e.name; break; } }
    if (name.empty()) { m_trapMessage = "the browser engine calls exported functions only"; return Trap::HostError; }
    const std::string sig = Signature(func.type);
    if (sig.find('?') != std::string::npos) { m_trapMessage = "reference values do not cross the browser bridge"; return Trap::HostError; }
    std::int64_t fuel = m_fuel;
    m_trapMessage.clear();
    const int t = macro_wasm_call(m_external, name.data(), int(name.size()), slots, sig.data(), int(sig.size()), m_module->options.fuel ? &fuel : nullptr);
    if (m_module->options.fuel) { m_fuel = fuel; }
    for (std::size_t i = 0; i < func.type.results.size(); ++i) {
        if (func.type.results[i] == ValType::I32 || func.type.results[i] == ValType::F32) { slots[i] &= 0xffffffffu; }
    }
    return Trap(t);
}

std::span<std::uint8_t> Instance::ExternalBytes(std::uint32_t address, std::uint32_t size) {
    if (std::uint64_t(address) + size > macro_wasm_mem_size(m_external)) { return {}; }
    auto& copy = m_externalCopies.emplace_back(address, std::vector<std::uint8_t>(size));
    if (size) { macro_wasm_mem_read(m_external, address, size, copy.second.data()); }
    return {copy.second.data(), size};
}

void Instance::FlushExternal() {
    for (const auto& [address, bytes] : m_externalCopies) { if (!bytes.empty()) { macro_wasm_mem_write(m_external, address, std::uint32_t(bytes.size()), bytes.data()); } }
    m_externalCopies.clear();
}

Trap Instance::RunHostForBrowser(std::uint32_t index, std::uint64_t* slots) {
    if (index >= m_module->numImportedFuncs || !m_funcs[index]->host) { return Trap::HostError; }
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> saved(m_externalCopies.begin(), m_externalCopies.end());
    m_externalCopies.clear();
    const Trap t = m_funcs[index]->host(*this, slots);
    FlushExternal();
    m_externalCopies = std::move(saved); // (a nested call's copies were its own)
    return t;
}

#else // native builds: no page, no bridge

bool BrowserEngineAvailable() { return false; }
void BrowserDestroy(std::int32_t) {}
bool Instance::BrowserCreate(std::string* error) { if (error) { *error = "not a web build"; } return false; }
Trap Instance::BrowserCall(const FuncInst&, std::uint64_t*) { return Trap::HostError; }
std::span<std::uint8_t> Instance::ExternalBytes(std::uint32_t, std::uint32_t) { return {}; }
void Instance::FlushExternal() {}
Trap Instance::RunHostForBrowser(std::uint32_t, std::uint64_t*) { return Trap::HostError; }

#endif

} // namespace macro::wasm
