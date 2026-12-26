/* MacroEngine headless simulation C API.
 *
 * A thin, language-neutral interface for driving a game without window, renderer or audio - used for
 * reinforcement learning (Python via ctypes + tinygrad), automated tests and batch simulation.
 * Each MacroSim is an independent engine instance (own world, physics, RNG), so many can run in one
 * process. Observations/actions/rewards are exchanged through named float channels that the game
 * defines; the engine itself stays game-agnostic.
 */
#ifndef MACRO_SIM_H
#define MACRO_SIM_H
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define MACRO_SIM_API __declspec(dllexport)
#else
#define MACRO_SIM_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MacroSim MacroSim;

typedef struct MacroSimConfig {
    const char* game_directory; /* folder containing the game library and assets/ */
    const char* game_module;    /* e.g. "turbo_racers" */
    uint64_t seed;
    float fixed_hz;             /* simulation rate, e.g. 60 */
    int worker_threads;         /* physics worker threads; 0: single-threaded (training runs one sim per core) */
} MacroSimConfig;

MACRO_SIM_API MacroSim* macro_sim_create(const MacroSimConfig* config);
MACRO_SIM_API void macro_sim_destroy(MacroSim* sim);
/* Clears the world and rebuilds it (new episode) with the given seed. */
MACRO_SIM_API void macro_sim_reset(MacroSim* sim, uint64_t seed);
/* Advances `steps` fixed steps. Returns 0 if the game requested quit. */
MACRO_SIM_API int macro_sim_step(MacroSim* sim, int steps);
/* Channel access. Returns the number of floats copied (or the channel size when out == NULL). */
MACRO_SIM_API size_t macro_sim_read(MacroSim* sim, const char* channel, float* out, size_t capacity);
MACRO_SIM_API size_t macro_sim_write(MacroSim* sim, const char* channel, const float* values, size_t count);
MACRO_SIM_API double macro_sim_time(const MacroSim* sim);

#ifdef __cplusplus
}
#endif
#endif
