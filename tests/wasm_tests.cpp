// WebAssembly runtime tests: the official spec test suite (WebAssembly 2.0, no SIMD), converted by
// tools/dev/wast_convert.py into tests/data/wasm_spec_2.0.pack, plus engine-specific checks (budgets, determinism,
// host calls). Run from the repository root. MACRO_WASM_TEST=<substring> runs only matching spec files (=api: only the API tests); -v prints
// every failure.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include "macro/mods/ModManager.hpp"
#include "macro/mods/ModsModule.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/wasm/Wasm.hpp"

using namespace macro::wasm;

namespace {

int g_failures = 0;
bool g_verbose = false;
CompileOptions g_specOptions; // the spec suite also runs with fuel checks, then determinism mode, compiled in

#define CHECK(cond) do { if (!(cond)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

std::string Unhex(const std::string& h) {
    if (h == "-") { return {}; }
    std::string out;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) { out.push_back(char(std::strtol(h.substr(i, 2).c_str(), nullptr, 16))); }
    return out;
}

std::vector<std::string> Split(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    std::string w;
    while (in >> w) { out.push_back(w); }
    return out;
}

bool ParseValue(const std::string& text, Value& v) {
    const std::size_t colon = text.find(':');
    const std::string t = text.substr(0, colon), rest = text.substr(colon + 1);
    if (t == "i32") { v = {ValType::I32, std::strtoull(rest.c_str(), nullptr, 10)}; return true; }
    if (t == "i64") { v = {ValType::I64, std::strtoull(rest.c_str(), nullptr, 10)}; return true; }
    if (t == "f32") { v = {ValType::F32, std::strtoull(rest.c_str(), nullptr, 10)}; return true; }
    if (t == "f64") { v = {ValType::F64, std::strtoull(rest.c_str(), nullptr, 10)}; return true; }
    if (t == "funcref") { v = {ValType::FuncRef, 0}; return rest == "null"; }
    if (t == "externref") { v = {ValType::ExternRef, rest == "null" ? 0 : std::strtoull(rest.c_str(), nullptr, 10) + 1}; return true; }
    return false;
}

bool Matches(const std::string& expect, const Value& got) {
    if (expect.rfind("either{", 0) == 0) {
        const std::string inner = expect.substr(7, expect.size() - 8);
        std::size_t start = 0;
        while (start <= inner.size()) {
            const std::size_t bar = inner.find('|', start);
            if (Matches(inner.substr(start, bar - start), got)) { return true; }
            if (bar == std::string::npos) { break; }
            start = bar + 1;
        }
        return false;
    }
    const std::size_t colon = expect.find(':');
    const std::string t = expect.substr(0, colon), rest = expect.substr(colon + 1);
    if (t == "f32" && rest == "nan:canonical") { return got.type == ValType::F32 && (got.bits & 0x7fffffffu) == 0x7fc00000u; }
    if (t == "f32" && rest == "nan:arithmetic") { return got.type == ValType::F32 && (got.bits & 0x7fc00000u) == 0x7fc00000u; }
    if (t == "f64" && rest == "nan:canonical") { return got.type == ValType::F64 && (got.bits & 0x7fffffffffffffffull) == 0x7ff8000000000000ull; }
    if (t == "f64" && rest == "nan:arithmetic") { return got.type == ValType::F64 && (got.bits & 0x7ff8000000000000ull) == 0x7ff8000000000000ull; }
    if (rest == "any") { return got.bits != 0; }
    Value want;
    if (!ParseValue(expect, want)) { return false; }
    return want.type == got.type && want.bits == got.bits;
}

std::shared_ptr<FuncInst> HostNop(FuncType type) {
    auto f = std::make_shared<FuncInst>();
    f->typeId = InternType(type), f->type = std::move(type);
    f->host = [](Instance&, std::uint64_t*) { return Trap::None; };
    return f;
}

void AddSpectest(Imports& imports) {
    using V = ValType;
    imports.Add("spectest", "print", HostNop({}));
    imports.Add("spectest", "print_i32", HostNop({{V::I32}, {}}));
    imports.Add("spectest", "print_i64", HostNop({{V::I64}, {}}));
    imports.Add("spectest", "print_f32", HostNop({{V::F32}, {}}));
    imports.Add("spectest", "print_f64", HostNop({{V::F64}, {}}));
    imports.Add("spectest", "print_i32_f32", HostNop({{V::I32, V::F32}, {}}));
    imports.Add("spectest", "print_f64_f64", HostNop({{V::F64, V::F64}, {}}));
    auto global = [&](const char* name, V type, std::uint64_t bits) {
        auto g = std::make_shared<GlobalInst>();
        g->type = type, g->bits = bits;
        imports.Add("spectest", name, g);
    };
    global("global_i32", V::I32, 666);
    global("global_i64", V::I64, 666);
    global("global_f32", V::F32, Value::F32(666.6f).bits);
    global("global_f64", V::F64, Value::F64(666.6).bits);
    auto table = std::make_shared<TableInst>();
    table->elements.assign(10, 0), table->max = 20, table->hasMax = true;
    imports.Add("spectest", "table", table);
    auto memory = std::make_shared<MemoryInst>();
    memory->bytes.assign(65536, 0), memory->maxPages = 2, memory->hasMax = true;
    imports.Add("spectest", "memory", memory);
}

struct SpecFile {
    std::string name;
    int passed = 0, failed = 0;
};

void RunSpec(const std::map<std::string, std::string>& pack, const std::string& txtName, SpecFile& result) {
    std::istringstream lines(pack.at(txtName));
    const std::string base = txtName.substr(0, txtName.size() - 4);
    std::vector<std::unique_ptr<Instance>> keep;
    std::map<std::string, Instance*> named;
    Instance* current = nullptr;
    Imports registry;
    AddSpectest(registry);
    std::string line;
    int lineNo = 0;
    bool skipping = false; // the current module was text-format only (not converted)
    auto fail = [&](const std::string& what) {
        ++result.failed;
        if (g_verbose || result.failed <= 3) { std::printf("    %s:%d %s\n", base.c_str(), lineNo, what.c_str()); }
    };
    auto bytesOf = [&](const std::string& file) -> const std::string& { return pack.at(file); };
    auto decode = [&](const std::string& file, std::string* err) {
        const std::string& b = bytesOf(file);
        return Decode({reinterpret_cast<const std::uint8_t*>(b.data()), b.size()}, g_specOptions, err);
    };
    auto target = [&](const std::string& id) -> Instance* {
        if (id == "-") { return current; }
        const auto it = named.find(id);
        return it == named.end() ? nullptr : it->second;
    };
    // runs "<id> <field> <args...>" (from index i); returns trap and results
    auto invoke = [&](const std::vector<std::string>& w, std::size_t i, std::size_t end, Trap& trap, std::vector<Value>& results) -> bool {
        Instance* inst = target(w[i]);
        if (!inst) { fail("no instance " + w[i]); return false; }
        const std::string& field = w[i + 1];
        if (field.rfind("get:", 0) == 0) {
            const auto g = inst->ExportedGlobal(Unhex(field.substr(4)));
            if (!g) { fail("no global"); return false; }
            trap = Trap::None;
            std::uint64_t bits = g->bits;
            if (g->type == ValType::I32 || g->type == ValType::F32) { bits &= 0xffffffffu; }
            results.push_back({g->type, bits});
            return true;
        }
        std::vector<Value> args;
        for (std::size_t k = i + 2; k < end; ++k) {
            Value v;
            if (!ParseValue(w[k], v)) { fail("bad arg " + w[k]); return false; }
            args.push_back(v);
        }
        inst->SetFuel(INT64_MAX);
        trap = inst->Call(Unhex(field), args, &results);
        return true;
    };
    while (std::getline(lines, line)) {
        ++lineNo;
        const std::vector<std::string> w = Split(line);
        if (w.empty()) { continue; }
        const std::string& cmd = w[0];
        if (cmd == "skip") { continue; }
        if (cmd == "module" && w[2] == "SKIP") { current = nullptr, skipping = true; continue; }
        if (skipping && (cmd == "return" || cmd == "action" || cmd == "trap" || cmd == "exhaust") && w[1] == "-") { continue; }
        if (cmd == "module") {
            skipping = false;
            std::string err;
            auto mod = decode(w[2], &err);
            if (!mod) { fail("decode failed: " + err); current = nullptr; continue; }
            auto inst = Instance::Instantiate(mod, registry, {}, &err);
            if (!inst) { fail("instantiate failed: " + err); current = nullptr; continue; }
            current = inst.get();
            if (w[1] != "-") { named[w[1]] = current; }
            keep.push_back(std::move(inst));
            ++result.passed;
        } else if (cmd == "register") {
            Instance* inst = target(w[2]);
            if (!inst) { fail("register: no instance"); continue; }
            registry.AddInstance(Unhex(w[1]), *inst);
        } else if (cmd == "return" || cmd == "action") {
            std::size_t eq = w.size();
            for (std::size_t k = 1; k < w.size(); ++k) { if (w[k] == "=") { eq = k; } }
            Trap trap;
            std::vector<Value> results;
            if (!invoke(w, 1, eq, trap, results)) { continue; }
            if (trap != Trap::None) { fail(line + " -> trap " + TrapName(trap)); continue; }
            if (cmd == "action") { ++result.passed; continue; }
            const std::size_t nexp = w.size() - std::min(w.size(), eq + 1);
            bool ok = results.size() == nexp;
            for (std::size_t k = 0; ok && k < nexp; ++k) { ok = Matches(w[eq + 1 + k], results[k]); }
            if (ok) { ++result.passed; }
            else {
                std::string got;
                for (const Value& v : results) { got += " " + std::to_string(int(v.type)) + ":" + std::to_string(v.bits); }
                fail(line + " -> got" + got);
            }
        } else if (cmd == "trap" || cmd == "exhaust") {
            std::size_t bang = w.size();
            for (std::size_t k = 1; k < w.size(); ++k) { if (w[k] == "!") { bang = k; } }
            Trap trap;
            std::vector<Value> results;
            if (!invoke(w, 1, bang, trap, results)) { continue; }
            const std::string msg = bang + 1 < w.size() ? Unhex(w[bang + 1]) : "";
            if (trap == Trap::None) { fail(line + " -> no trap (expected " + msg + ")"); continue; }
            if (cmd == "exhaust" && trap != Trap::CallStackExhausted) { fail("expected exhaustion, got " + std::string(TrapName(trap))); continue; }
            if (cmd == "trap" && msg.rfind(TrapName(trap), 0) != 0 && std::string(TrapName(trap)).rfind(msg, 0) != 0) {
                fail("trap message: expected '" + msg + "' got '" + TrapName(trap) + "'");
                continue;
            }
            ++result.passed;
        } else if (cmd == "invalid" || cmd == "malformed") {
            std::string err;
            if (decode(w[1], &err)) { fail(cmd + " module accepted (" + Unhex(w[2]) + ")"); }
            else { ++result.passed; }
        } else if (cmd == "unlinkable" || cmd == "uninstantiable") {
            std::string err;
            auto mod = decode(w[1], &err);
            if (!mod) { fail(cmd + " module did not decode: " + err); continue; }
            auto inst = Instance::Instantiate(mod, registry, {}, &err);
            if (inst) { fail(cmd + " module instantiated (" + Unhex(w[2]) + ")"); keep.push_back(std::move(inst)); }
            else { ++result.passed; }
        } else {
            fail("unknown command " + cmd);
        }
    }
}

std::map<std::string, std::string> LoadPack(const char* path) {
    std::map<std::string, std::string> out;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) { return out; }
    std::string data;
    char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) { data.append(buf, n); }
    std::fclose(f);
    std::size_t p = 0;
    while (p < data.size()) {
        const std::size_t nl = data.find('\n', p);
        const std::string header = data.substr(p, nl - p);
        const std::size_t sp = header.rfind(' ');
        const std::size_t size = std::strtoull(header.c_str() + sp + 1, nullptr, 10);
        out[header.substr(0, sp)] = data.substr(nl + 1, size);
        p = nl + 1 + size;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Engine-specific tests. Modules are hand-assembled bytes.

struct Asm {
    std::vector<std::uint8_t> b{0, 'a', 's', 'm', 1, 0, 0, 0};
    static void Leb(std::vector<std::uint8_t>& o, std::uint64_t v) { do { std::uint8_t c = v & 0x7f; v >>= 7; if (v) { c |= 0x80; } o.push_back(c); } while (v); }
    void Section(std::uint8_t id, const std::vector<std::uint8_t>& body) { b.push_back(id); Leb(b, body.size()); b.insert(b.end(), body.begin(), body.end()); }
};

// (module (func (export "loop") (param i32) (result i32) ... counts down) (func (export "fib") ...))
std::vector<std::uint8_t> LoopModule() {
    Asm a;
    a.Section(1, {1, 0x60, 1, 0x7f, 1, 0x7f});                    // type 0: (i32) -> i32
    a.Section(3, {2, 0, 0});                                       // two functions of type 0
    a.Section(7, {2, 4, 'l', 'o', 'o', 'p', 0, 0, 3, 'f', 'i', 'b', 0, 1});
    // loop: local.get 0; loop: local.get 0; i32.const 1; i32.sub; local.tee 0; br_if 0; end; local.get 0 (=0)
    const std::vector<std::uint8_t> loop = {0, 0x03, 0x40, 0x20, 0, 0x41, 1, 0x6b, 0x22, 0, 0x0d, 0, 0x0b, 0x20, 0, 0x0b};
    // fib(n) = n < 2 ? n : fib(n-1) + fib(n-2)
    const std::vector<std::uint8_t> fib = {0, 0x20, 0, 0x41, 2, 0x48, 0x04, 0x7f, 0x20, 0, 0x05, 0x20, 0, 0x41, 1, 0x6b, 0x10, 1,
                                           0x20, 0, 0x41, 2, 0x6b, 0x10, 1, 0x6a, 0x0b, 0x0b};
    std::vector<std::uint8_t> code{2};
    Asm::Leb(code, loop.size()); code.insert(code.end(), loop.begin(), loop.end());
    Asm::Leb(code, fib.size()); code.insert(code.end(), fib.begin(), fib.end());
    a.Section(10, code);
    return a.b;
}

void TestBudgets() {
    std::printf("budgets\n");
    const std::vector<std::uint8_t> bytes = LoopModule();
    CompileOptions opts;
    opts.fuel = true;
    std::string err;
    auto mod = Decode(bytes, opts, &err);
    CHECK(mod != nullptr);
    if (!mod) { std::printf("  %s\n", err.c_str()); return; }
    auto inst = Instance::Instantiate(mod, {}, {}, &err);
    CHECK(inst != nullptr);
    std::vector<Value> r;
    inst->SetFuel(1000);
    CHECK(inst->Call("loop", std::vector<Value>{Value::I32(10)}, &r) == Trap::None);
    CHECK(r.size() == 1 && r[0].i32() == 0);
    const std::int64_t used = 1000 - inst->Fuel();
    CHECK(used > 10 && used < 200); // ~a few units per iteration
    inst->SetFuel(1000);
    CHECK(inst->Call("loop", std::vector<Value>{Value::I32(100000)}, &r) == Trap::OutOfFuel);
    // deterministic: the same call costs the same fuel every time
    inst->SetFuel(5000);
    inst->Call("loop", std::vector<Value>{Value::I32(50)}, nullptr);
    const std::int64_t a = inst->Fuel();
    inst->SetFuel(5000);
    inst->Call("loop", std::vector<Value>{Value::I32(50)}, nullptr);
    CHECK(inst->Fuel() == a);
    // interrupt (a time budget sets this from another thread)
    inst->SetFuel(INT64_MAX);
    inst->Interrupt();
    CHECK(inst->Call("loop", std::vector<Value>{Value::I32(100)}, &r) == Trap::Interrupted);
    inst->ClearInterrupt();
    // recursion depth cap
    Limits lim;
    lim.maxCallDepth = 50;
    auto shallow = Instance::Instantiate(mod, {}, lim, &err);
    r.clear();
    CHECK(shallow->Call("fib", std::vector<Value>{Value::I32(20)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 6765);
    CHECK(shallow->Call("fib", std::vector<Value>{Value::I32(60)}, &r) == Trap::CallStackExhausted); // depth 60 > 50
}

void TestHostCalls() {
    std::printf("host calls\n");
    // (import "env" "add" (func (param i32 i32) (result i32))) (func (export "f") (param i32) (result i32) local.get 0 i32.const 5 call 0)
    Asm a;
    a.Section(1, {2, 0x60, 2, 0x7f, 0x7f, 1, 0x7f, 0x60, 1, 0x7f, 1, 0x7f});
    a.Section(2, {1, 3, 'e', 'n', 'v', 3, 'a', 'd', 'd', 0, 0});
    a.Section(3, {1, 1});
    a.Section(7, {1, 1, 'f', 0, 1});
    const std::vector<std::uint8_t> body = {0, 0x20, 0, 0x41, 5, 0x10, 0, 0x0b};
    std::vector<std::uint8_t> code{1};
    Asm::Leb(code, body.size()); code.insert(code.end(), body.begin(), body.end());
    a.Section(10, code);
    std::string err;
    auto mod = Decode(a.b, {}, &err);
    CHECK(mod != nullptr);
    Imports imports;
    int calls = 0;
    imports.AddFunction("env", "add", {{ValType::I32, ValType::I32}, {ValType::I32}}, [&](Instance&, std::uint64_t* s) {
        ++calls;
        s[0] = std::uint32_t(std::uint32_t(s[0]) + std::uint32_t(s[1]) * 10);
        return Trap::None;
    });
    auto inst = Instance::Instantiate(mod, imports, {}, &err);
    CHECK(inst != nullptr);
    std::vector<Value> r;
    CHECK(inst->Call("f", std::vector<Value>{Value::I32(7)}, &r) == Trap::None);
    CHECK(calls == 1 && r.size() == 1 && r[0].i32() == 57);
    // a host error stops the call
    Imports bad;
    bad.AddFunction("env", "add", {{ValType::I32, ValType::I32}, {ValType::I32}}, [](Instance& i, std::uint64_t*) {
        i.SetTrapMessage("denied");
        return Trap::HostError;
    });
    auto inst2 = Instance::Instantiate(mod, bad, {}, &err);
    CHECK(inst2->Call("f", std::vector<Value>{Value::I32(7)}, &r) == Trap::HostError && inst2->TrapMessage() == "denied");
    // missing import: link error, not a crash
    CHECK(Instance::Instantiate(mod, {}, {}, &err) == nullptr && err.find("unknown import") != std::string::npos);
}

void TestDeterminism() {
    std::printf("determinism\n");
    // (func (export "nan") (result i32) f32.const 0 f32.const 0 f32.div i32.reinterpret_f32)
    Asm a;
    a.Section(1, {1, 0x60, 0, 1, 0x7f});
    a.Section(3, {1, 0});
    a.Section(7, {1, 3, 'n', 'a', 'n', 0, 0});
    const std::vector<std::uint8_t> body = {0, 0x43, 0, 0, 0, 0, 0x43, 0, 0, 0, 0, 0x95, 0xbc, 0x0b};
    std::vector<std::uint8_t> code{1};
    Asm::Leb(code, body.size()); code.insert(code.end(), body.begin(), body.end());
    a.Section(10, code);
    CompileOptions det;
    det.canonicalNaN = true;
    auto inst = Instance::Instantiate(Decode(a.b, det, nullptr), {}, {}, nullptr);
    std::vector<Value> r;
    CHECK(inst && inst->Call("nan", {}, &r) == Trap::None && r.size() == 1);
    CHECK(!r.empty() && std::uint32_t(r[0].i32()) == 0x7fc00000u); // x86 alone gives 0xffc00000 (the sign differs by CPU)
}

void TestPerformance(bool jit) {
    std::printf("performance (%s)\n", jit ? "jit" : "interpreter");
    CompileOptions o;
    o.jit = jit;
    auto mod = Decode(LoopModule(), o, nullptr);
    if (!jit) { CHECK(IrListing(*mod).find("I32SubBrIf") != std::string::npos); } // (the countdown's sub + br_if: one dispatch)
    auto inst = Instance::Instantiate(mod, {}, {}, nullptr);
    std::vector<Value> r;
    const auto t0 = std::chrono::steady_clock::now();
    inst->Call("fib", std::vector<Value>{Value::I32(27)}, &r);
    const auto t1 = std::chrono::steady_clock::now();
    inst->Call("loop", std::vector<Value>{Value::I32(100000000)}, nullptr);
    const auto t2 = std::chrono::steady_clock::now();
    const double fibMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double loopMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    CHECK(r.size() == 1 && r[0].i32() == 196418);
    // memory: sum(n) adds n i32 loads walking one 64 KB page (every access bounds-checked; JIT: plus the
    // speculation mask) - what memory-heavy mod code pays per access
    Asm m;
    m.Section(1, {1, 0x60, 1, 0x7f, 1, 0x7f});
    m.Section(3, {1, 0});
    m.Section(5, {1, 0x00, 1});
    m.Section(7, {1, 3, 's', 'u', 'm', 0, 0});
    const std::vector<std::uint8_t> sum = {1, 2, 0x7f, 0x03, 0x40, 0x20, 1, 0x20, 2, 0x41, 0xfc, 0xff, 0x03, 0x71, 0x28, 0x02, 0x00, 0x6a, 0x21, 1,
                                           0x20, 2, 0x41, 4, 0x6a, 0x21, 2, 0x20, 0, 0x41, 1, 0x6b, 0x22, 0, 0x0d, 0, 0x0b, 0x20, 1, 0x0b};
    std::vector<std::uint8_t> code{1};
    Asm::Leb(code, sum.size()); code.insert(code.end(), sum.begin(), sum.end());
    m.Section(10, code);
    auto memInst = Instance::Instantiate(Decode(m.b, o, nullptr), {}, {}, nullptr);
    CHECK(memInst != nullptr);
    if (!memInst) { return; }
    const auto t3 = std::chrono::steady_clock::now();
    r.clear();
    const Trap memTrap = memInst->Call("sum", std::vector<Value>{Value::I32(50000000)}, &r);
    CHECK(memTrap == Trap::None && r.size() == 1 && r[0].i32() == 0);
    if (memTrap != Trap::None || r.size() != 1) { std::printf("  sum: trap %s, %zu results\n", TrapName(memTrap), r.size()); }
    const double sumMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t3).count();
    // the same with the speculation mask off (CompileOptions::speculationSafe = false: trusted code)
    CompileOptions trusted = o;
    trusted.speculationSafe = false;
    auto fastInst = Instance::Instantiate(Decode(m.b, trusted, nullptr), {}, {}, nullptr);
    double fastMs = 0.0;
    if (fastInst) {
        r.clear();
        const auto t4 = std::chrono::steady_clock::now();
        CHECK(fastInst->Call("sum", std::vector<Value>{Value::I32(50000000)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 0);
        fastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t4).count();
    }
    std::printf("  fib(27) %.1f ms (%.1f M calls/s), countdown loop %.2f ns/iteration, memory loads %.2f ns/iteration (%.2f unmasked)\n", fibMs, 0.317811 * 1000.0 / fibMs,
                loopMs * 1e6 / 1e8, sumMs * 1e6 / 5e7, fastMs * 1e6 / 5e7);
}

// ---------------------------------------------------------------------------------------------------------------
// Mods: host API, profiles, ModManager

std::string ReadText(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
void WriteText(const std::string& path, const std::string& text) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

void TestModHeader() {
    std::printf("mod C header\n");
    using namespace macro::mods;
    ModApi api;
    AddCoreApi(api);
    const std::string header = api.CHeader();
    if (std::getenv("MACRO_WRITE_MOD_HEADER")) { WriteText("sdk/mods/include/macro_mod.h", header); }
    // the shipped header must match the API (regenerate: MACRO_WRITE_MOD_HEADER=1 zig build wasm-test)
    CHECK(ReadText("sdk/mods/include/macro_mod.h") == header);
    CHECK(header.find("MACRO_IMPORT(\"log\") void macro_log(const char* text, int32_t length);") != std::string::npos);
    CHECK(header.find("double macro_time(void);") != std::string::npos);
    // a profile's header leaves out what it may not use
    api.Add("give_gold", "gameplay", "Gives the player gold.", {"amount"}, [](ModContext&, std::int32_t) {});
    ModProfile cosmetic{"cosmetic", {"cosmetic"}};
    CHECK(api.CHeader(&cosmetic).find("give_gold") == std::string::npos);
    CHECK(api.CHeader().find("give_gold") != std::string::npos);
}

void TestVersions() {
    std::printf("versions\n");
    using macro::mods::VersionSatisfies;
    CHECK(VersionSatisfies("1.2.3", "^1.0"));
    CHECK(!VersionSatisfies("2.0.0", "^1.0"));
    CHECK(VersionSatisfies("0.3.4", "^0.3"));
    CHECK(!VersionSatisfies("0.4.0", "^0.3"));
    CHECK(VersionSatisfies("1.4.9", "~1.4"));
    CHECK(!VersionSatisfies("1.5.0", "~1.4"));
    CHECK(VersionSatisfies("1.5.0", ">=1.0 <2"));
    CHECK(!VersionSatisfies("2.0.0", ">=1.0 <2"));
    CHECK(VersionSatisfies("1.2.7", "1.2"));
    CHECK(VersionSatisfies("1.2.7", "1.x"));
    CHECK(VersionSatisfies("3.0.0", "^1 || ^3"));
    CHECK(VersionSatisfies("9.9.9", "*"));
    CHECK(!VersionSatisfies("1.0.0", "1.0.1"));
}

/// InstrumentFuel: the metered copy still validates (every spec module), behaves the same with enough fuel, and an
/// endless loop stops with `unreachable` once the exported counter is spent.
void TestInstrumentFuel(const std::map<std::string, std::string>& pack) {
    std::printf("fuel instrumentation\n");
    int modules = 0, bad = 0;
    for (const auto& [name, data] : pack) {
        if (name.size() < 5 || name.compare(name.size() - 5, 5, ".wasm") != 0) { continue; }
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        CompileOptions plain;
        plain.jit = false;
        if (!Decode(bytes, plain)) { continue; } // (invalid on purpose: assert_invalid modules)
        ++modules;
        std::string err;
        const std::vector<std::uint8_t> metered = InstrumentFuel(bytes, &err);
        if (metered.empty() || !Decode(metered, plain, &err)) { if (++bad <= 3) { std::printf("  %s: %s\n", name.c_str(), err.c_str()); } }
    }
    std::printf("  %d spec modules instrumented, %d failed to validate afterwards\n", modules, bad);
    CHECK(bad == 0);
    // CapResources (the browser engine's page / table caps): every spec module either still validates with its
    // maximums lowered, or is refused because a minimum is above the cap; a capped memory cannot grow past it
    int capped = 0, refused = 0, capBad = 0;
    for (const auto& [name, data] : pack) {
        if (name.size() < 5 || name.compare(name.size() - 5, 5, ".wasm") != 0) { continue; }
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        CompileOptions plain;
        plain.jit = false;
        if (!Decode(bytes, plain)) { continue; }
        std::string err;
        const std::vector<std::uint8_t> out = CapResources(bytes, 2, 100, &err);
        if (out.empty()) { ++refused; continue; }
        ++capped;
        if (!Decode(out, plain, &err)) { if (++capBad <= 3) { std::printf("  capped %s: %s\n", name.c_str(), err.c_str()); } }
    }
    CHECK(capBad == 0 && capped > 1000);
    { // (module (memory (export "m") 1) (func (export "grow") (param i32) (result i32) local.get 0 memory.grow))
        Asm a;
        a.Section(1, {1, 0x60, 1, 0x7f, 1, 0x7f});
        a.Section(3, {1, 0});
        a.Section(5, {1, 0x00, 1});
        a.Section(7, {1, 4, 'g', 'r', 'o', 'w', 0, 0});
        a.Section(10, {1, 6, 0, 0x20, 0, 0x40, 0, 0x0b});
        const std::vector<std::uint8_t> out = CapResources(a.b, 3, 10);
        CompileOptions plain;
        auto inst = Instance::Instantiate(Decode(out, plain), {}, {}, nullptr);
        std::vector<Value> r;
        CHECK(inst && inst->Call("grow", std::vector<Value>{Value::I32(2)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 1); // 1 -> 3 pages: fine
        r.clear();
        CHECK(inst && inst->Call("grow", std::vector<Value>{Value::I32(1)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == -1); // past the cap: refused
        CHECK(CapResources(a.b, 0, 10).empty()); // (a minimum above the cap)
    }
    std::printf("  resource caps: %d spec modules capped and still valid (%d refused: minimum above the cap), %d invalid\n", capped, refused, capBad);
    CHECK(modules > 100 && bad == 0);
    const std::vector<std::uint8_t> loop = LoopModule();
    const std::vector<std::uint8_t> metered = InstrumentFuel(loop);
    auto mod = Decode(metered, {});
    auto inst = mod ? Instance::Instantiate(mod, {}) : nullptr;
    CHECK(inst != nullptr);
    if (!inst) { return; }
    auto fuel = inst->ExportedGlobal("__macro_fuel");
    CHECK(fuel && fuel->type == ValType::I64 && fuel->mutable_);
    std::vector<Value> r;
    fuel->bits = 100000;
    CHECK(inst->Call("loop", std::vector<Value>{Value::I32(10)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 0);
    const std::int64_t used = 100000 - std::int64_t(fuel->bits);
    CHECK(used > 10 && used < 400);
    fuel->bits = 1000;
    CHECK(inst->Call("loop", std::vector<Value>{Value::I32(100000)}, &r) == Trap::Unreachable && std::int64_t(fuel->bits) < 0);
}

void TestModManager() {
    std::printf("mod manager\n");
    using namespace macro::mods;
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "macro_mod_test";
    fs::remove_all(root);
    const fs::path mods = root / "mods";
    auto writeMod = [&](const std::string& folder, const std::string& manifest, const std::string& wasmFrom = "") {
        WriteText((mods / folder / "mod.json").string(), manifest);
        if (!wasmFrom.empty()) { fs::copy_file(wasmFrom, mods / folder / "mod.wasm", fs::copy_options::overwrite_existing); }
    };
    writeMod("hello", ReadText("sdk/mods/example/mod.json"), "tests/mods/hello.wasm");
    writeMod("greedy", R"({"id":"greedy","version":"1.0.0","profile":"cosmetic","entry":"mod.wasm"})", "tests/mods/greedy.wasm");
    writeMod("cheater", R"({"id":"cheater","version":"1.0.0","profile":"cosmetic","entry":"mod.wasm"})", "tests/mods/cheater.wasm");
    writeMod("tree-lib", R"({"id":"tree-lib","version":"2.1.0"})");
    writeMod("forest", R"({"id":"forest","version":"1.0.0","dependencies":["tree-lib@^2"]})");
    writeMod("old-forest", R"({"id":"old-forest","version":"1.0.0","dependencies":["tree-lib@^1"]})");
    writeMod("future", R"({"id":"future","version":"1.0.0","game":"^2"})");
    WriteText((mods / "tree-lib" / "trees.txt").string(), "lib");
    WriteText((mods / "forest" / "trees.txt").string(), "forest");

    ModApi api;
    AddCoreApi(api);
    int gold = 0;
    api.Add("give_gold", "gameplay", "Gives the player gold.", {"amount"}, [&](ModContext&, std::int32_t amount) { gold += amount; });
    ModManagerConfig cfg;
    cfg.modFolders = {mods.string()};
    cfg.gameVersion = "1.3.0";
    cfg.api = &api;
    ModProfile cosmetic{"cosmetic", {"cosmetic"}};
    cosmetic.fuelPerCall = 2'000'000, cosmetic.millisecondsPerCall = 50;
    cfg.profiles = {cosmetic, ModProfile{"gameplay", {"cosmetic", "gameplay"}}};
    ModManager mm(cfg);
    mm.Scan();
    CHECK(mm.Mods().size() == 7);
    for (const char* id : {"hello", "greedy", "cheater", "forest", "old-forest", "tree-lib", "future"}) { mm.SetEnabled(id, true); }
    mm.SetLoadOrder({"forest", "hello"}); // forest first by choice, but its dependency must come before it
    const std::vector<std::string> problems = mm.Apply();
    auto has = [&](const std::string& needle) {
        for (const std::string& p : problems) { if (p.find(needle) != std::string::npos) { return true; } }
        return false;
    };
    CHECK(has("old-forest: needs \"tree-lib\" ^1 (installed: 2.1.0)"));
    CHECK(has("future: made for game version ^2"));
    CHECK(has("cheater: unknown import macro.give_gold") && has("not offered to profile \"cosmetic\""));
    CHECK(gold == 0);
    const std::vector<std::string> order = mm.LoadOrder();
    auto pos = [&](const std::string& id) { return std::find(order.begin(), order.end(), id) - order.begin(); };
    CHECK(pos("tree-lib") < pos("forest") && pos("forest") < pos("hello"));
    CHECK(std::find(order.begin(), order.end(), "old-forest") == order.end());
    // content: the later mod's file wins
    auto content = mm.ContentMount(std::make_unique<macro::MemoryMount>());
    const auto trees = content->Read("trees.txt");
    CHECK(trees && std::string(reinterpret_cast<const char*>(trees->data()), trees->size()) == "forest");
    // behaviour: hello runs; greedy hits its budget on the first update and is stopped; the game carries on
    CHECK(mm.Running().size() == 2);
    for (int i = 0; i < 10; ++i) { mm.Update(0.5f); }
    CHECK(mm.Running().size() == 1 && mm.Running()[0]->id == "hello");
    CHECK(!mm.RuntimeProblems().empty() && mm.RuntimeProblems()[0].find("greedy: used its whole instruction budget") != std::string::npos);
    LoadedMod& hello = *mm.Running()[0];
    CHECK(!hello.log.empty() && hello.log[0] == "hello from a wasm mod");
    std::vector<Value> r;
    CHECK(hello.instance->Call("frames", {}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 10);
    r.clear();
    CHECK(hello.instance->Call("seconds", {}, &r) == Trap::None && r.size() == 1 && r[0].f64() == 5.0);
    // the seeded random is reproducible: a second manager with the same seed gives the same sequence
    r.clear();
    hello.instance->Call("last_random", {}, &r);
    const std::uint32_t firstRun = std::uint32_t(r[0].i32());
    const std::uint64_t fingerprint = mm.Fingerprint();
    mm.Shutdown();
    CHECK(hello.log.size() >= 0); // (hello was destroyed by Shutdown; just make sure nothing crashed)
    ModManager again(cfg);
    again.Scan();
    again.SetEnabled("hello", true);
    again.Apply();
    for (int i = 0; i < 10; ++i) { again.Update(0.5f); }
    r.clear();
    again.Running()[0]->instance->Call("last_random", {}, &r);
    CHECK(std::uint32_t(r[0].i32()) == firstRun);
    CHECK(again.Fingerprint() != fingerprint); // a different set of mods
    // time budget: greedy with unlimited fuel is stopped by the clock
    ModManagerConfig timed = cfg;
    timed.profiles[0].fuelPerCall = 0, timed.profiles[0].millisecondsPerCall = 20;
    ModManager clock(timed);
    clock.Scan();
    clock.SetEnabled("greedy", true);
    clock.Apply();
    const auto t0 = std::chrono::steady_clock::now();
    clock.Update(0.016f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(clock.Running().empty() && ms < 200);
    CHECK(!clock.RuntimeProblems().empty() && clock.RuntimeProblems()[0].find("time budget") != std::string::npos);
    // a gameplay mod may call give_gold
    ModManagerConfig gp = cfg;
    WriteText((mods / "cheater" / "mod.json").string(), R"({"id":"cheater","version":"1.0.0","profile":"gameplay","entry":"mod.wasm"})");
    ModManager gameplay(gp);
    gameplay.Scan();
    gameplay.SetEnabled("cheater", true);
    CHECK(gameplay.Apply().empty() && gold == 1000000);

    { // the engine module: game:// gets the mods' files layered on, mods run each frame, choices are kept
        macro::VirtualFileSystem files;
        fs::create_directories(root / "game" / "mods"), fs::create_directories(root / "user");
        WriteText((root / "game" / "trees.txt").string(), "game");
        WriteText((root / "game" / "only-game.txt").string(), "g");
        fs::create_directories(root / "game" / "mods" / "forest");
        fs::copy(mods / "forest", root / "game" / "mods" / "forest", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        fs::create_directories(root / "game" / "mods" / "tree-lib");
        fs::copy(mods / "tree-lib", root / "game" / "mods" / "tree-lib", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        files.Mount("game", std::make_unique<macro::DirectoryMount>((root / "game").string()));
        files.Mount("user", std::make_unique<macro::DirectoryMount>((root / "user").string(), true));
        WriteText((root / "user" / "mods.json").string(), R"({"enabled":{"forest":true,"tree-lib":true}})");
        macro::ServiceRegistry services;
        macro::SystemScheduler scheduler;
        macro::Logger log;
        macro::World world;
        macro::EngineContext ctx;
        ctx.files = &files, ctx.services = &services, ctx.scheduler = &scheduler, ctx.log = &log, ctx.world = &world;
        ModManagerConfig mc = cfg; // the default folders: game://mods and user://mods
        mc.modFolders.clear();
        auto module = std::make_unique<ModsModule>(mc);
        CHECK(module->Initialize(ctx));
        CHECK(services.Get<macro::IModSystem>() == module->Manager());
        auto text = files.ReadText(macro::Uri("game://trees.txt"));
        CHECK(text && *text == "forest");                                         // the mod's file wins
        text = files.ReadText(macro::Uri("game://only-game.txt"));
        CHECK(text && *text == "g");                                              // the game's still there
        module->Manager()->SetEnabled("forest", false);
        module->Reapply();
        text = files.ReadText(macro::Uri("game://trees.txt"));
        CHECK(text && *text == "lib");
        CHECK(module->SaveChoices() && ReadText((root / "user" / "mods.json").string()).find("\"forest\":false") != std::string::npos);
        scheduler.Run(macro::Phase::Update, world, macro::FrameTime{});
        module->Shutdown(ctx);
        text = files.ReadText(macro::Uri("game://trees.txt"));
        CHECK(text && *text == "game");                                           // game:// as before
    }

    // packing / installing
    std::vector<std::uint8_t> pack;
    CHECK(ModManager::Pack((mods / "hello").string(), pack));
    std::string id, error;
    const fs::path other = root / "installed";
    fs::create_directories(other);
    CHECK(ModManager::Install(pack, other.string(), &id, &error) && id == "hello");
    CHECK(ReadText((other / "hello" / "mod.wasm").string()) == ReadText("tests/mods/hello.wasm"));
    CHECK(ModManager::SignedMessage((other / "hello").string()) == ModManager::SignedMessage((mods / "hello").string()));
    std::string evil = "MACROMOD1\nmod.json\n10\n{\"id\":\"x\"}../escape.txt\n1\nX";
    CHECK(!ModManager::Install(std::span(reinterpret_cast<const std::uint8_t*>(evil.data()), evil.size()), other.string(), &id, &error));
    CHECK(error.find("unsafe path") != std::string::npos && !fs::exists(root / "escape.txt"));
    std::string truncated = "MACROMOD1\nmod.json\n999\n{}";
    CHECK(!ModManager::Install(std::span(reinterpret_cast<const std::uint8_t*>(truncated.data()), truncated.size()), other.string(), &id, &error));
    fs::remove_all(root);
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) { if (std::strcmp(argv[i], "-v") == 0) { g_verbose = true; } }
    const char* filter = std::getenv("MACRO_WASM_TEST");
    const bool apiOnly = filter && std::strcmp(filter, "api") == 0; // MACRO_WASM_TEST=api: no spec files, just the API tests
    const auto pack = LoadPack("tests/data/wasm_spec_2.0.pack");
    if (pack.empty()) { std::printf("tests/data/wasm_spec_2.0.pack missing (run from the repository root)\n"); return 1; }
    int passed = 0, failed = 0, filesFailed = 0;
    const int passes = JitSupported() ? 5 : 3;
    for (int pass = 0; pass < (apiOnly ? 0 : passes); ++pass) {
    g_specOptions.jit = pass >= 3;
    g_specOptions.fuel = pass == 1 || pass == 2 || pass == 4, g_specOptions.canonicalNaN = pass == 2 || pass == 4;
    for (const auto& [name, data] : pack) {
        if (name.size() < 4 || name.compare(name.size() - 4, 4, ".txt") != 0) { continue; }
        if (filter && name.find(filter) == std::string::npos) { continue; }
        SpecFile f;
        f.name = name;
        RunSpec(pack, name, f);
        passed += f.passed, failed += f.failed;
        if (f.failed) { ++filesFailed; std::printf("  %-28s %5d passed %4d FAILED%s\n", name.c_str(), f.passed, f.failed, pass == 1 ? " (fuel)" : pass == 2 ? " (fuel + canonical NaN)" : pass == 3 ? " (jit)" : pass == 4 ? " (jit + fuel + canonical NaN)" : ""); }
    }
    }
    std::printf("spec (passes: interpreter, +fuel, +canonical NaN; jit, jit+fuel+NaN): %d passed, %d failed (%d files with failures)\n", passed, failed, filesFailed);
    g_failures += failed;
    if (!filter || apiOnly) {
        TestBudgets();
        TestHostCalls();
        TestDeterminism();
        TestModHeader();
        TestVersions();
        TestModManager();
        TestInstrumentFuel(pack);
        TestPerformance(false);
        if (JitSupported()) { TestPerformance(true); }
    }
    std::printf(g_failures ? "wasm tests: %d FAILED\n" : "wasm tests: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
