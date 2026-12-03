#pragma once
// Binary contract between the engine host and a game shared library (.dll/.so/.dylib).
//
// A game exports exactly one C symbol, `MacroGetGameApi`, returning a GameModuleApi table. The
// game library links only against macro_core (header-heavy, no backends) and reaches every other
// subsystem through the EngineContext it is given, so it never needs the engine binary at build time.
//
// Hot-reload rules (enforced by design):
//  1. All game state lives in ECS components/resources (trivially copyable, engine-owned memory).
//  2. Systems, event handlers and services registered with ctx.owner are removed before unload.
//  3. If `layoutHash` changes between builds, component layouts differ -> the host resets the world
//     and calls OnLoad(isReload = false) instead of resuming.
#include <cstdint>
#include "macro/core/Module.hpp"

#if defined(_WIN32)
#define MACRO_EXPORT extern "C" __declspec(dllexport)
#else
#define MACRO_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace macro {

inline constexpr std::uint32_t kGameAbiVersion = 1;

struct GameModuleApi {
    std::uint32_t abiVersion = kGameAbiVersion;
    const char* name = "game";
    std::uint64_t layoutHash = 0;
    /// Register systems, handlers, loaders; when isReload == false also build the initial world.
    bool (*onLoad)(EngineContext* ctx, bool isReload) = nullptr;
    /// Release anything not owned by the world. Called before the library is unloaded.
    void (*onUnload)(EngineContext* ctx, bool isReload) = nullptr;
    /// Optional: reset the world for a new episode/race with the given seed (used by the RL API).
    void (*onReset)(EngineContext* ctx, std::uint64_t seed) = nullptr;
};

using GetGameApiFn = const GameModuleApi* (*)();
inline constexpr const char* kGameEntryPoint = "MacroGetGameApi";

} // namespace macro

/// Use once in the game library:  MACRO_GAME_ENTRY(kMyGameApi)
#define MACRO_GAME_ENTRY(apiObject) \
    MACRO_EXPORT const macro::GameModuleApi* MacroGetGameApi() { return &(apiObject); }
