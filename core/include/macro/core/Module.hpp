#pragma once
// Engine module contract and the context object handed to modules and to the game.
//
// Every subsystem (platform, render, audio, physics, input, ...) is an IModule. Modules receive
// only core services through EngineContext; they publish their own public interface through the
// ServiceRegistry and talk to other modules exclusively via events and components. The host
// application (composition root) decides which modules exist - a headless RL simulation simply
// does not create platform/render/audio.
#include "macro/core/GraphicsBackends.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/NonCopyable.hpp"
// Only pointers to these live in EngineContext: include their headers where they are used (keeps every module
// from parsing them - and <map>, <variant>, ... - on each compile).
namespace macro {
class Localisation;
class Replay;
class Settings;
class ThreadBudgets;
class FrameProfiler;
} // namespace macro
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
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
class DebugDraw;
class Subtitles;

struct EngineConfig {
    std::string appName = "MacroEngine";
    /// Identity for per-user folders (save://, config://, ...): e.g. %APPDATA%/<organization>/<appName>.
    /// Never change these after release, or players lose their saves (SDL_GetPrefPath gives the same advice).
    std::string organization = "MacroEngine";
    /// Keep every user file under <gameDirectory>/user instead of the OS folders (USB sticks, dev builds).
    /// Also switched on by a file named portable.txt next to the game, or --portable.
    bool portable = false;
    bool crashReports = true;   ///< write a report to logs:// on a crash, mention the last one at the next start (CrashReport.hpp)
    std::string appVersion;     ///< (in crash reports)
    /// Let files in mods:// override game:// assets with the same path (off: a game opts in).
    bool modsOverrideGame = false;
    int windowWidth = 1280;
    int windowHeight = 720;
    bool windowSizeSet = false; ///< the size came from the user (command line): used as is, not scaled to the monitor
    bool vsync = true;
    /// Frame limiter: at most this many frames per second (0 = unlimited). Works whether or not the OS honours
    /// vsync (some Macs ignore the GL swap interval). Games may change it at run time (a settings slider).
    int maxFps = 0;
    /// Log detail: 0 = warnings and errors, 1 = info (default), 2 = debug, 3 = trace. Default from MACRO_DEBUG.
    int logLevel = -1;
    /// Run in the terminal instead of a window ("" = no; "auto", "kitty", "text", "ascii"): implies the software
    /// renderer; logs are held back and printed when the program ends.
    std::string terminal;
    /// Show the frame-time overlay from the start (--profile; Ctrl+Shift+O toggles it at run time).
    bool profileOverlay = false;
    /// "gl": the OpenGL device (compatibility); "gfx": the gfx renderer on Vulkan (falls back to "gl" when the
    /// machine has no Vulkan); "software": the gfx renderer on the CPU, frames copied into the window. The Web build picks its own (WebGL today).
    std::string renderer = kDefaultRenderer; ///< ("gfx" in a build without OpenGL)
    bool fullscreen = false;         ///< start fullscreen (F11 / FullscreenRequestEvent toggle at run time)
    bool headless = false;
    /// Networking (NetModule): host a session on this UDP port (--server [port]; with --headless = a dedicated
    /// server), or join one (--connect host:port). 0 / empty = offline.
    std::uint16_t netServerPort = 0;
    std::string netConnect;
    long long maxFrames = 0;  ///< quit after this many frames, 0 = run until closed (--frames; tests, leak checks)
    /// Benchmark report (--bench FILE): at exit, frame-time percentiles and the per-sample costs of the last frames
    /// (the first 60 skipped as warm-up) as JSON, for tools/dev/bench.sh and regression checks.
    std::string benchFile;
    float fixedHz = 120.0f;
    int maxFixedStepsPerFrame = 8;   ///< spiral-of-death guard
    float timeScale = 1.0f;
    std::uint64_t seed = 0;          ///< master seed for Random (0 = time based)
    std::string gameModule;          ///< name of the game library to load ("turbo_racers")
    std::string gameDirectory = "."; ///< folder mounted as game://
    bool hotReload = true;
    bool canQuit = true;             ///< false where the app cannot close itself (browser tab)
    /// Worker threads for the job system: -1 = one per core minus one, 0 = single-threaded (everything
    /// inline on the main thread). Platforms without threads always run single-threaded.
    int workerThreads = -1;
    /// Physics solver threads (PhysicsWorldDesc::threads): -1 = the physics module's default (1), 0 = all, N.
    int physicsThreads = -1;
    /// Thread budgets set on the command line (--threads-for name=N|auto): name, count (ThreadBudget::kAuto = -1 for auto).
    std::vector<std::pair<std::string, int>> threadSettings;
    /// Ignore the saved calibration (config://threads.txt) and calibrate the auto budgets again.
    bool calibrateThreads = false;
    /// Replays (Replay.hpp): record this run to a file, or play one back (--record FILE / --replay FILE).
    std::string recordReplay, playReplay;
    /// A TAS script to play (Tas.hpp, --tas FILE): scripted input and checks; the exit code says whether they held.
    std::string tasScript;
    /// Screenshot automation (--screenshot-at N FILE): at the end of frame N (1-based) save the rendered frame as
    /// PNG to FILE and quit. Render validation compares this one frame across backends; pair it with --tas (one
    /// fixed step per frame), --seed and --frames so every backend draws the same pose.
    long long screenshotAtFrame = -1;
    std::string screenshotFile;
    /// Settings given on the command line (key, value text): win over config://settings.txt for this run, not saved.
    std::vector<std::pair<std::string, std::string>> settingOverrides;
    bool listSettings = false; ///< --list-settings: print every setting (key, values, current, help) and quit
    /// Execute GPU command lists on a dedicated render thread that owns the graphics context, so
    /// frame N is drawn while frame N+1 is simulated. Off by default (latency first, user 14 Dec): the pipelining
    /// adds a whole frame between input and screen - measured input -> present 17.6 ms with it vs 8.0 ms without
    /// at the same 8 ms frames (GL), 75 vs 38 ms on gfx. It only pays when the main thread's CPU work is a large
    /// share of the frame (check "phase: ..." vs "wait for the render thread" in the profiler): --render-thread.
    /// macOS also wants GL on the main thread during live resize. Ignored where threads are unavailable.
    bool renderThread = false;
};

/// Published (immediately) right before the engine clears the World for a reset / new episode, so
/// modules can release backend objects referenced by components (e.g. physics bodies).
struct WorldResetEvent {};

/// Everything a module or game may touch. All members are core types; no module types appear here.
class EmbedRegistry;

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
    IJobSystem* jobs = nullptr; ///< never null once the engine exists (inline when single-threaded)
    /// Per-consumer thread budgets over `jobs` (ThreadBudget.hpp): heavy parallel work should go through
    /// threads->Get("name").Jobs() so it uses only as many threads as pay off.
    ThreadBudgets* threads = nullptr;
    /// Built-in and game settings with metadata (Settings.hpp): options menus are built from it.
    Settings* settings = nullptr;
    /// Recording / playback of frame times and input (Replay.hpp); modules add their chunks and checks.
    Replay* replay = nullptr;
    /// Translated text (Localisation.hpp, Fluent): loaded from game://locale/<language>/*.ftl at start.
    Localisation* localisation = nullptr;
    const FrameTime* time = nullptr;
    /// Runs one engine frame from inside a blocked OS call (macOS menu tracking, live window resize), where the
    /// normal loop is stopped. Null when the engine has no such loop. Re-entrancy is handled by the engine.
    const std::function<void()>* pumpFrame = nullptr;
    /// Frame-time analytics (always on, cheap): modules add their own timings; the render module draws the overlay.
    FrameProfiler* profiler = nullptr;
    /// Live visualiser lines (DebugDraw.hpp; Ctrl+Shift+V). Cleared by the engine every frame.
    DebugDraw* debugDraw = nullptr;
    /// Subtitles and sound captions (Subtitles.hpp), drawn by the render module.
    Subtitles* subtitles = nullptr;
    /// Tag -> factory for embedded UI content (UiEmbeds.hpp): <video>, <audio>, <model>, game views.
    EmbedRegistry* embeds = nullptr;
    OwnerId owner = kEngineOwner; ///< identity to use when registering systems/handlers

    /// Same context with a different owner id (each module / game gets its own).
    EngineContext WithOwner(OwnerId newOwner) const noexcept { EngineContext c = *this; c.owner = newOwner; return c; }
};

class IModule : public NonCopyable {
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
