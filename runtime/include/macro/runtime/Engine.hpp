#pragma once
// The engine runtime: owns the core services, the module list and the main loop.
// It depends only on core; concrete modules are injected by the host application (composition root).
#include <memory>
#include <vector>
#include "macro/core/Module.hpp"
#include "macro/runtime/GameModuleHost.hpp"

namespace macro {

class Engine {
public:
    explicit Engine(EngineConfig config);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /// Modules initialise in insertion order and shut down in reverse.
    void AddModule(std::unique_ptr<IModule> module);
    bool Initialize();
    void Shutdown();

    /// Runs until quit (uses emscripten_set_main_loop on Web).
    void Run();
    /// One real-time frame: input, N fixed steps from the accumulator, update, late update, render.
    bool RunFrame();
    /// One deterministic frame of exactly one fixed step (headless / RL / tests). Returns false on quit.
    bool StepFixed();
    /// Clears the world and asks the game to rebuild it with `seed`.
    void Reset(std::uint64_t seed);
    void RequestQuit() noexcept { m_quit = true; }

    EngineContext& Context() noexcept { return m_ctx; }
    GameModuleHost& Game() noexcept { return m_game; }
    const FrameTime& Time() const noexcept { return m_time; }

private:
    void RunFixedStep();
    void RunVariablePhases(float dt);
    void RegisterBuiltInSystems();
    double NowSeconds() const;

    EngineConfig m_config;
    Logger m_logger;
    World m_world;
    EventBus m_events;
    SystemScheduler m_scheduler;
    ServiceRegistry m_services;
    VirtualFileSystem m_files;
    std::unique_ptr<AssetManager> m_assets;
    DataChannels m_channels;
    Random m_random;
    FrameTime m_time;
    EngineContext m_ctx;
    std::vector<std::unique_ptr<IModule>> m_modules;
    std::vector<OwnerId> m_moduleOwners;
    GameModuleHost m_game;
    double m_accumulator = 0.0;
    double m_lastTime = 0.0;
    double m_hotReloadTimer = 0.0;
    bool m_quit = false;
    bool m_initialized = false;
};

/// Built-in: resolves Parent/Transform into WorldTransform (also keeps previous pose for interpolation).
void UpdateWorldTransforms(World& world, bool storePrevious);

} // namespace macro
