#pragma once
// The host API mods call (a C ABI over WebAssembly imports) and the profiles a game hands out.
//
//   ModApi      - the functions a game / the engine offers mods. Each has a capability ("core", "cosmetic",
//                 "gameplay", "net"...). Add() takes a typed C++ callable; the wasm signature and the C prototype for
//                 the generated header come from its parameter types:
//                     api.Add("log", "core", "Writes a line to the game log.", {"text", "length"},
//                             [](ModContext& c, WasmPtr<const char> text, std::int32_t length) { ... });
//   ModProfile  - what a game lets a class of mods do: the capabilities whose functions exist for it (a function
//                 outside the profile is simply not importable, so such a mod fails to link at load time, never at a
//                 call), plus its budgets (fuel / time per call, memory) and whether it must be deterministic.
//   CHeader()   - writes the C bindings for a profile (also usable from C++, Zig via @cImport, Rust via bindgen).
//   ModContext  - what a host function sees: the calling mod, bounds-checked access to its memory, and Fail().
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include "macro/wasm/Wasm.hpp"

namespace macro::mods {

/// A pointer into a mod's memory (a 32-bit offset). Read through ModContext, which checks bounds.
template <typename T> struct WasmPtr {
    std::uint32_t address = 0;
};

struct LoadedMod; // ModManager's record of a running mod

struct ModContext {
    wasm::Instance& instance;
    LoadedMod* mod = nullptr;      ///< null when the API is used outside ModManager (tests, tools)
    bool failed = false;

    /// The bytes [address, address + size) of the mod's memory, or an empty span (and Fail) if out of range.
    std::span<std::uint8_t> Bytes(std::uint32_t address, std::uint32_t size);
    /// UTF-8 text of `length` bytes; nullopt (and Fail) if out of range or not valid UTF-8.
    std::optional<std::string_view> Text(WasmPtr<const char> text, std::int32_t length);
    template <typename T> bool Read(WasmPtr<T> p, std::remove_const_t<T>& out) {
        const std::span<std::uint8_t> b = Bytes(p.address, sizeof(T));
        if (b.empty()) { return false; }
        std::memcpy(&out, b.data(), sizeof(T));
        return true;
    }
    template <typename T> bool Write(WasmPtr<T> p, const T& value) {
        const std::span<std::uint8_t> b = Bytes(p.address, sizeof(T));
        if (b.empty()) { return false; }
        std::memcpy(b.data(), &value, sizeof(T));
        return true;
    }
    /// Stops the mod's current call with a host error (the mod is reported, the game carries on).
    void Fail(std::string message);
};

struct ModProfile {
    std::string name;                       ///< "cosmetic", "gameplay"... (mods name the profile they target)
    std::vector<std::string> capabilities;  ///< always granted with this profile
    std::vector<std::string> optional;      ///< granted only if the mod asks and the player agrees ("net", "files")
    std::int64_t fuelPerCall = 50'000'000;  ///< wasm instructions (roughly) per entry call; 0 = unlimited
    double millisecondsPerCall = 4.0;       ///< wall-clock cap per entry call (watchdog); 0 = none
    std::uint32_t maxMemoryPages = 1024;    ///< 64 KiB pages (1024 = 64 MiB)
    bool deterministic = false;             ///< canonical NaNs, sim clock / seeded random only (rollback, replays)
    /// Parts of the C++ SDK (macro_mod.hpp) the generated header enables: "vec", "noise", "color" (scalar maths is
    /// always in). Empty = all. They are compiled into the mod (no host calls), so this shapes the SDK, not security.
    std::vector<std::string> sdkParts;
    bool Allows(std::string_view capability, const std::vector<std::string>& granted = {}) const;
};

class ModApi {
public:
    explicit ModApi(std::string module = "macro") : m_module(std::move(module)) {}

    /// Registers a host function. `fn` is any callable `R(ModContext&, Args...)` where Args / R are
    /// int32_t, uint32_t, bool, int64_t, uint64_t, float, double or WasmPtr<T> (R may also be void).
    template <typename F>
    void Add(std::string name, std::string capability, std::string doc, std::vector<std::string> paramNames, F&& fn) {
        AddTyped(std::move(name), std::move(capability), std::move(doc), std::move(paramNames), std::function(std::forward<F>(fn)));
    }

    struct Function {
        std::string name, capability, doc;
        wasm::FuncType type;
        std::string cReturn;
        std::vector<std::string> cParams;   ///< "const char* text"
        std::function<wasm::Trap(ModContext&, std::uint64_t*)> call;
    };
    const std::vector<Function>& Functions() const { return m_functions; }
    const std::string& ModuleName() const { return m_module; }

    /// The functions a mod with `profile` (and the extra `granted` capabilities) may import.
    void AddImports(wasm::Imports& imports, const ModProfile& profile, const std::vector<std::string>& granted = {}) const;
    /// C header for mods built against `profile` (null: every function), grouped by capability.
    std::string CHeader(const ModProfile* profile = nullptr, std::string_view guard = "MACRO_MOD_H") const;

private:
    template <typename T> struct Arg;
    template <typename R, typename... A>
    void AddTyped(std::string name, std::string capability, std::string doc, std::vector<std::string> paramNames,
                  std::function<R(ModContext&, A...)> fn);

    std::string m_module;
    std::vector<Function> m_functions;
};

// --- typed binding --------------------------------------------------------------------------------------------
template <> struct ModApi::Arg<std::int32_t> { static constexpr auto type = wasm::ValType::I32; static std::int32_t From(std::uint64_t s) { return std::int32_t(std::uint32_t(s)); } static std::uint64_t To(std::int32_t v) { return std::uint32_t(v); } static const char* C() { return "int32_t"; } };
template <> struct ModApi::Arg<std::uint32_t> { static constexpr auto type = wasm::ValType::I32; static std::uint32_t From(std::uint64_t s) { return std::uint32_t(s); } static std::uint64_t To(std::uint32_t v) { return v; } static const char* C() { return "uint32_t"; } };
template <> struct ModApi::Arg<bool> { static constexpr auto type = wasm::ValType::I32; static bool From(std::uint64_t s) { return std::uint32_t(s) != 0; } static std::uint64_t To(bool v) { return v ? 1 : 0; } static const char* C() { return "bool"; } };
template <> struct ModApi::Arg<std::int64_t> { static constexpr auto type = wasm::ValType::I64; static std::int64_t From(std::uint64_t s) { return std::int64_t(s); } static std::uint64_t To(std::int64_t v) { return std::uint64_t(v); } static const char* C() { return "int64_t"; } };
template <> struct ModApi::Arg<std::uint64_t> { static constexpr auto type = wasm::ValType::I64; static std::uint64_t From(std::uint64_t s) { return s; } static std::uint64_t To(std::uint64_t v) { return v; } static const char* C() { return "uint64_t"; } };
template <> struct ModApi::Arg<float> { static constexpr auto type = wasm::ValType::F32; static float From(std::uint64_t s) { return wasm::Value{wasm::ValType::F32, s}.f32(); } static std::uint64_t To(float v) { return wasm::Value::F32(v).bits; } static const char* C() { return "float"; } };
template <> struct ModApi::Arg<double> { static constexpr auto type = wasm::ValType::F64; static double From(std::uint64_t s) { return wasm::Value{wasm::ValType::F64, s}.f64(); } static std::uint64_t To(double v) { return wasm::Value::F64(v).bits; } static const char* C() { return "double"; } };

namespace detail {
template <typename T> struct CPointee { static const char* Name() { return "void"; } };
template <> struct CPointee<char> { static const char* Name() { return "char"; } };
template <> struct CPointee<std::uint8_t> { static const char* Name() { return "uint8_t"; } };
template <> struct CPointee<std::int32_t> { static const char* Name() { return "int32_t"; } };
template <> struct CPointee<std::uint32_t> { static const char* Name() { return "uint32_t"; } };
template <> struct CPointee<float> { static const char* Name() { return "float"; } };
template <> struct CPointee<double> { static const char* Name() { return "double"; } };
} // namespace detail

template <typename T> struct ModApi::Arg<WasmPtr<T>> {
    static constexpr auto type = wasm::ValType::I32;
    static WasmPtr<T> From(std::uint64_t s) { return {std::uint32_t(s)}; }
    static std::uint64_t To(WasmPtr<T> v) { return v.address; }
    static std::string C() { return std::string(std::is_const_v<T> ? "const " : "") + detail::CPointee<std::remove_const_t<T>>::Name() + "*"; }
};

template <typename R, typename... A>
void ModApi::AddTyped(std::string name, std::string capability, std::string doc, std::vector<std::string> paramNames,
                      std::function<R(ModContext&, A...)> fn) {
    Function f;
    f.name = std::move(name), f.capability = std::move(capability), f.doc = std::move(doc);
    f.type.params = {Arg<A>::type...};
    if constexpr (!std::is_void_v<R>) { f.type.results = {Arg<R>::type}; f.cReturn = Arg<R>::C(); }
    else { f.cReturn = "void"; }
    std::size_t i = 0;
    ((f.cParams.push_back(std::string(Arg<A>::C()) + " " + (i < paramNames.size() ? paramNames[i] : "a" + std::to_string(i))), ++i), ...);
    f.call = [fn = std::move(fn)](ModContext& ctx, std::uint64_t* slots) -> wasm::Trap {
        return [&]<std::size_t... I>(std::index_sequence<I...>) -> wasm::Trap {
            if constexpr (std::is_void_v<R>) { fn(ctx, Arg<A>::From(slots[I])...); }
            else { const R r = fn(ctx, Arg<A>::From(slots[I])...); slots[0] = Arg<R>::To(r); }
            return ctx.failed ? wasm::Trap::HostError : wasm::Trap::None;
        }(std::index_sequence_for<A...>{});
    };
    m_functions.push_back(std::move(f));
}

/// The engine's own functions, available to every profile ("core"): log, the simulation clock and frame, a
/// per-mod seeded random (deterministic), and the mod's own id. Games add theirs on top.
void AddCoreApi(ModApi& api);

} // namespace macro::mods
