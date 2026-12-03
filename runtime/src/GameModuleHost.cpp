#include "macro/runtime/GameModuleHost.hpp"
#include <filesystem>
#include "macro/core/Log.hpp"

namespace fs = std::filesystem;

namespace macro {

void GameModuleHost::RemoveOwnedState(EngineContext& ctx) {
    ctx.events->Flush(); // queued events may hold destructors from game code
    ctx.scheduler->RemoveOwner(kGameOwner);
    ctx.events->UnsubscribeOwner(kGameOwner);
    ctx.services->RevokeOwner(kGameOwner);
}

bool GameModuleHost::Load(EngineContext& ctx, const std::string& moduleName) {
    m_moduleName = moduleName;
    if (m_staticApi) {
        m_api = m_staticApi;
        EngineContext gameCtx = ctx.WithOwner(kGameOwner);
        m_layoutHash = m_api->layoutHash;
        return m_api->onLoad ? m_api->onLoad(&gameCtx, false) : true;
    }
    if (!DynamicLibrary::IsSupported()) {
        ctx.log->Error("Game", "Dynamic game modules are not supported on this platform; link the game statically");
        return false;
    }
    m_sourcePath = ctx.files->NativePath(Uri("bin://" + DynamicLibrary::PlatformFileName(moduleName)));
    return OpenAndStart(ctx, false);
}

bool GameModuleHost::OpenAndStart(EngineContext& ctx, bool isReload) {
    std::error_code ec;
    if (!fs::exists(m_sourcePath, ec)) {
        ctx.log->Error("Game", "Game library not found: {}", m_sourcePath);
        return false;
    }
    // Load a private copy so the build system can overwrite the original while we run.
    const fs::path source(m_sourcePath);
    const fs::path tempDir = source.parent_path() / ".hotreload";
    fs::create_directories(tempDir, ec);
    const fs::path copy = tempDir / (source.stem().string() + "_" + std::to_string(m_reloadCount++) + source.extension().string());
    fs::copy_file(source, copy, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        ctx.log->Error("Game", "Could not copy game library: {}", ec.message());
        return false;
    }
    if (!m_library.Open(copy.string())) {
        ctx.log->Error("Game", "Could not open game library: {}", m_library.LastError());
        return false;
    }
    auto getApi = reinterpret_cast<GetGameApiFn>(m_library.Symbol(kGameEntryPoint));
    const GameModuleApi* api = getApi ? getApi() : nullptr;
    if (!api || api->abiVersion != kGameAbiVersion) {
        ctx.log->Error("Game", "'{}' is not a compatible MacroEngine game (missing {} or ABI mismatch)", m_sourcePath, kGameEntryPoint);
        m_library.Close();
        return false;
    }
    if (!m_loadedCopy.empty() && m_loadedCopy != copy.string()) { fs::remove(m_loadedCopy, ec); }
    m_loadedCopy = copy.string();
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

void GameModuleHost::Unload(EngineContext& ctx, bool isReload) {
    if (!m_api) { return; }
    EngineContext gameCtx = ctx.WithOwner(kGameOwner);
    if (m_api->onUnload) { m_api->onUnload(&gameCtx, isReload); }
    RemoveOwnedState(ctx);
    m_api = nullptr;
    m_library.Close();
}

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
