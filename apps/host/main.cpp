// MacroEngine host application - the composition root. This is the ONLY place that names concrete
// backends; everything else depends on interfaces.
//
//   macro_host --game turbo_racers [--dir <folder>] [--headless] [--seed N] [--hz 120] [--no-hot-reload]
#include <cstdlib>
#include <cstring>
#include <string>
#include "macro/audio/AudioModule.hpp"
#include "macro/audio/NullAudioDevice.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/physics/PhysicsModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/Engine.hpp"

using namespace macro;

int main(int argc, char** argv) {
    EngineConfig config;
    config.appName = "MacroEngine";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string{}; };
        if (arg == "--game") { config.gameModule = next(); }
        else if (arg == "--dir") { config.gameDirectory = next(); }
        else if (arg == "--headless") { config.headless = true; }
        else if (arg == "--seed") { config.seed = std::strtoull(next().c_str(), nullptr, 10); }
        else if (arg == "--hz") { config.fixedHz = std::strtof(next().c_str(), nullptr); }
        else if (arg == "--width") { config.windowWidth = std::atoi(next().c_str()); }
        else if (arg == "--height") { config.windowHeight = std::atoi(next().c_str()); }
        else if (arg == "--no-hot-reload") { config.hotReload = false; }
        else if (arg == "--no-vsync") { config.vsync = false; }
    }
    if (!config.gameModule.empty()) { config.appName = config.gameModule; }

    Engine engine(config);
    if (!config.headless) {
        engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
        engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    }
    engine.AddModule(std::make_unique<PhysicsModule>(CreateDefaultPhysicsWorld()));
    if (!config.headless) {
        engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
        engine.AddModule(std::make_unique<RenderModule>());
    }
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return 0;
}
