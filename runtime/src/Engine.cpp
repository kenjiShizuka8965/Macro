#include "macro/runtime/Engine.hpp"
#include <chrono>
#include <thread>
#include "macro/core/Components.hpp"
#include "macro/core/PlatformEvents.hpp"
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace macro {

Engine::Engine(EngineConfig config) : m_config(std::move(config)) {
    m_logger.AddSink(std::make_unique<ConsoleLogSink>());
    m_assets = std::make_unique<AssetManager>(m_files, m_logger);
    const std::uint64_t seed = m_config.seed != 0
        ? m_config.seed
        : static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    m_random.Seed(seed);
    m_time.fixedDeltaTime = 1.0f / m_config.fixedHz;

    m_ctx.config = &m_config;
    m_ctx.world = &m_world;
    m_ctx.events = &m_events;
    m_ctx.scheduler = &m_scheduler;
    m_ctx.services = &m_services;
    m_ctx.files = &m_files;
    m_ctx.assets = m_assets.get();
    m_ctx.channels = &m_channels;
    m_ctx.log = &m_logger;
    m_ctx.random = &m_random;
    m_ctx.time = &m_time;
}

Engine::~Engine() { Shutdown(); }

void Engine::AddModule(std::unique_ptr<IModule> module) {
    if (module) { m_modules.push_back(std::move(module)); }
}

bool Engine::Initialize() {
    m_files.Mount("game", std::make_unique<DirectoryMount>(m_config.gameDirectory + "/assets"));
    m_files.Mount("engine", std::make_unique<DirectoryMount>(m_config.gameDirectory + "/engine_assets"));
    m_files.Mount("user", std::make_unique<DirectoryMount>(m_config.gameDirectory + "/user", true));
    m_files.Mount("bin", std::make_unique<DirectoryMount>(m_config.gameDirectory));
    m_files.Mount("mem", std::make_unique<MemoryMount>());

    m_events.Subscribe<QuitRequestedEvent>([this](const QuitRequestedEvent&) { m_quit = true; });
    m_events.Subscribe<WindowCloseRequestedEvent>([this](const WindowCloseRequestedEvent&) { m_quit = true; });
    RegisterBuiltInSystems();

    OwnerId nextOwner = 1;
    for (auto& module : m_modules) {
        const OwnerId owner = nextOwner++;
        EngineContext moduleCtx = m_ctx.WithOwner(owner);
        m_logger.Info("Engine", "Initialising module '{}'", module->Name());
        if (!module->Initialize(moduleCtx)) {
            m_logger.Error("Engine", "Module '{}' failed to initialise", module->Name());
            return false;
        }
        m_moduleOwners.push_back(owner);
    }
    m_initialized = true;

    if (!m_config.gameModule.empty() || m_game.HasStaticApi()) {
        if (!m_game.Load(m_ctx, m_config.gameModule)) {
            m_logger.Error("Engine", "Could not load game module '{}'", m_config.gameModule);
            return false;
        }
    }
    m_lastTime = NowSeconds();
    return true;
}

void Engine::Shutdown() {
    if (!m_initialized) { return; }
    m_game.Unload(m_ctx, false);
    for (std::size_t i = m_modules.size(); i-- > 0;) {
        EngineContext moduleCtx = m_ctx.WithOwner(m_moduleOwners[i]);
        m_modules[i]->Shutdown(moduleCtx);
        m_scheduler.RemoveOwner(m_moduleOwners[i]);
        m_events.UnsubscribeOwner(m_moduleOwners[i]);
        m_services.RevokeOwner(m_moduleOwners[i]);
    }
    m_world.Clear();
    m_assets->ReleaseAll();
    m_modules.clear();
    m_logger.Flush();
    m_initialized = false;
}

void Engine::RegisterBuiltInSystems() {
    // Keep the "previous" pose at the start of every fixed step, then resolve hierarchy after physics.
    m_scheduler.Add("Transform.StorePrevious", Phase::FixedUpdate,
        [](World& w, const FrameTime&) {
            w.Each<WorldTransform>([](Entity, WorldTransform& wt) { wt.previous = wt.value; });
        }, kEngineOwner, -100000);
    m_scheduler.Add("Transform.ResolveFixed", Phase::FixedUpdate,
        [](World& w, const FrameTime&) { UpdateWorldTransforms(w, false); }, kEngineOwner, 100000);
    m_scheduler.Add("Transform.ResolveLate", Phase::LateUpdate,
        [](World& w, const FrameTime&) { UpdateWorldTransforms(w, false); }, kEngineOwner, 100000);
}

double Engine::NowSeconds() const {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void Engine::RunFixedStep() {
    m_scheduler.Run(Phase::FixedUpdate, m_world, m_time);
    m_events.Flush();
    ++m_time.fixedStep;
}

void Engine::RunVariablePhases(float dt) {
    m_time.deltaTime = dt;
    m_scheduler.Run(Phase::Update, m_world, m_time);
    m_events.Flush();
    m_scheduler.Run(Phase::LateUpdate, m_world, m_time);
    m_events.Flush();
    m_scheduler.Run(Phase::Render, m_world, m_time);
    m_world.FlushDestroyed();
}

bool Engine::RunFrame() {
    const double now = NowSeconds();
    double frameSeconds = std::min(now - m_lastTime, 0.25); // clamp after breakpoints / hitches
    m_lastTime = now;
    frameSeconds *= m_config.timeScale;
    m_time.elapsed += frameSeconds;

    for (auto& module : m_modules) { module->BeginFrame(m_ctx); }
    m_scheduler.Run(Phase::Input, m_world, m_time);
    m_events.Flush();

    m_accumulator += frameSeconds;
    const double fixed = m_time.fixedDeltaTime;
    int steps = 0;
    while (m_accumulator >= fixed && steps < m_config.maxFixedStepsPerFrame) {
        RunFixedStep();
        m_accumulator -= fixed;
        ++steps;
    }
    if (steps == m_config.maxFixedStepsPerFrame) { m_accumulator = 0.0; } // drop time instead of spiralling
    m_time.interpolation = static_cast<float>(m_accumulator / fixed);

    RunVariablePhases(static_cast<float>(frameSeconds));
    for (auto it = m_modules.rbegin(); it != m_modules.rend(); ++it) { (*it)->EndFrame(m_ctx); }
    ++m_time.frame;

    if (m_config.hotReload) {
        m_hotReloadTimer += frameSeconds;
        if (m_hotReloadTimer > 0.5) {
            m_hotReloadTimer = 0.0;
            m_game.PollHotReload(m_ctx);
            m_assets->PollHotReload();
        }
    }
    return !m_quit;
}

bool Engine::StepFixed() {
    for (auto& module : m_modules) { module->BeginFrame(m_ctx); }
    m_scheduler.Run(Phase::Input, m_world, m_time);
    m_events.Flush();
    RunFixedStep();
    m_time.elapsed += m_time.fixedDeltaTime;
    m_time.interpolation = 1.0f;
    RunVariablePhases(m_time.fixedDeltaTime);
    for (auto it = m_modules.rbegin(); it != m_modules.rend(); ++it) { (*it)->EndFrame(m_ctx); }
    ++m_time.frame;
    return !m_quit;
}

void Engine::Reset(std::uint64_t seed) {
    m_events.Publish(WorldResetEvent{});
    m_world.Clear();
    m_events.Flush();
    m_random.Seed(seed);
    m_accumulator = 0.0;
    m_game.Reset(m_ctx, seed);
}

#if defined(__EMSCRIPTEN__)
static void EmscriptenFrame(void* engine) {
    if (!static_cast<Engine*>(engine)->RunFrame()) { emscripten_cancel_main_loop(); }
}
#endif

void Engine::Run() {
    m_logger.Info("Engine", "Main loop starting ({} Hz fixed step)", m_config.fixedHz);
    m_lastTime = NowSeconds();
#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg(EmscriptenFrame, this, 0, true);
#else
    while (RunFrame()) {
        if (m_config.headless) { continue; }
    }
#endif
    m_logger.Info("Engine", "Main loop finished after {} frames", m_time.frame);
}

// ---- transforms -------------------------------------------------------------------------

namespace {
Transform2D ResolveWorld(World& world, Entity e, int depth) {
    const Transform* t = world.Get<Transform>(e);
    const Transform2D local = t ? t->local : Transform2D{};
    if (depth > 64) { return local; } // cycle guard
    if (const Parent* p = world.Get<Parent>(e); p && world.IsAlive(p->entity)) {
        return ResolveWorld(world, p->entity, depth + 1) * local;
    }
    return local;
}
} // namespace

void UpdateWorldTransforms(World& world, bool storePrevious) {
    world.Each<Transform>([&](Entity e, Transform&) {
        WorldTransform* wt = world.Get<WorldTransform>(e);
        if (!wt) {
            wt = &world.Add<WorldTransform>(e);
            wt->value = ResolveWorld(world, e, 0);
            wt->previous = wt->value;
            return;
        }
        if (storePrevious) { wt->previous = wt->value; }
        wt->value = ResolveWorld(world, e, 0);
    });
}

} // namespace macro
