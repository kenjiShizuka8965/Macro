#include "macro/core/Utf8Path.hpp"
#include "macro/runtime/GameModuleHost.hpp"
#if !defined(__wasm__)
#include <filesystem>
#endif
#include "macro/core/Log.hpp"
#include "macro/core/PlatformEvents.hpp"

#if !defined(__wasm__)
#include <atomic>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
namespace fs = std::filesystem;
namespace {
long CurrentProcessId() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(getpid());
#endif
}
} // namespace
#endif

namespace macro {

void GameModuleHost::RemoveOwnedState(EngineContext& ctx) {
    ctx.events->Flush(); // queued events may hold destructors from game code
    ctx.scheduler->RemoveOwner(kGameOwner);
    ctx.events->UnsubscribeOwner(kGameOwner);
    ctx.services->RevokeOwner(kGameOwner);
}

bool GameModuleHost::Load(EngineContext& ctx, const std::string& moduleName) {
    m_moduleName = moduleName;
    bool ok = false;
    if (m_staticApi) {
        m_api = m_staticApi;
        EngineContext gameCtx = ctx.WithOwner(kGameOwner);
        m_layoutHash = m_api->layoutHash;
        ok = m_api->onLoad ? m_api->onLoad(&gameCtx, false) : true;
    } else if (!DynamicLibrary::IsSupported()) {
        ctx.log->Error("Game", "Dynamic game modules are not supported on this platform; link the game statically");
        return false;
    } else {
        m_sourcePath = ctx.files->NativePath(Uri("bin://" + DynamicLibrary::PlatformFileName(moduleName)));
        ok = OpenAndStart(ctx, false);
    }
    // The game names the application: window title, and anything else that shows the app name.
    if (ok && m_api && m_api->name) {
        if (ctx.config) { ctx.config->appName = m_api->name; }
        ctx.events->Publish(AppTitleChangedEvent{m_api->name});
    }
    return ok;
}

#if defined(__wasm__)
bool GameModuleHost::OpenAndStart(EngineContext& ctx, bool) {
    ctx.log->Error("Game", "Dynamic game modules are not available on the Web; use SetStaticApi");
    return false;
}
#else
bool GameModuleHost::OpenAndStart(EngineContext& ctx, bool isReload) {
    std::error_code ec;
    if (!fs::exists(PathFromUtf8(m_sourcePath), ec)) {
        ctx.log->Error("Game", "Game library not found: {}", m_sourcePath);
        return false;
    }
    const fs::path source = PathFromUtf8(m_sourcePath);
    fs::path copy = source;
    {
        // Always load a private copy, so the build system can overwrite the original while we run (hot
        // reload, or a rebuild during a long training run). The name is unique per process and per engine
        // instance: two engines (or two processes) must never overwrite a library another one has mapped.
        static std::atomic<int> s_instances{0};
        const bool firstInProcess = m_instanceId < 0 && s_instances.load() == 0;
        if (m_instanceId < 0) { m_instanceId = s_instances++; }
        const fs::path tempDir = source.parent_path() / ".hotreload";
        fs::create_directories(tempDir, ec);
        if (firstInProcess) {
            // Copies left by processes that were killed (no clean unload). Removing a library another
            // process has loaded is harmless on POSIX (the mapping keeps the file alive) and refused on
            // Windows (the file is locked), so this never breaks a running engine.
            const std::string prefix = Utf8FromPath(source.stem()) + "_";
            for (const auto& entry : fs::directory_iterator(tempDir, ec)) {
                if (Utf8FromPath(entry.path().filename()).starts_with(prefix)) {
                    std::error_code ignored;
                    fs::remove(entry.path(), ignored);
                }
            }
        }
        copy = tempDir / (Utf8FromPath(source.stem()) + "_" + std::to_string(CurrentProcessId()) + "_" + std::to_string(m_instanceId) + "_" +
                          std::to_string(m_reloadCount++) + Utf8FromPath(source.extension()));
        fs::copy_file(source, copy, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            ctx.log->Error("Game", "Could not copy game library: {}", ec.message());
            return false;
        }
    }
    if (!m_library.Open(Utf8FromPath(copy))) {
        ctx.log->Error("Game", "Could not open game library: {}", m_library.LastError());
        return false;
    }
    auto getApi = reinterpret_cast<GetGameApiFn>(m_library.Symbol(kGameEntryPoint));
    const GameModuleApi* api = getApi ? getApi() : nullptr;
    if (!api || api->abiVersion != kGameAbiVersion) {
        ctx.log->Error("Game", "{} is not a compatible MacroEngine game (missing {} or ABI mismatch)", LinkPath(m_sourcePath), kGameEntryPoint);
        m_library.Close();
        return false;
    }
    if (!m_loadedCopy.empty() && m_loadedCopy != Utf8FromPath(copy) && m_loadedCopy != m_sourcePath) { fs::remove(m_loadedCopy, ec); }
    m_loadedCopy = Utf8FromPath(copy);
    m_loadedStamp = static_cast<std::uint64_t>(fs::last_write_time(source, ec).time_since_epoch().count());
    m_api = api;

    bool resume = isReload;
    if (isReload && api->layoutHash != m_layoutHash) {
        ctx.log->Warn("Game", "Component layouts changed - resetting the world instead of resuming");
        ctx.events->Publish(WorldResetEvent{});
        ctx.world->Clear();
        resume = false;
    }
    m_layoutHash = api->layoutHash;
    EngineContext gameCtx = ctx.WithOwner(kGameOwner);
    const bool ok = api->onLoad ? api->onLoad(&gameCtx, resume) : true;
    ctx.log->Info("Game", "{} game module '{}'", isReload ? "Hot-reloaded" : "Loaded", api->name);
    return ok;
}

#endif

void GameModuleHost::Unload(EngineContext& ctx, bool isReload) {
    if (!m_api) { return; }
    EngineContext gameCtx = ctx.WithOwner(kGameOwner);
    if (m_api->onUnload) { m_api->onUnload(&gameCtx, isReload); }
    RemoveOwnedState(ctx);
    m_api = nullptr;
    m_library.Close();
#if !defined(__wasm__)
    // Final unload: delete our private copy (a reload replaces it in OpenAndStart instead).
    if (!isReload && !m_loadedCopy.empty() && m_loadedCopy != m_sourcePath) {
        std::error_code ec;
        fs::remove(m_loadedCopy, ec);
        m_loadedCopy.clear();
    }
#endif
}

#if defined(__wasm__)
bool GameModuleHost::PollHotReload(EngineContext&) { return false; }
#else
bool GameModuleHost::PollHotReload(EngineContext& ctx) {
    if (m_staticApi || m_sourcePath.empty()) { return false; }
    std::error_code ec;
    const auto stamp = static_cast<std::uint64_t>(fs::last_write_time(m_sourcePath, ec).time_since_epoch().count());
    if (ec || stamp == m_loadedStamp) { return false; }
    const auto size = fs::file_size(m_sourcePath, ec);
    if (ec) { return false; }
    // Require the file to be unchanged across two polls, so we never load a half-written library.
    if (stamp != m_pendingStamp || size != m_pendingSize) {
        m_pendingStamp = stamp;
        m_pendingSize = size;
        return false;
    }
    ctx.log->Info("Game", "Change detected in {}, reloading...", m_sourcePath);
    Unload(ctx, true);
    if (!OpenAndStart(ctx, true)) {
        ctx.log->Error("Game", "Hot reload failed; waiting for the next build");
        m_loadedStamp = stamp;
        return false;
    }
    return true;
}

#endif

void GameModuleHost::Reset(EngineContext& ctx, std::uint64_t seed) {
    if (!m_api) { return; }
    EngineContext gameCtx = ctx.WithOwner(kGameOwner);
    if (m_api->onReset) { m_api->onReset(&gameCtx, seed); }
    else if (m_api->onLoad) {
        RemoveOwnedState(ctx);
        m_api->onLoad(&gameCtx, false);
    }
}

} // namespace macro
