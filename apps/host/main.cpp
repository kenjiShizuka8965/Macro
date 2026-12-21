// MacroEngine host application - the composition root. This is the ONLY place that names concrete
// backends; everything else depends on interfaces.
//
//   macro_host --game turbo_racers [options]   (a game build may rename the host and preset --game)
//   Options (window size, fullscreen, vsync, threads, render thread, rate, seed, ...): see --help /
//   runtime/src/CommandLine.cpp.
#include <cstdio>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif
#include <cstdlib>
#include <cstring>
#include <filesystem>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include "macro/core/Utf8Path.hpp"
// The engine modules this host carries: build.zig's host_modules option defines MACRO_HOST_<NAME> for each (a build
// without these macros at all, e.g. CMake or Visual Studio, gets every module).
#if !defined(MACRO_HOST_PLATFORM) && !defined(MACRO_HOST_INPUT) && !defined(MACRO_HOST_PHYSICS) && !defined(MACRO_HOST_NET) && \
    !defined(MACRO_HOST_AUDIO) && !defined(MACRO_HOST_MEDIA) && !defined(MACRO_HOST_RENDER) && !defined(MACRO_HOST_UI)
#define MACRO_HOST_PLATFORM 1
#define MACRO_HOST_INPUT 1
#define MACRO_HOST_PHYSICS 1
#define MACRO_HOST_NET 1
#define MACRO_HOST_AUDIO 1
#define MACRO_HOST_MEDIA 1
#define MACRO_HOST_RENDER 1
#endif
#if MACRO_HOST_NET
#include "macro/net/NetModule.hpp"
#endif
#if MACRO_HOST_AUDIO
#include "macro/audio/AudioModule.hpp"
#include "macro/audio/NullAudioDevice.hpp"
#endif
#if MACRO_HOST_INPUT
#include "macro/input/InputModule.hpp"
#endif
#if MACRO_HOST_PHYSICS
#include "macro/physics/PhysicsModule.hpp"
#endif
#if MACRO_HOST_PLATFORM
#include "macro/platform/PlatformModule.hpp"
#endif
#if MACRO_HOST_MEDIA
#include "macro/media/MediaModule.hpp"
#endif
#if MACRO_HOST_RENDER
#include "macro/render/RenderModule.hpp"
#endif
#if MACRO_HOST_UI
#include "macro/ui/UiModule.hpp"
#endif
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"

using namespace macro;

namespace {
/// This program's own file, from the OS (argv[0] only as a last resort).
std::filesystem::path ExecutablePath(const char* argv0) {
    std::error_code ec;
#if defined(_WIN32)
    wchar_t buffer[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buffer, DWORD(std::size(buffer)));
    if (n > 0 && n < std::size(buffer)) { return std::filesystem::path(std::wstring(buffer, n)); }
#elif defined(__APPLE__)
    char buffer[4096];
    std::uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        const auto self = std::filesystem::canonical(buffer, ec);
        if (!ec) { return self; }
    }
#elif defined(__linux__)
    const auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) { return self; }
#endif
    const auto fallback = std::filesystem::canonical(argv0 ? argv0 : "", ec);
    return ec ? std::filesystem::path(argv0 ? argv0 : "") : fallback;
}
} // namespace

int main(int argc, char** argv) {
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
#if defined(_MSC_VER) && defined(_DEBUG)
    // Visual Studio Debug builds: the debug CRT lists every block still allocated at exit in the Output window
    // ("Detected memory leaks!"). Nothing listed = no leaks. (Linux: valgrind --leak-check=full, see README.)
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif
    EngineConfig config;
    config.appName = "MacroEngine";
    // Game files live next to the executable, so it also works when launched from elsewhere
    // (double-click, a shortcut). --dir overrides.
    {
        std::error_code ec;
        // The real executable (not argv[0], which the launcher chooses): game modules are loaded from here.
        const std::filesystem::path exeDir = ExecutablePath(argv[0]).parent_path();
        if (!exeDir.empty() && std::filesystem::exists(exeDir, ec)) { config.gameDirectory = Utf8FromPath(exeDir); }
        // A macOS app bundle keeps them in Contents/Resources (tools/package.py), next to Contents/MacOS.
        if (const auto resources = exeDir.parent_path() / "Resources"; exeDir.filename() == "MacOS" && std::filesystem::exists(resources / "assets", ec)) {
            config.gameDirectory = Utf8FromPath(resources);
        }
    }
    const std::string program = Utf8FromPath(PathFromUtf8(argv[0]).filename());
    CommandLine cli(program, "Runs a MacroEngine game: the game library next to this program (or --game NAME), its assets/ beside it.");
    cli.Example("", "play the game this program was built for")
        .Example("--game my_game --dir path/to/build", "run another game library from its build folder (hot-reloads when it changes)")
        .Example("--list-settings", "see every setting, then e.g. --set audio.music=50 for one run")
        .Example("--headless --frames 600 --bench out.json", "10 s without a window, frame-time report at the end");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
#ifdef MACRO_DEFAULT_GAME
    if (config.gameModule.empty()) { config.gameModule = MACRO_DEFAULT_GAME; } // set by the game's build (host_name/default_game)
#endif
    config.organization = MACRO_ORGANIZATION;
    if (std::string_view(MACRO_APP_NAME).size() > 0) {
        config.appName = MACRO_APP_NAME; // branded host: "Turbo Racers" (window title and per-user folder names)
    } else if (!config.gameModule.empty()) {
        config.appName = config.gameModule;
    }

    Engine engine(config);
#if MACRO_HOST_PLATFORM
    if (!config.headless) {
        std::unique_ptr<IWindow> window = config.terminal.empty() ? CreateDefaultWindow() : CreateTerminalWindow(config.terminal);
        if (!window) {
            std::fprintf(stderr, "error: --terminal needs a terminal (Linux, macOS, BSD) to draw in\n");
            return 1;
        }
        engine.AddModule(std::make_unique<PlatformModule>(std::move(window)));
#if MACRO_HOST_INPUT
        engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
#endif
    }
#endif
#if MACRO_HOST_PHYSICS
    engine.AddModule(std::make_unique<PhysicsModule>(CreateDefaultPhysicsWorld()));
#endif
#if MACRO_HOST_NET
    engine.AddModule(std::make_unique<net::NetModule>()); // (--server / --connect; offline otherwise)
#endif
    if (!config.headless) {
#if MACRO_HOST_AUDIO
        engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
#endif
#if MACRO_HOST_MEDIA
        engine.AddModule(std::make_unique<MediaModule>()); // image codecs (textures, screenshots)
#endif
#if MACRO_HOST_RENDER
        engine.AddModule(std::make_unique<RenderModule>());
#endif
#if MACRO_HOST_UI
        engine.AddModule(std::make_unique<ui::UiModule>()); // HTML / CSS screens, menus (engine://fonts/ for text)
#endif
    }
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode(); // (a failed TAS script: 1)
}
