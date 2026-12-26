#include "macro/core/Utf8Path.hpp"
#include "macro/core/CrashReport.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/ThreadBudget.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/Format.hpp"
#include "macro/runtime/UserFolders.hpp"
#include "PowerSampler.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/simd/Gemm.hpp"
#include "ThreadCalibrator.hpp"
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "macro/core/Components.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/vr/IVrSystem.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/Hash.hpp"
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace macro {

struct Engine::PowerHolder { PowerSampler sampler; }; // GPU/CPU watts into the profiler (PowerSampler.hpp)
struct Engine::CalibratorHolder { ThreadCalibrator calibrator; };
constexpr const char* kThreadsFile = "config://threads.txt";    ///< this machine's calibrated thread budgets
constexpr const char* kSettingsFile = "config://settings.txt";  ///< engine + game settings (Settings.hpp)

Engine::Engine(EngineConfig config) : m_config(std::move(config)) {
    m_logger.AddSink(std::make_unique<ConsoleLogSink>(!m_config.terminal.empty()));
    SetDefaultLogger(&m_logger); // (backends and windows log through it: LogPrintf)
    if (m_config.logLevel < 0) { m_config.logLevel = 1; } // (--log-level N / --verbose / --quiet)
    static constexpr LogLevel kLevels[] = {LogLevel::Warning, LogLevel::Info, LogLevel::Debug, LogLevel::Trace};
    m_logger.SetMinimumLevel(kLevels[std::clamp(m_config.logLevel, 0, 3)]);
    m_assets = std::make_unique<AssetManager>(m_files, m_logger);
    const std::uint64_t seed = m_config.seed != 0
        ? m_config.seed
        : static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    m_random.Seed(seed);
    m_seed = seed;
    m_time.fixedDeltaTime = 1.0f / m_config.fixedHz;

    m_ctx.config = &m_config;
    m_ctx.world = &m_world;
    m_ctx.events = &m_events;
    m_settings.SetEventBus(&m_events);
    m_ctx.settings = &m_settings;
    m_ctx.replay = &m_replay;
    m_ctx.localisation = &m_localisation;
    m_ctx.scheduler = &m_scheduler;
    m_ctx.services = &m_services;
    m_ctx.files = &m_files;
    m_ctx.assets = m_assets.get();
    m_ctx.channels = &m_channels;
    m_ctx.log = &m_logger;
    m_ctx.random = &m_random;
    m_ctx.time = &m_time;
    m_ctx.profiler = &m_profiler;
    m_ctx.debugDraw = &m_debugDraw;
    m_ctx.subtitles = &m_subtitles;
    m_ctx.embeds = &m_embeds;
    m_scheduler.SetProfiler(&m_profiler);
    m_pump = [this] {
        if (m_pumping || m_quit) { return; }
        m_pumping = true;
        RunFrame();
        m_pumping = false;
    };
    m_ctx.pumpFrame = &m_pump;
    m_jobs = CreateJobSystem(m_config.workerThreads);
    m_ctx.jobs = m_jobs.get();
    m_threadBudgets = std::make_unique<ThreadBudgets>(*m_jobs);
    m_ctx.threads = m_threadBudgets.get();
}

void Engine::SetJobSystem(std::unique_ptr<IJobSystem> jobs) {
    if (!jobs || m_initialized) { return; }
    m_threadBudgets.reset();
    m_jobs = std::move(jobs);
    m_ctx.jobs = m_jobs.get();
    m_threadBudgets = std::make_unique<ThreadBudgets>(*m_jobs);
    m_ctx.threads = m_threadBudgets.get();
}


/// The character a TAS key tap types (text fields read TextInputEvent, like a real keyboard's input):
/// letters lower-case, digits and space; navigation / modifier keys type nothing (they are handled as keys).
static char32_t TasKeyChar(Key key) {
    if (key >= Key::A && key <= Key::Z) { return char32_t('a' + (int(key) - int(Key::A))); }
    if (key >= Key::Num0 && key <= Key::Num9) { return char32_t('0' + (int(key) - int(Key::Num0))); }
    return key == Key::Space ? char32_t(' ') : char32_t(0);
}

Engine::~Engine() {
    Shutdown();
    if (DefaultLogger() == &m_logger) { SetDefaultLogger(nullptr); }
}

void Engine::AddModule(std::unique_ptr<IModule> module) {
    if (!module) { return; }
    m_moduleBegin.push_back("begin: " + std::string(module->Name()));
    m_moduleEnd.push_back("end: " + std::string(module->Name()));
    m_modules.push_back(std::move(module));
}

bool Engine::Initialize() {
    // Mounts the host has not provided itself (the Web host pre-mounts memory file systems filled by fetch()).
    auto mountIfMissing = [this](const char* scheme, auto factory) {
        if (!m_files.GetMount(scheme)) { m_files.Mount(scheme, factory()); }
    };
    mountIfMissing("bin", [&] { return std::make_unique<DirectoryMount>(m_config.gameDirectory); });
    mountIfMissing("engine", [&] { // the engine's own assets (fonts, controller models): installed beside the game, or the
        const std::string installed = m_config.gameDirectory + "/engine_assets"; // repository's assets/ from the source tree
#if defined(__wasi__) || defined(__EMSCRIPTEN__)
        return std::make_unique<DirectoryMount>(installed);
#else
        std::error_code ec;
        return std::make_unique<DirectoryMount>(std::filesystem::is_directory(installed, ec) ? installed : m_config.gameDirectory + "/assets");
#endif
    });
    mountIfMissing("mem", [] { return std::make_unique<MemoryMount>(); });
    // Per-user folders: save://, config://, cache://, logs://, mods://, user://, screenshots://, exports://.
    const bool portable = m_config.portable || m_files.Exists(Uri("bin://portable.txt"));
    const UserFolders folders = ResolveUserFolders(m_config.organization, m_config.appName,
                                                   portable ? m_config.gameDirectory + "/user" : std::string{});
    MountUserFolders(m_files, folders);
    if (m_config.crashReports) { // reports go to logs://; the last run's crash is mentioned once, the file kept as .seen
        if (const std::string logs = m_files.NativePath(Uri("logs://")); !logs.empty() && crash::Install(logs, m_config.appName, m_config.appVersion)) {
            m_logger.AddSink(crash::LogTail());
            for (const crash::Report& r : crash::PendingReports(logs)) {
                m_logger.Warn("Engine", "The last session crashed: {} (report: {})", r.summary, LinkPath(r.path));
                crash::Dismiss(r);
            }
        }
    }
    if (!m_config.tasScript.empty()) { // a TAS run starts from the defaults and leaves the player's settings / bindings alone
        m_files.Unmount("config"), m_files.Mount("config", std::make_unique<MemoryMount>()); // (a saved 1 fps cap made scripts time out)
    }
    if (const std::string saves = m_files.NativePath(Uri("save://")); !saves.empty()) { // the Web keeps them in browser storage
        m_logger.Info("Engine", "User files{}: saves '{}', config '{}', logs '{}'", portable ? " (portable)" : "", LinkPath(saves),
                      LinkPath(m_files.NativePath(Uri("config://"))), LinkPath(m_files.NativePath(Uri("logs://"))));
    }
    // Replays: playback restores the seed and the fixed rate the recording was made with.
    if (!m_config.playReplay.empty()) {
        double hz = m_config.fixedHz;
        if (!m_replay.StartPlayback(m_config.playReplay, m_seed, hz)) {
            m_logger.Error("Engine", "Replay: {}", m_replay.Error());
            return false;
        }
        m_config.seed = m_seed, m_config.fixedHz = hz;
        m_random.Seed(m_seed);
        m_time.fixedDeltaTime = static_cast<float>(1.0 / hz);
        m_logger.Info("Engine", "Playing replay {} (seed {}, {} Hz); live input is ignored", m_config.playReplay, m_seed, hz);
    } else if (!m_config.tasScript.empty()) {
        std::string text, error;
        if (!ReadFileUtf8(m_config.tasScript, text)) { error = "cannot read the file"; }
        auto script = error.empty() ? ParseTas(text, &error) : std::nullopt;
        if (!script) {
            m_logger.Error("Engine", "TAS {}: {}", m_config.tasScript, error);
            m_exitCode = 1;
            return false;
        }
        if (script->hasSeed) { m_seed = script->seed, m_config.seed = m_seed, m_random.Seed(m_seed); }
        m_logger.Info("Engine", "Playing TAS {} ({} commands, seed {}, one fixed step per frame)", m_config.tasScript, script->commands.size(), m_seed);
        m_tas = std::make_shared<TasPlayer>(std::move(*script));
        struct Sink final : ILogSink {
            std::shared_ptr<TasPlayer> player;
            void Write(LogLevel, std::string_view category, std::string_view message) override { // as printed: "[Viewer] loaded ..."
                player->OnLog("[" + std::string(category) + "] " + std::string(message));
            }
        };
        auto sink = std::make_unique<Sink>();
        sink->player = m_tas;
        m_logger.AddSink(std::move(sink));
    } else if (!m_config.recordReplay.empty()) {
        if (!m_replay.StartRecording(m_config.recordReplay, m_seed, m_config.fixedHz)) {
            m_logger.Error("Engine", "Replay: {}", m_replay.Error());
            return false;
        }
        m_config.seed = m_seed; // the game sees the same seed (a game may read config.seed instead of the engine's Random)
        m_logger.Info("Engine", "Recording a replay to {}", m_config.recordReplay);
    }
    // Settings: the saved file, then the command line (this run only), then the engine's own definitions (applied to
    // m_config before the modules read it).
    if (const auto text = m_files.ReadText(Uri(kSettingsFile))) { m_settings.Load(*text); }
    for (const auto& [key, value] : m_config.settingOverrides) { m_settings.Override(key, value); }
    DefineEngineSettings();
    // Thread budgets: command-line settings, then this machine's saved calibration (unless asked to calibrate again).
    for (const auto& [name, threads] : m_config.threadSettings) { m_threadBudgets->Configure(name, threads); }
    if (!m_config.calibrateThreads) {
        if (const auto text = m_files.ReadText(Uri(kThreadsFile))) { m_threadBudgets->Load(*text); }
    }
    if (!m_calibrator) { m_calibrator = std::make_unique<CalibratorHolder>(); }
    mountIfMissing("game", [&]() -> std::unique_ptr<IMount> {
        auto base = std::make_unique<DirectoryMount>(m_config.gameDirectory + "/assets");
        if (!m_config.modsOverrideGame) { return base; }
        std::vector<std::unique_ptr<IMount>> layers;
        layers.push_back(std::make_unique<DirectoryMount>(folders.mods)); // read-only view of mods://
        layers.push_back(std::move(base));
        return std::make_unique<OverlayMount>(std::move(layers));
    });
    LoadLocalisation(); // needs game://
    if (const auto text = m_files.ReadText(Uri("game://budgets.txt"))) {
        std::vector<std::string> errors;
        m_profiler.SetBudgets(ParseBudgets(*text, &errors));
        for (const std::string& e : errors) { m_logger.Warn("Budgets", "game://budgets.txt {}", e); }
    }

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
            // Give the module a chance to release what it did create, then unwind the others.
            module->Shutdown(moduleCtx);
            m_scheduler.RemoveOwner(owner);
            m_events.UnsubscribeOwner(owner);
            m_services.RevokeOwner(owner);
            m_embeds.RemoveOwner(owner);
            Shutdown();
            return false;
        }
        m_moduleOwners.push_back(owner);
    }
    m_initialized = true;
    PublishThreadInfo();
    for (const auto& b : m_threadBudgets->All()) {
        const char* why = b->Setting() != ThreadBudget::kAuto ? "pinned" : b->Decided() ? "saved calibration" : "calibrating during play";
        m_logger.Info("Engine", "Threads for '{}': {} of {} ({})", b->Name(), b->Threads(), b->MaxThreads(), why);
    }

    if (!m_config.gameModule.empty() || m_game.HasStaticApi()) {
        if (!m_game.Load(m_ctx, m_config.gameModule)) {
            m_logger.Error("Engine", "Could not load game module '{}'", m_config.gameModule);
            return false;
        }
    }
    m_lastTime = NowSeconds();
    return true;
}

void Engine::WriteBenchReport() {
    const std::size_t recorded = std::min<std::size_t>(std::size_t(m_time.frame), FrameProfiler::kFrames);
    const std::size_t count = recorded > 120 ? std::min(recorded, std::size_t(m_time.frame) - 60) : recorded; // skip warm-up
    const FrameProfiler::Summary s = m_profiler.Summarize(count);
    std::string json = Format("{{\"total_frames\":{},\"seconds\":{:.3f},\"app\":\"{}\",\"simd\":\"{}\",\"frames\":{},\"avg_ms\":{:.4f},\"p50_ms\":{:.4f},\"p99_ms\":{:.4f},\"p999_ms\":{:.4f},\"max_ms\":{:.4f},\"cpu_avg_ms\":{:.4f},\"rows\":[",
                              m_time.frame, m_time.elapsed, m_config.appName, SimdName(ChosenSimd()), s.frames, s.averageMs, s.p50Ms, s.p99Ms, s.p999Ms, s.maxMs, s.cpuAverageMs);
    for (std::size_t i = 0; i < s.rows.size(); ++i) {
        std::string name;
        for (char c : s.rows[i].name) { if (c != '"' && c != '\\') { name += c; } }
        json += Format("{}{{\"name\":\"{}\",\"avg\":{:.4f},\"max\":{:.4f}}}", i ? "," : "", name, s.rows[i].average, s.rows[i].max);
    }
    json += "]}\n";
    if (std::FILE* f = OpenFileUtf8(m_config.benchFile, "wb")) {
        std::fwrite(json.data(), 1, json.size(), f), std::fclose(f);
        m_logger.Info("Engine", "Benchmark: {} frames, avg {:.2f} ms, p99 {:.2f} ms, max {:.2f} ms -> {}", s.frames, s.averageMs, s.p99Ms, s.maxMs, m_config.benchFile);
    } else {
        m_logger.Error("Engine", "--bench: cannot write {}", m_config.benchFile);
    }
}

void Engine::Shutdown() {
    // Also runs after a failed Initialize(): modules that did initialise are shut down in reverse order.
    if (!m_initialized && m_moduleOwners.empty()) { return; }
    if (!m_config.benchFile.empty()) { WriteBenchReport(); }
    if (m_settings.Dirty()) { // Save() clears the flag: one write (and line) per burst of changes
        m_files.WriteText(Uri(kSettingsFile), m_settings.Save());
        m_logger.Info("Settings", "saved changed settings to {}", kSettingsFile);
    }
    m_game.Unload(m_ctx, false);
    m_assets->ReleaseAll(); // before the modules go: asset deleters call into the render device / renderer they own
    for (std::size_t i = m_moduleOwners.size(); i-- > 0;) {
        EngineContext moduleCtx = m_ctx.WithOwner(m_moduleOwners[i]);
        m_modules[i]->Shutdown(moduleCtx);
        m_scheduler.RemoveOwner(m_moduleOwners[i]);
        m_events.UnsubscribeOwner(m_moduleOwners[i]);
        m_services.RevokeOwner(m_moduleOwners[i]);
        m_embeds.RemoveOwner(m_moduleOwners[i]);
    }
    m_world.Clear();
    m_modules.clear();
    m_moduleOwners.clear();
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
    FrameProfiler::Scope scope(&m_profiler, "phase: update + late update + render");
    m_scheduler.Run(Phase::Update, m_world, m_time);
    m_events.Flush();
    m_scheduler.Run(Phase::LateUpdate, m_world, m_time);
    m_events.Flush();
    m_scheduler.Run(Phase::Render, m_world, m_time);
    m_world.FlushDestroyed();
}

void Engine::DefineEngineSettings() {
    const EngineConfig defaults;
    m_settings.Define({.key = "display.mode", .label = "Display mode", .category = "Display", .help = "Window or borderless fullscreen (F11)",
                       .kind = SettingKind::Choice, .defaultValue = 0, .choices = {"Windowed", "Fullscreen"}});
    m_settings.Define({.key = "display.vsync", .label = "V-Sync", .category = "Display", .help = "Wait for the display: no tearing, a little more latency",
                       .kind = SettingKind::Toggle, .apply = SettingApply::Restart, .defaultValue = defaults.vsync ? 1.0 : 0.0});
    m_settings.Define({.key = "display.maxFps", .label = "Frame rate limit", .category = "Display", .help = "0 = unlimited; a limit saves power",
                       .kind = SettingKind::Number, .defaultValue = double(defaults.maxFps), .min = 0, .max = 480, .step = 1, .unit = "fps",
                       .stops = {0, 30, 60, 72, 90, 120, 144, 165, 240, 360, 480}, .zeroText = "Unlimited"});
    // (only the renderers compiled in: build.zig -Dgraphics)
#if MACRO_GRAPHICS_OPENGL
    const char* renderers[] = {"gl", "gfx", "software"};
    const std::vector<std::string> rendererNames{"OpenGL", "gfx", "Software"};
#else
    const char* renderers[] = {"gfx", "software"};
    const std::vector<std::string> rendererNames{"gfx", "Software"};
#endif
    constexpr int kRenderers = int(std::size(renderers));
    double rendererDefault = 0;
    for (int i = 0; i < kRenderers; ++i) {
        if (defaults.renderer == renderers[i]) { rendererDefault = i; }
    }
    m_settings.Define({.key = "display.backgroundFps", .label = "Frame rate in the background", .category = "Display",
                       .help = "Limit while the window is not focused (saves power); 0 = no extra limit", .kind = SettingKind::Number,
                       .defaultValue = 15, .min = 0, .max = 240, .step = 1, .unit = "fps", .stops = {0, 5, 10, 15, 20, 30, 60}, .zeroText = "No extra limit"});
    m_settings.Define({.key = "render.renderer", .label = "Renderer", .category = "Graphics",
                       .help = "OpenGL (compatible), gfx (Vulkan / Metal), Software (CPU only)", .kind = SettingKind::Choice,
                       .apply = SettingApply::Restart, .defaultValue = rendererDefault, .choices = rendererNames});
    m_settings.Define({.key = "performance.threads", .label = "CPU threads", .category = "Performance",
                       .help = "Threads in the job pool, main thread included; 0 = every core", .kind = SettingKind::Integer,
                       .apply = SettingApply::Restart, .defaultValue = 0, .min = 0, .max = 64, .step = 1, .zeroText = "Every core"});

    m_settings.Define({.key = "display.lowLatency", .label = "Low latency", .category = "Display",
                       .help = "Draw on the main thread (no render thread): less input lag, lower frame rate on slow machines",
                       .kind = SettingKind::Toggle, .apply = SettingApply::Restart, .defaultValue = 0});
    m_settings.Define({.key = "accessibility.subtitles", .label = "Subtitles", .category = "Accessibility",
                       .help = "Show speech, and optionally sounds, as text", .kind = SettingKind::Choice, .defaultValue = 1,
                       .choices = {"Off", "Dialogue", "Dialogue + sounds"}});
    m_settings.Define({.key = "accessibility.subtitleSize", .label = "Subtitle size", .category = "Accessibility",
                       .kind = SettingKind::Number, .defaultValue = 100, .min = 50, .max = 250, .step = 10, .unit = "%"});
    m_settings.Define({.key = "accessibility.subtitleBackground", .label = "Subtitle background", .category = "Accessibility",
                       .help = "Opacity of the box behind subtitles", .kind = SettingKind::Number, .defaultValue = 60, .min = 0,
                       .max = 100, .step = 10, .unit = "%"});
    // Developer switches (not in players' menus): --set dev.cpu.simd=avx2 etc.
    m_settings.Define({.key = "dev.cpu.simd", .label = "SIMD ceiling", .category = "Developer", .help = "Run the slower CPU paths (testing); auto: the best this CPU has",
                       .kind = SettingKind::Choice, .apply = SettingApply::Restart, .defaultValue = 0, .choices = {"auto", "scalar", "sse2", "sse4", "avx2", "avx512"}});
    m_settings.Define({.key = "dev.cpu.ownGemm", .label = "Own matrix kernels", .category = "Developer", .help = "macOS: our SGEMM instead of Accelerate (comparisons)",
                       .kind = SettingKind::Toggle, .apply = SettingApply::Restart, .defaultValue = 0});
    m_settings.Define({.key = "dev.power.debug", .label = "Power channel log", .category = "Developer", .help = "Log the raw power channels (macOS) for the first samples",
                       .kind = SettingKind::Toggle, .defaultValue = 0});
    { // (before anything picks its SIMD code or matrix kernel)
        static constexpr SimdLevel kCeilings[] = {SimdLevel::Avx512, SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Sse4, SimdLevel::Avx2, SimdLevel::Avx512};
        SetSimdCeiling(kCeilings[std::clamp(int(m_settings.Get("dev.cpu.simd")), 0, 5)]);
        SetSgemmOwnKernels(m_settings.GetBool("dev.cpu.ownGemm"));
        SetPowerSamplerDebug(m_settings.GetBool("dev.power.debug"));
        m_events.Subscribe<SettingChangedEvent>([this](const SettingChangedEvent& e) {
            if (e.key == "dev.power.debug") { SetPowerSamplerDebug(m_settings.GetBool(e.key)); }
        });
    }
    m_settings.Define({.key = "accessibility.reduceMotion", .label = "Reduce motion", .category = "Accessibility",
                       .help = "Less camera shake, flashing and animation (games read this)", .kind = SettingKind::Toggle, .defaultValue = 0});
    const auto applySubtitles = [this] {
        m_subtitles.mode = static_cast<Subtitles::Mode>(static_cast<int>(m_settings.Get("accessibility.subtitles")));
        m_subtitles.scale = float(m_settings.Get("accessibility.subtitleSize") / 100.0);
        m_subtitles.background = float(m_settings.Get("accessibility.subtitleBackground") / 100.0);
    };
    applySubtitles();
    m_events.Subscribe<SettingChangedEvent>([applySubtitles](const SettingChangedEvent& e) {
        if (e.key.starts_with("accessibility.subtitle")) { applySubtitles(); }
    });

    // Apply to the configuration the modules read (a command-line option already set both).
    if (m_settings.GetBool("display.lowLatency")) { m_config.renderThread = false; }
    m_config.fullscreen = m_settings.Get("display.mode") == 1.0;
    m_config.vsync = m_settings.GetBool("display.vsync");
    m_config.maxFps = static_cast<int>(m_settings.Get("display.maxFps"));
    if (m_config.terminal.empty()) { m_config.renderer = renderers[std::clamp(static_cast<int>(m_settings.Get("render.renderer")), 0, kRenderers - 1)]; }
    const int threads = static_cast<int>(m_settings.Get("performance.threads"));
    const int workers = threads <= 0 ? -1 : threads - 1;
    if (!m_settings.IsOverridden("performance.threads") && threads > 0 && workers != m_config.workerThreads) {
        m_config.workerThreads = workers;
        SetJobSystem(CreateJobSystem(workers)); // before any module holds the pool
    }
    m_events.Subscribe<WindowFocusEvent>([this](const WindowFocusEvent& e) { m_focused = e.focused; });
    // Live settings the engine itself applies; modules subscribe for theirs (audio volumes, ...).
    m_events.Subscribe<SettingChangedEvent>([this](const SettingChangedEvent& e) {
        if (e.key == "display.maxFps") { m_config.maxFps = static_cast<int>(e.value); }
        if (e.key == "display.mode") {
            m_events.Publish(FullscreenRequestEvent{e.value == 1.0 ? FullscreenRequestEvent::Mode::Enter : FullscreenRequestEvent::Mode::Leave});
        }
    });
}

void Engine::CheckBudgets() {
    // Every 2 s with the profiler on: log each budget when it starts being broken (and when it recovers).
    if (!m_profiler.enabled || m_time.frame % 120 != 119 || m_profiler.Budgets().empty()) { return; }
    const FrameProfiler::Summary s = m_profiler.Summarize(120);
    std::vector<std::string> over;
    for (const BudgetOverrun& o : s.overruns) {
        const std::string key = (o.peak ? "peak " : "") + o.name;
        over.push_back(key);
        if (std::find(m_overBudget.begin(), m_overBudget.end(), key) == m_overBudget.end()) {
            m_logger.Warn("Budgets", "{} is over budget: {:.3g} > {:g}", key, o.value, o.limit);
        }
    }
    for (const std::string& key : m_overBudget) {
        if (std::find(over.begin(), over.end(), key) == over.end()) { m_logger.Info("Budgets", "{} is within budget again", key); }
    }
    m_overBudget = std::move(over);
}

void Engine::LoadLocalisation() {
    // game://locale/<language>/*.ftl (Fluent). The language setting offers "Auto" (the system's) and every language
    // found; English is the fallback for missing messages.
    for (const std::string& error : m_localisation.LoadFolder(m_files, "game://locale")) { m_logger.Warn("Locale", "{}", error); }
    const std::vector<std::string> languages = m_localisation.Languages();
    std::vector<std::string> choices{"Auto"};
    choices.insert(choices.end(), languages.begin(), languages.end());
    m_settings.Define({.key = "general.language", .label = "Language", .category = "General", .help = "Auto follows the system language",
                       .kind = SettingKind::Choice, .defaultValue = 0, .choices = choices});
    auto apply = [this, choices] {
        std::string chosen(m_settings.GetChoice("general.language"));
        if (chosen.empty() || chosen == "Auto") {
            const char* env = std::getenv("LC_ALL");
            if (!env || !*env) { env = std::getenv("LANG"); }
            chosen = env && *env ? std::string(env) : std::string("en");
            if (const std::size_t dot = chosen.find('.'); dot != std::string::npos) { chosen.resize(dot); } // "nl_NL.UTF-8"
            std::replace(chosen.begin(), chosen.end(), '_', '-');
            if (chosen == "C" || chosen == "POSIX") { chosen = "en"; }
        }
        m_localisation.SetLanguage(chosen);
    };
    apply();
    m_events.Subscribe<SettingChangedEvent>([apply](const SettingChangedEvent& e) {
        if (e.key == "general.language") { apply(); }
    });
    if (!languages.empty()) { m_logger.Info("Locale", "{} language(s); showing '{}'", languages.size(), m_localisation.Language()); }
}

void Engine::PublishThreadInfo() {
    std::string text = Format("{} in the pool", m_jobs->WorkerCount() + 1);
    for (const auto& b : m_threadBudgets->All()) { text += Format(", {} {}", b->Name(), b->Threads()); }
    m_profiler.SetInfo("threads", text);
}

bool Engine::RunFrame() { return RunFrame(NowSeconds()); }

bool Engine::RunFrame(double now) {
    double frameSeconds = std::min(now - m_lastTime, 0.25); // clamp after breakpoints / hitches
    m_lastTime = now;
    if (!m_replay.BeginFrame()) { // playback reached the end
        if (m_replay.Desyncs() > 0) {
            m_logger.Warn("Engine", "Replay finished after {} frames: {} desynced frame(s), the first at frame {}", m_replay.Frame(), m_replay.Desyncs(),
                          m_replay.FirstDesyncFrame());
        } else {
            m_logger.Info("Engine", "Replay finished after {} frames, no desyncs", m_replay.Frame());
        }
        if (!m_replay.Error().empty()) { m_logger.Warn("Engine", "Replay: {}", m_replay.Error()); }
        m_replay.Stop();
        m_quit = true;
        return false;
    }
    if (m_replay.Playing()) { m_replay.ReadValue(ReplayTag("dt  "), frameSeconds); } // the recorded frame time
    TasPlayer::Frame tas;
    if (m_tas) { // a TAS script: every frame one fixed step (ticks are frames), its keys before the modules poll
        frameSeconds = m_time.fixedDeltaTime;
        tas = m_tas->Step(now);
        for (const auto& [name, state] : tas.keys) {
            Key key = Key::Unknown;
            if (name == "Command") { // the platform's shortcut modifier: Cmd on macOS, Ctrl elsewhere (one script for all)
#if defined(__APPLE__)
                key = Key::LeftSuper;
#else
                key = Key::LeftControl;
#endif
            } else if (name == "Shift" || name == "Ctrl" || name == "Control" || name == "Alt") { // the left one
                key = name == "Shift" ? Key::LeftShift : name == "Alt" ? Key::LeftAlt : Key::LeftControl;
            }
            for (int k = 0; k < int(Key::Count) && key == Key::Unknown; ++k) { if (ToString(Key(k)) == name) { key = Key(k); break; } }
            if (key == Key::Unknown) { m_logger.Warn("Engine", "TAS: unknown key '{}'", name); continue; }
            if (state != 0) { m_events.Publish(KeyEvent{key, true, false}); }
            if (state != 1) { m_events.Publish(KeyEvent{key, false, false}); }
            if (state == 2 && key != Key::Unknown) { // a tap also types its character, like a real keyboard would
                if (const char32_t c = TasKeyChar(key); c != 0) { m_events.Publish(TextInputEvent{c}); }
            }
        }
        for (const char32_t c : tas.text) { m_events.Publish(TextInputEvent{c}); }
        if (tas.focus >= 0) { m_events.Publish(WindowFocusEvent{tas.focus == 1}); }
        if (!tas.clicks.empty()) { // canvas/CSS px -> window px through the canvas scaler (needs a renderer)
            if (IRenderer2D* r = m_ctx.services->Get<IRenderer2D>()) {
                const ReferenceResolution ref = r->Canvas().Reference();
                // ToPixels gives framebuffer pixels; mouse events are in window units, which differ on HiDPI
                // (Retina: 2 pixels a point - the m5-air's clicks landed at twice the distance and missed).
                Vec2 toWindow{1, 1};
                if (IInput* input = m_ctx.services->Get<IInput>()) {
                    const Vec2 window = input->WindowSize(), viewport = r->ViewportPixels();
                    if (window.x > 0 && window.y > 0 && viewport.x > 0 && viewport.y > 0) { toWindow = {window.x / viewport.x, window.y / viewport.y}; }
                }
                for (const TasPlayer::Frame::Pointer& p : tas.clicks) {
                    const Vec2 px = r->Canvas().ToPixels({p.at.x / ref.width, 1.0f - p.at.y / ref.height});
                    const Vec2 windowPx{px.x * toWindow.x, px.y * toWindow.y};
                    m_events.Publish(MouseMoveEvent{windowPx, {}});
                    if (p.state == 2 || p.state == 1) { m_events.Publish(MouseButtonEvent{MouseButton::Left, true, windowPx}); }
                    if (p.state == 2 || p.state == 0) { m_events.Publish(MouseButtonEvent{MouseButton::Left, false, windowPx}); }
                }
            } else {
                m_logger.Warn("Engine", "TAS: click needs a renderer (no display?), skipped");
            }
        }
        for (const Vec2& notch : tas.scrolls) { m_events.Publish(MouseWheelEvent{notch}); } // in notches, as the platforms report the wheel (the UI scrolls 60 px a notch)
        if (tas.screenshot) { m_events.Publish(KeyEvent{Key::F12, true, false}), m_events.Publish(KeyEvent{Key::F12, false, false}), m_tasQuitAt = -2.0; }
        if (tas.quit && m_tasQuitAt == -1.0) { m_tasQuitAt = now + 0.05; }
        if (tas.quit && m_tasQuitAt == -2.0) { m_tasQuitAt = now + 2.0; } // a screenshot is still being read back and saved
        if (m_tasQuitAt >= 0.0 && now >= m_tasQuitAt) {
            for (const std::string& f : m_tas->Failures()) { m_logger.Error("Engine", "TAS failed: {}", f); }
            m_logger.Info("Engine", "TAS {} finished at tick {}: {}", m_config.tasScript, m_tas->Tick(),
                          m_tas->Failures().empty() ? std::string("every check held") : Format("{} failure(s)", m_tas->Failures().size()));
            m_exitCode = m_tas->Failures().empty() ? 0 : 1;
            m_tas.reset();
            m_quit = true;
            return false;
        }
    }
    if (m_config.screenshotAtFrame > 0 && m_screenshotQuitAt < 0.0 && static_cast<long long>(m_time.frame) + 1 == m_config.screenshotAtFrame) {
        m_events.Publish(KeyEvent{Key::F12, true, false}), m_events.Publish(KeyEvent{Key::F12, false, false});
        // The frame is read back and PNG-encoded off the main thread: quit once the file exists (10 s at most).
        // --frames does not end the run before then (a fast uncapped run reaches its frame limit first).
        std::remove(m_config.screenshotFile.c_str());
        m_screenshotQuitAt = now + 10.0;
        m_screenshotFrame = static_cast<long long>(m_time.frame);
        m_logger.Info("Engine", "--screenshot-at: frame {} -> {}", m_config.screenshotAtFrame, m_config.screenshotFile);
    }
    if (m_screenshotQuitAt >= 0.0) {
        bool written = false;
        if (std::FILE* f = OpenFileUtf8(m_config.screenshotFile, "rb")) { written = true, std::fclose(f); }
        if (written || now >= m_screenshotQuitAt) {
            if (!written) { // (frames since the request: 0-1 = the loop stalled; many = the capture was never taken or never saved)
                m_logger.Error("Engine", "--screenshot-at: no screenshot was saved within 10 s ({} frames ran since the request)", static_cast<long long>(m_time.frame) - m_screenshotFrame);
                m_exitCode = 1;
            }
            m_quit = true;
            return false;
        }
    }
    m_replay.WriteValue(ReplayTag("dt  "), frameSeconds);
    m_time.unscaledDeltaTime = static_cast<float>(frameSeconds);
    frameSeconds *= m_config.timeScale;
    m_time.elapsed += frameSeconds;

    if (!m_pumping) {
        m_profiler.BeginFrame();
        m_debugDraw.Clear();
        m_subtitles.Update(m_time.unscaledDeltaTime);
    }
    m_time.inputSeconds = NowSeconds(); // Platform's BeginFrame polls input next
    for (std::size_t i = 0; i < m_modules.size(); ++i) {
        FrameProfiler::Scope scope(&m_profiler, m_moduleBegin[i]);
        m_modules[i]->BeginFrame(m_ctx);
    }
    if (!tas.actions.empty()) { // TAS actions: over the devices for this frame (after the input module's update)
        if (IInput* input = m_ctx.services ? m_ctx.services->Get<IInput>() : nullptr) {
            for (const auto& [name, value] : tas.actions) { input->OverrideAction(NameId{Fnv1a64(name)}, value); }
        }
    }
    {
        FrameProfiler::Scope scope(&m_profiler, "phase: input");
        m_scheduler.Run(Phase::Input, m_world, m_time);
        m_events.Flush();
    }

    m_accumulator += frameSeconds;
    const double fixed = m_time.fixedDeltaTime;
    int steps = 0;
    {
        FrameProfiler::Scope scope(&m_profiler, "phase: fixed steps");
        while (m_accumulator >= fixed && steps < m_config.maxFixedStepsPerFrame) {
            RunFixedStep();
            m_accumulator -= fixed;
            ++steps;
        }
    }
    m_profiler.Add("fixed steps per frame", FrameProfiler::Kind::Value, steps);
    // Resource monitor (cheap counters; process memory sampled twice a second).
    m_profiler.Add("world: entities", FrameProfiler::Kind::Value, double(m_world.AliveCount()));
    m_profiler.Add("assets: loaded", FrameProfiler::Kind::Value, double(m_assets->Count()));
    if (m_time.frame % 30 == 0 || m_processMB == 0) { m_processMB = double(ProcessResidentBytes()) / (1024.0 * 1024.0); }
    m_profiler.Add("memory: process (MB)", FrameProfiler::Kind::Value, m_processMB);
    CheckBudgets();
    if (steps == m_config.maxFixedStepsPerFrame) { m_accumulator = 0.0; } // drop time instead of spiralling
    m_time.interpolation = static_cast<float>(m_accumulator / fixed);

    RunVariablePhases(static_cast<float>(frameSeconds));
    for (std::size_t i = m_modules.size(); i-- > 0;) {
        FrameProfiler::Scope scope(&m_profiler, m_moduleEnd[i]);
        m_modules[i]->EndFrame(m_ctx);
    }
    if (m_replay.GetMode() != Replay::Mode::Off) { // determinism check: every Transform in the world
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](const void* p, std::size_t n) {
            const auto* b = static_cast<const unsigned char*>(p);
            for (std::size_t i = 0; i < n; ++i) { h = (h ^ b[i]) * 1099511628211ull; }
        };
        m_world.Each<Transform>([&](Entity e, const Transform& t) {
            const std::uint64_t id = e.Packed();
            mix(&id, sizeof(id)), mix(&t.local.position, sizeof(Vec2)), mix(&t.local.rotation, sizeof(float)), mix(&t.local.scale, sizeof(Vec2));
        });
        m_logger.Debug("Engine", "replay frame {}: world hash {:x}", m_replay.Frame(), h);
        m_replay.Check(ReplayTag("xfrm"), h);
        m_replay.EndFrame();
    }
    if (m_calibrator && m_threadBudgets && !m_pumping) {
        if (m_settings.Dirty()) { m_files.WriteText(Uri(kSettingsFile), m_settings.Save()), m_logger.Info("Settings", "saved changed settings to {}", kSettingsFile); }
        if (m_calibrator->calibrator.Frame(*m_threadBudgets, m_logger)) {
            m_files.WriteText(Uri(kThreadsFile), m_threadBudgets->Save());
            PublishThreadInfo();
        }
        for (const auto& b : m_threadBudgets->All()) { m_profiler.Add(b->ThreadsLabel(), FrameProfiler::Kind::Value, b->Threads()); }
    }
    if (!m_powerHolder) { m_powerHolder = std::make_unique<PowerHolder>(); }
    m_powerHolder->sampler.Sample(m_profiler);
    if (!m_pumping) { m_profiler.EndFrame(); }
    ++m_time.frame;
    m_assets->PumpAsync(2.0); // finish background loads (LoadAsync) on this thread, ~2 ms a frame

    if (m_config.hotReload) {
        m_hotReloadTimer += m_time.unscaledDeltaTime; // (real time: also polls with --time-scale 0)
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
    m_events.DiscardQueued(); // queued events refer to entities of the old world
    m_random.Seed(seed);
    m_accumulator = 0.0;
    m_game.Reset(m_ctx, seed);
}

#if !defined(__EMSCRIPTEN__)
namespace {
/// Keeps frames at most 1/maxFps apart. Frames are scheduled on a fixed grid (no drift, so 60 means 60.0);
/// after a hitch the grid restarts instead of rushing to catch up. Sleeps for most of the wait (power),
/// then yields for the last stretch, because OS sleeps overshoot (up to ~1 ms; more on Windows).
struct FrameLimiter {
    using Clock = std::chrono::steady_clock;
    Clock::time_point next{};
    int fps = 0;
    void Wait(int maxFps) {
#if defined(__wasm__)
        (void)maxFps; // the browser paces frames (requestAnimationFrame); no threads to sleep on
#else
        if (maxFps <= 0) { fps = 0; return; }
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / maxFps));
        const auto now = Clock::now();
        if (maxFps != fps || now > next + period) { fps = maxFps; next = now; } // new setting or fell behind
        next += period;
#if defined(_WIN32)
        const auto margin = std::chrono::microseconds(2000);
#else
        const auto margin = std::chrono::microseconds(300);
#endif
        if (next - now > margin) { std::this_thread::sleep_until(next - margin); }
        while (Clock::now() < next) { std::this_thread::yield(); }
#endif
    }
};
} // namespace
#endif

#if defined(__EMSCRIPTEN__)
static void EmscriptenFrame(void* engine) {
    if (!static_cast<Engine*>(engine)->RunFrame()) { emscripten_cancel_main_loop(); }
}
#endif

void Engine::Run() {
    if (m_config.listSettings) { // --list-settings: every module has defined its settings by now
        std::fputs(m_settings.Listing().c_str(), stdout);
        std::fflush(stdout);
        return;
    }
    m_logger.Info("Engine", "Main loop starting ({} Hz fixed step, {} worker thread(s), SIMD {}; CPU features: {})", m_config.fixedHz, m_jobs->WorkerCount(),
                  SimdName(ChosenSimd()), CpuFeatureSummary());
    m_lastTime = NowSeconds();
#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg(EmscriptenFrame, this, 0, true);
#else
    FrameLimiter limiter;
    while (RunFrame()) {
        if (m_config.maxFrames > 0 && static_cast<long long>(m_time.frame) >= m_config.maxFrames && m_screenshotQuitAt < 0.0) { break; }
        const auto t0 = std::chrono::steady_clock::now();
        int fps = m_config.maxFps;
        const IVrSystem* vr = m_services.Get<IVrSystem>();
        if (!m_focused && !(vr && vr->Presenting())) { // in the background: no one is watching closely, save power
                                                       // (not in VR: the headset is what's being watched)
            const int background = static_cast<int>(m_settings.Get("display.backgroundFps"));
            if (background > 0) { fps = fps > 0 ? std::min(fps, background) : background; }
        }
        limiter.Wait(fps);
        if (fps > 0) { m_profiler.Add("frame limiter", FrameProfiler::Kind::Wait, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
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
