#pragma once
#include <cstdint>
#include <string>
#include "macro/core/DynamicLibrary.hpp"
#include "macro/core/GameModule.hpp"

namespace macro {

/// Loads the game shared library through the VFS, and hot-reloads it when the file changes:
///   unregister owner's systems/handlers/services -> onUnload -> close -> copy new build to a
///   unique temp name (Windows locks loaded DLLs) -> open -> onLoad(isReload).
/// A changed component layout hash triggers a world reset instead of a resume.
class GameModuleHost {
public:
    static constexpr OwnerId kGameOwner = 1000;

    /// Statically linked game (Web, or monolithic builds).
    void SetStaticApi(const GameModuleApi* api) { m_staticApi = api; }
    bool Load(EngineContext& ctx, const std::string& moduleName);
    void Unload(EngineContext& ctx, bool isReload);
    /// Checks the library's timestamp; reloads when a new, fully written build is present.
    bool PollHotReload(EngineContext& ctx);
    void Reset(EngineContext& ctx, std::uint64_t seed);
    bool IsLoaded() const noexcept { return m_api != nullptr; }
    bool HasStaticApi() const noexcept { return m_staticApi != nullptr; }
    const GameModuleApi* Api() const noexcept { return m_api; }

private:
    bool OpenAndStart(EngineContext& ctx, bool isReload);
    void RemoveOwnedState(EngineContext& ctx);

    const GameModuleApi* m_staticApi = nullptr;
    const GameModuleApi* m_api = nullptr;
    DynamicLibrary m_library;
    std::string m_moduleName;
    std::string m_sourcePath;   ///< native path of the build output
    std::string m_loadedCopy;   ///< temp copy actually loaded
    std::uint64_t m_loadedStamp = 0;
    std::uint64_t m_pendingStamp = 0;
    std::uintmax_t m_pendingSize = 0;
    int m_reloadCount = 0;
    int m_instanceId = -1;      ///< distinguishes engines in one process (hot-reload copy names)
    std::uint64_t m_layoutHash = 0;
};

} // namespace macro
