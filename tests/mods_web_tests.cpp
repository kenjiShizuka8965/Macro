// Mods in the browser's own WebAssembly engine (wasm::CompileOptions::browser), run by tools/web/mods_web_tests.html
// through macro_web.js's bridge: exports and imports cross, host functions see the mod's memory, fuel stops an
// endless loop, and a host error stops a call. The page hands in tests/mods/hello.wasm and greedy.wasm.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "macro/core/mods/ModApi.hpp"
#include "macro/core/mods/ModManager.hpp"
#include "macro/core/mods/Wasm.hpp"

using namespace macro;
using namespace macro::wasm;
using macro::mods::ModApi;
using macro::mods::ModProfile;
using macro::mods::AddCoreApi;

namespace {
int g_failures = 0;
#define CHECK(c) do { if (!(c)) { ++g_failures; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

std::vector<std::uint8_t> LoopModule() { // (i32 n) -> i32: counts n down in a loop; also "bad": unreachable
    return {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7f, 0x03, 0x03, 0x02, 0x00, 0x00, 0x07, 0x0e, 0x02, 0x04, 0x6c, 0x6f, 0x6f, 0x70, 0x00, 0x00, 0x03, 0x62, 0x61, 0x64, 0x00, 0x01, 0x0a, 0x19, 0x02, 0x13, 0x00, 0x03, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6b, 0x22, 0x00, 0x41, 0x00, 0x4a, 0x0d, 0x00, 0x0b, 0x20, 0x00, 0x0b, 0x03, 0x00, 0x00, 0x0b};
}
} // namespace

extern "C" {
__attribute__((export_name("macro_web_alloc"))) void* macro_web_alloc(int size) { return size > 0 ? std::malloc(std::size_t(size)) : nullptr; }
__attribute__((export_name("macro_web_free"))) void macro_web_free(void* p) { std::free(p); }

__attribute__((export_name("run_tests"))) int run_tests(const std::uint8_t* hello, int helloSize, const std::uint8_t* greedy, int greedySize) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("browser engine bridge: %s\n", BrowserEngineAvailable() ? "available" : "MISSING");
    CHECK(BrowserEngineAvailable());
    CompileOptions browser;
    browser.browser = true, browser.fuel = true;
    { // a module with no imports: calls, results, fuel, traps
        const std::vector<std::uint8_t> bytes = LoopModule();
        std::string error;
        auto module = Decode(bytes, browser, &error);
        auto inst = module ? Instance::Instantiate(module, {}, {}, &error) : nullptr;
        if (!inst) { std::printf("loop module: %s\n", error.c_str()); }
        CHECK(inst && inst->IsExternal());
        if (inst) {
            std::vector<Value> r;
            inst->SetFuel(100000);
            CHECK(inst->Call("loop", std::vector<Value>{Value::I32(10)}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 0);
            CHECK(inst->Fuel() < 100000 && inst->Fuel() > 99000);
            inst->SetFuel(1000);
            CHECK(inst->Call("loop", std::vector<Value>{Value::I32(100000000)}, &r) == Trap::OutOfFuel);
            inst->SetFuel(1000);
            CHECK(inst->Call("bad", std::vector<Value>{Value::I32(0)}, &r) == Trap::Unreachable);
            std::printf("loop module: calls, fuel and traps through the page's engine\n");
        }
        // speed: the same countdown in the page's engine and in our interpreter (both metered)
        for (const bool page : {true, false}) {
            CompileOptions o = browser;
            o.browser = page;
            auto m = Decode(bytes, o, &error);
            auto in = m ? Instance::Instantiate(m, {}, {}, &error) : nullptr;
            if (!in) { continue; }
            in->SetFuel(INT64_MAX / 2);
            const std::int64_t t0 = Instance::NowNs();
            std::vector<Value> r;
            in->Call("loop", std::vector<Value>{Value::I32(20'000'000)}, &r);
            const double ns = double(Instance::NowNs() - t0) / 20e6;
            std::printf("countdown, %s: %.2f ns per iteration\n", page ? "page's engine" : "our interpreter", ns);
        }
    }
    ModApi api;
    AddCoreApi(api);
    ModProfile cosmetic{"cosmetic", {"cosmetic"}};
    cosmetic.fuelPerCall = 2'000'000;
    { // hello: the core API (log reads the mod's memory through the bridge), frames, seconds, a seeded random
        std::string error;
        auto module = Decode(std::span<const std::uint8_t>(hello, std::size_t(helloSize)), browser, &error);
        Imports imports;
        api.AddImports(imports, cosmetic);
        auto inst = module ? Instance::Instantiate(module, imports, {}, &error) : nullptr;
        if (!inst) { std::printf("hello: %s\n", error.c_str()); }
        CHECK(inst && inst->IsExternal());
        if (inst) {
            mods::LoadedMod mod;
            mod.id = "hello", mod.profile = &cosmetic, mod.rng = 12345;
            inst->userData = &mod;
            inst->SetFuel(2'000'000);
            CHECK(inst->Call("mod_init", {}, nullptr) == Trap::None);
            for (int i = 0; i < 10; ++i) {
                mod.simTime += 0.5, ++mod.frame;
                inst->SetFuel(2'000'000);
                CHECK(inst->Call("mod_update", std::vector<Value>{Value::F32(0.5f)}, nullptr) == Trap::None);
            }
            CHECK(!mod.log.empty() && mod.log[0] == "hello from a wasm mod");
            std::vector<Value> r;
            CHECK(inst->Call("frames", {}, &r) == Trap::None && r.size() == 1 && r[0].i32() == 10);
            r.clear();
            CHECK(inst->Call("seconds", {}, &r) == Trap::None && r.size() == 1 && r[0].f64() == 5.0);
            std::printf("hello: %zu log line(s), first \"%s\"\n", mod.log.size(), mod.log.empty() ? "" : mod.log[0].c_str());
        }
    }
    { // greedy: an endless mod_update stopped by fuel (the browser cannot interrupt it any other way)
        std::string error;
        auto module = Decode(std::span<const std::uint8_t>(greedy, std::size_t(greedySize)), browser, &error);
        Imports imports;
        api.AddImports(imports, cosmetic);
        auto inst = module ? Instance::Instantiate(module, imports, {}, &error) : nullptr;
        CHECK(inst && inst->IsExternal());
        if (inst) {
            inst->SetFuel(2'000'000);
            CHECK(inst->Call("mod_update", std::vector<Value>{Value::F32(0.016f)}, nullptr) == Trap::OutOfFuel);
            std::printf("greedy: stopped by fuel\n");
        }
    }
    std::printf(g_failures ? "mods web tests: %d FAILED\n" : "mods web tests: all passed\n", g_failures);
    return g_failures;
}
}
