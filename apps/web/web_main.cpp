// MacroEngine Web host (WebAssembly, no Emscripten) - the browser's composition root.
//
// Built together with a game's sources into one .wasm (games are linked statically on the Web; there is
// no dlopen). apps/web/macro_web.js instantiates the module, fetches assets into the memory file system
// through macro_web_add_file(), calls macro_web_init() and then macro_web_frame() from
// requestAnimationFrame.
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include "macro/audio/AudioModule.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/physics/PhysicsModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/Engine.hpp"

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))
#define MACRO_WASM_IMPORT(name) __attribute__((import_module("macro"), import_name(#name)))

// Implemented in macro_web.js. `removed` = delete the key instead of storing the bytes.
extern "C" MACRO_WASM_IMPORT(storage_put) void macro_web_storage_put(const char* key, int keyLength, const void* data, int size, int removed);
extern "C" MACRO_WASM_IMPORT(download) void macro_web_download(const char* name, int nameLength, const void* data, int size);

extern "C" const macro::GameModuleApi* MacroGetGameApi(); // provided by the statically linked game
/// Optional, also from the game: adds its own engine modules (the UI, a networking app's module) after the standard
/// ones. Weak: games without it link as before.
extern "C" __attribute__((weak)) void MacroWebAddModules(macro::Engine& engine);

namespace {
std::unique_ptr<macro::Engine> g_engine;
macro::MemoryMount* g_gameFiles = nullptr;
macro::MemoryMount* g_engineFiles = nullptr; ///< engine:// (fonts, controller models): preloaded files under "engine/"
std::map<std::string, macro::MemoryMount*, std::less<>> g_persistent; ///< save://, config://, ... by scheme
macro::EngineConfig g_config;

void EnsureEngine() {
    if (g_engine) { return; }
    g_config.appName = "MacroEngine (Web)";
    g_config.gameModule = "web-static";
    g_config.hotReload = false;
    g_config.canQuit = false; // a page cannot close its own tab: Esc pauses instead
    g_engine = std::make_unique<macro::Engine>(g_config);
    auto files = std::make_unique<macro::MemoryMount>();
    g_gameFiles = files.get();
    macro::VirtualFileSystem& vfs = *g_engine->Context().files;
    vfs.Mount("game", std::move(files));
    auto engineFiles = std::make_unique<macro::MemoryMount>();
    g_engineFiles = engineFiles.get();
    vfs.Mount("engine", std::move(engineFiles));
    vfs.Mount("bin", std::make_unique<macro::MemoryMount>());
    // Internal per-user files: memory mirrors persisted to IndexedDB by the page (localStorage as a fallback).
    // Reads stay synchronous; each write or removal is also queued to the browser's storage.
    for (const char* scheme : {"user", "save", "config", "cache", "logs", "mods"}) {
        auto mount = std::make_unique<macro::MemoryMount>(macro::FileVisibility::Internal,
            [scheme](std::string_view path, const std::byte* data, std::size_t size, bool removed) {
                const std::string key = std::string(scheme) + "://" + std::string(path);
                macro_web_storage_put(key.c_str(), static_cast<int>(key.size()), data, static_cast<int>(size), removed ? 1 : 0);
            });
        g_persistent[scheme] = mount.get();
        vfs.Mount(scheme, std::move(mount));
    }
    // Public files become downloads (and stay readable in memory for the rest of the session).
    for (const char* scheme : {"screenshots", "exports"}) {
        vfs.Mount(scheme, std::make_unique<macro::MemoryMount>(macro::FileVisibility::Public,
            [](std::string_view path, const std::byte* data, std::size_t size, bool removed) {
                if (removed) { return; }
                const std::string name(path.substr(path.find_last_of('/') + 1));
                macro_web_download(name.c_str(), static_cast<int>(name.size()), data, static_cast<int>(size));
            }));
    }
}
} // namespace

// The page and the module share one address space; sizes from JS are validated before use.
MACRO_WASM_EXPORT(macro_web_alloc) void* macro_web_alloc(int size) { return size > 0 ? std::malloc(static_cast<std::size_t>(size)) : nullptr; }
MACRO_WASM_EXPORT(macro_web_free) void macro_web_free(void* p) { std::free(p); }

/// Adds a file (relative path inside the game's asset folder) to game:// before initialisation.
MACRO_WASM_EXPORT(macro_web_add_file) void macro_web_add_file(const char* path, int pathLength, const void* data, int size) {
    if (!path || pathLength <= 0 || size < 0 || (size > 0 && !data)) { return; }
    EnsureEngine();
    // Same normalisation as every URI: no "..", no drive letters.
    if (const auto normalized = macro::Uri::NormalizePath(std::string_view(path, static_cast<std::size_t>(pathLength)))) {
        // "engine/..." -> engine:// (the engine's own assets, e.g. the UI font); everything else is the game's
        if (normalized->starts_with("engine/") && g_engineFiles) { g_engineFiles->Write(normalized->substr(7), data, static_cast<std::size_t>(size)); }
        else { g_gameFiles->Write(*normalized, data, static_cast<std::size_t>(size)); }
    }
}

/// Restores a file from browser storage ("save://slot1.sav") before initialisation, without writing it back.
MACRO_WASM_EXPORT(macro_web_restore_file) void macro_web_restore_file(const char* uri, int uriLength, const void* data, int size) {
    if (!uri || uriLength <= 0 || size < 0 || (size > 0 && !data)) { return; }
    EnsureEngine();
    const macro::Uri u(std::string_view(uri, static_cast<std::size_t>(uriLength)));
    auto it = g_persistent.find(u.Scheme());
    if (!u.IsValid() || it == g_persistent.end()) { return; }
    it->second->Restore(u.Path(), std::span<const std::byte>(static_cast<const std::byte*>(data), static_cast<std::size_t>(size)));
}

/// Writes a named float channel (e.g. the game's "game.config") - lets the page pass settings from the URL.
MACRO_WASM_EXPORT(macro_web_write_channel) void macro_web_write_channel(const char* name, int nameLength, const float* values, int count) {
    if (!name || nameLength <= 0 || count < 0 || count > 4096 || (count > 0 && !values)) { return; }
    EnsureEngine();
    auto data = g_engine->Context().channels->Define(std::string_view(name, static_cast<std::size_t>(nameLength)), static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) { data[static_cast<std::size_t>(i)] = values[i]; }
}

/// webgpu: 1 when the page gave the canvas a WebGPU context (draw with gfx), 0 for WebGL2.
MACRO_WASM_EXPORT(macro_web_init) int macro_web_init(int width, int height, double seed, int webgpu) {
    static bool s_initialised = false;
    if (s_initialised) { return 1; } // modules must only be added once
    s_initialised = true;
    EnsureEngine();
    macro::Engine& engine = *g_engine;
    // The engine keeps its own copy of the config: change that one, not g_config.
    engine.Context().config->windowWidth = width > 0 ? width : 1280;
    engine.Context().config->windowHeight = height > 0 ? height : 720;
    engine.Context().config->renderer = webgpu ? "gfx" : "gl";
    // (as --renderer does: Initialize derives the renderer from the settings, which would put back their default)
    engine.Context().config->settingOverrides.emplace_back("render.renderer", webgpu ? "gfx" : "OpenGL");
    engine.Context().config->seed = seed >= 1.0 && seed < 1.8e19 ? static_cast<std::uint64_t>(seed) : 1u;
    engine.AddModule(std::make_unique<macro::PlatformModule>(macro::CreateDefaultWindow()));
    engine.AddModule(std::make_unique<macro::InputModule>(macro::CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<macro::PhysicsModule>(macro::CreateDefaultPhysicsWorld()));
    engine.AddModule(std::make_unique<macro::AudioModule>(macro::CreateDefaultAudioDevice()));
    engine.AddModule(std::make_unique<macro::MediaModule>());
    engine.AddModule(std::make_unique<macro::RenderModule>());
    if (MacroWebAddModules) { MacroWebAddModules(engine); }
    engine.Game().SetStaticApi(MacroGetGameApi());
    return engine.Initialize() ? 1 : 0;
}

/// One browser animation frame. Returns 0 once the game asked to quit.
// `timestampMs` is the requestAnimationFrame timestamp (performance.now() timebase, vsync-aligned).
MACRO_WASM_EXPORT(macro_web_frame) int macro_web_frame(double timestampMs) {
    return g_engine && g_engine->RunFrame(timestampMs / 1000.0) ? 1 : 0;
}
