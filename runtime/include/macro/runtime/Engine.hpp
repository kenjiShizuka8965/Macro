#pragma once
// The engine runtime: owns the core services, the module list and the main loop.
// It depends only on core; concrete modules are injected by the host application (composition root).
#include "macro/core/UiEmbeds.hpp"
#include <memory>
#include "macro/core/Localisation.hpp"
#include "macro/core/Profiler.hpp"
#include "macro/core/Replay.hpp"
#include "macro/core/Tas.hpp"
#include "macro/core/Settings.hpp"
#include <vector>
#include "macro/core/DebugDraw.hpp"
#include "macro/core/Subtitles.hpp"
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
    /// Replaces the job system chosen from EngineConfig::workerThreads (e.g. Web Workers). Call before
    /// Initialize().
    void SetJobSystem(std::unique_ptr<IJobSystem> jobs);
    bool Initialize();
    void Shutdown();
    void WriteBenchReport(); ///< --bench FILE (EngineConfig::benchFile)

    /// Runs until quit (uses emscripten_set_main_loop on Web).
    void Run();
    /// One real-time frame: input, N fixed steps from the accumulator, update, late update, render.
    bool RunFrame();
    /// Same, with the frame's timestamp supplied by the host (seconds, monotonic) - e.g. the browser's
    /// requestAnimationFrame time, which is aligned to the display and free of script-scheduling jitter.
    bool RunFrame(double nowSeconds);
    /// One deterministic frame of exactly one fixed step (headless / RL / tests). Returns false on quit.
    bool StepFixed();
    /// Clears the world and asks the game to rebuild it with `seed`.
    void Reset(std::uint64_t seed);
    void RequestQuit() noexcept { m_quit = true; }
    /// For main()'s return: 0, or 1 when a TAS script's checks failed (or it could not run).
    int ExitCode() const noexcept { return m_exitCode; }

    EngineContext& Context() noexcept { return m_ctx; }
    GameModuleHost& Game() noexcept { return m_game; }
    const FrameTime& Time() const noexcept { return m_time; }

private:
    void RunFixedStep();
    void RunVariablePhases(float dt);
    void RegisterBuiltInSystems();
    void PublishThreadInfo(); ///< "threads" in profiler recordings
    void DefineEngineSettings(); ///< built-in settings, applied to m_config before the modules start
    void LoadLocalisation();
    void CheckBudgets();     ///< game://locale + the language setting
    double NowSeconds() const;

    EngineConfig m_config;
    std::unique_ptr<IJobSystem> m_jobs; ///< declared early: destroyed after every module that uses it
    std::unique_ptr<ThreadBudgets> m_threadBudgets; ///< per-consumer views of m_jobs
    struct CalibratorHolder; std::unique_ptr<CalibratorHolder> m_calibrator;
    Logger m_logger;
    World m_world;
    EventBus m_events;
    Settings m_settings;
    Replay m_replay;
    std::shared_ptr<TasPlayer> m_tas; ///< --tas (shared: the logger's sink holds it too)
    double m_tasQuitAt = -1.0;        ///< real time to quit at, once the script ended (screenshots finish first)
    long long m_screenshotFrame = 0;  ///< the frame --screenshot-at asked on (diagnosis when the file never appears)
    double m_screenshotQuitAt = -1.0; ///< real time to quit at, after --screenshot-at's save is done
    int m_exitCode = 0;
    Localisation m_localisation;
    std::uint64_t m_seed = 0;
    bool m_focused = true; ///< window focus (background frame-rate limit)
    double m_processMB = 0; ///< resource monitor sample
    std::vector<std::string> m_overBudget; ///< budgets broken at the last check
    SystemScheduler m_scheduler;
    ServiceRegistry m_services;
    VirtualFileSystem m_files;
    std::unique_ptr<AssetManager> m_assets;
    DataChannels m_channels;
    Random m_random;
    FrameTime m_time;
    FrameProfiler m_profiler;
    DebugDraw m_debugDraw;
    Subtitles m_subtitles;
    EmbedRegistry m_embeds;
    EngineContext m_ctx;
    std::function<void()> m_pump;
    bool m_pumping = false;
    std::vector<std::unique_ptr<IModule>> m_modules;
    std::vector<OwnerId> m_moduleOwners;
    std::vector<std::string> m_moduleBegin, m_moduleEnd; ///< profiler labels ("begin: Platform")
    struct PowerHolder; std::unique_ptr<PowerHolder> m_powerHolder;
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
