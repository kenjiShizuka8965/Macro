#pragma once
// Engine module contract and the context object handed to modules and to the game.
//
// Every subsystem (platform, render, audio, physics, input, ...) is an IModule. Modules receive
// only core services through EngineContext; they publish their own public interface through the
// ServiceRegistry and talk to other modules exclusively via events and components. The host
// application (composition root) decides which modules exist - a headless RL simulation simply
// does not create platform/render/audio.
#include <cstdint>
#include <string>
#include <string_view>
#include "macro/core/Assets.hpp"
#include "macro/core/DataChannels.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Random.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"

namespace macro {

struct EngineConfig {
    std::string appName = "MacroEngine";
    int windowWidth = 1280;
    int windowHeight = 720;
    bool vsync = true;
    bool headless = false;
    float fixedHz = 120.0f;
    int maxFixedStepsPerFrame = 8;   ///< spiral-of-death guard
    float timeScale = 1.0f;
    std::uint64_t seed = 0;          ///< master seed for Random (0 = time based)
    std::string gameModule;          ///< name of the game library to load ("turbo_racers")
    std::string gameDirectory = "."; ///< folder mounted as game://
    bool hotReload = true;
};

/// Published (immediately) right before the engine clears the World for a reset / new episode, so
/// modules can release backend objects referenced by components (e.g. physics bodies).
struct WorldResetEvent {};

/// Everything a module or game may touch. All members are core types; no module types appear here.
struct EngineContext {
    EngineConfig* config = nullptr;
    World* world = nullptr;
    EventBus* events = nullptr;
    SystemScheduler* scheduler = nullptr;
    ServiceRegistry* services = nullptr;
    VirtualFileSystem* files = nullptr;
    AssetManager* assets = nullptr;
    DataChannels* channels = nullptr;
    Logger* log = nullptr;
    Random* random = nullptr;
    const FrameTime* time = nullptr;
    OwnerId owner = kEngineOwner; ///< identity to use when registering systems/handlers

    /// Same context with a different owner id (each module / game gets its own).
    EngineContext WithOwner(OwnerId newOwner) const noexcept { EngineContext c = *this; c.owner = newOwner; return c; }
};

class IModule {
public:
    virtual ~IModule() = default;
    virtual std::string_view Name() const = 0;
    /// Create backend resources, register loaders/systems/services. Return false to abort start-up.
    virtual bool Initialize(EngineContext& ctx) = 0;
    virtual void Shutdown(EngineContext& ctx) = 0;
    /// Called at the very start of a frame (e.g. platform pumps OS events here).
    virtual void BeginFrame(EngineContext& ctx) { (void)ctx; }
    /// Called at the very end of a frame (e.g. platform presents the back buffer).
    virtual void EndFrame(EngineContext& ctx) { (void)ctx; }
};

} // namespace macro
