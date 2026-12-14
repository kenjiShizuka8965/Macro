#include <cstdlib>
#include "macro_sim.h"
#include <algorithm>
#include <memory>
#include "macro/physics/PhysicsModule.hpp"
#include "macro/runtime/Engine.hpp"

struct MacroSim {
    std::unique_ptr<macro::Engine> engine;
};

extern "C" {

MacroSim* macro_sim_create(const MacroSimConfig* config) {
    if (!config) { return nullptr; }
    macro::EngineConfig cfg;
    cfg.headless = true;
    cfg.hotReload = false;
    cfg.gameDirectory = config->game_directory ? config->game_directory : ".";
    cfg.gameModule = config->game_module ? config->game_module : "";
    cfg.seed = config->seed ? config->seed : 1;
    cfg.fixedHz = config->fixed_hz > 0.0f ? config->fixed_hz : 60.0f;
    // Training runs many simulations side by side (one per core scales better than threads inside
    // each), so a sim is single-threaded unless MACRO_SIM_THREADS asks otherwise. Results are the same
    // either way (Box2D is deterministic for any worker count).
    cfg.workerThreads = 0;
    if (const char* threads = std::getenv("MACRO_SIM_THREADS")) { cfg.workerThreads = std::atoi(threads); }
    auto sim = std::make_unique<MacroSim>();
    sim->engine = std::make_unique<macro::Engine>(cfg);
    // Headless composition: physics + game logic only.
    sim->engine->AddModule(std::make_unique<macro::PhysicsModule>(macro::CreateDefaultPhysicsWorld()));
    sim->engine->Context().log->SetMinimumLevel(macro::LogLevel::Warning);
    if (!sim->engine->Initialize()) { return nullptr; }
    return sim.release();
}

void macro_sim_destroy(MacroSim* sim) { delete sim; }

void macro_sim_reset(MacroSim* sim, uint64_t seed) {
    if (sim) { sim->engine->Reset(seed); }
}

int macro_sim_step(MacroSim* sim, int steps) {
    if (!sim) { return 0; }
    for (int i = 0; i < steps; ++i) {
        if (!sim->engine->StepFixed()) { return 0; }
    }
    return 1;
}

size_t macro_sim_read(MacroSim* sim, const char* channel, float* out, size_t capacity) {
    if (!sim || !channel) { return 0; }
    const auto data = sim->engine->Context().channels->Get(channel);
    if (!out) { return data.size(); }
    const size_t n = std::min(capacity, data.size());
    std::copy_n(data.data(), n, out);
    return n;
}

size_t macro_sim_write(MacroSim* sim, const char* channel, const float* values, size_t count) {
    if (!sim || !channel || !values) { return 0; }
    auto data = sim->engine->Context().channels->Get(channel);
    if (data.size() < count) { data = sim->engine->Context().channels->Define(channel, count); } // grow to fit
    const size_t n = std::min(count, data.size());
    std::copy_n(values, n, data.data());
    return n;
}

double macro_sim_time(const MacroSim* sim) { return sim ? sim->engine->Time().elapsed : 0.0; }

} // extern "C"
