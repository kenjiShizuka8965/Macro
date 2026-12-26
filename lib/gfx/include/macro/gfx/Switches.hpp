#pragma once
// gfx developer switches: every knob of the library in one place, with what it does and when it takes effect.
// (They were MACRO_* environment variables.) The engine sets them from its dev.gfx.* settings - so
// `--set dev.gfx.reorder=0` on the command line, or the settings file, or a console - and a program using gfx alone
// sets them in code: gfx::EditSwitches().reorder = false. Change them between frames, on the thread that renders.
//
// When each group applies:
//   live    - read every frame: the next frame uses the new value
//   plan    - baked into compiled frame plans: changing one drops the plan cache (one frame recompiles)
//   device  - read when a renderer / its GPU device is created: applies to renderers made afterwards (a restart, or a
//             render device rebuilt)
#include <cstdint>
#include <string>

namespace macro::gfx {

struct Switches {
    // ---- live
    int debug = 0;               ///< 0 quiet; 1: each new plan logged; 2: + the generated shader code
    bool hostCompute = true;     ///< small kernels may run on the CPU (host compute); off: always the device (A/B)
    bool rayQuery = true;        ///< use hardware ray queries where the device has them; off: the BVH walk in compute
    bool interlock = true;       ///< fragment shader interlock for ordered per-pixel writes (OIT); off: unordered path
    bool memoryCheck = false;    ///< log the plan checker's memory findings (errors are always logged)
    bool heapDebug = false;      ///< log what fills the GPU heap each new plan (textures, meshes, frame images)
    bool gpuProfile = false;     ///< per-step GPU timings (Metal counters; the render device's profile overlay)
    std::string dumpSpirv;       ///< a folder: every Vulkan kernel's SPIR-V is written there (spirv-val / spirv-dis)
    // ---- plan
    bool reorder = true;         ///< reorder independent steps by dependency level (fewer barriers)
    bool fullBarriers = false;   ///< a full barrier between all steps instead of tracked dependencies (debugging)
    // ---- device
    std::string defaultBackend;  ///< what Backend::Default means on desktop: "vulkan", "metal", else the software one
    std::string vulkanDevice;    ///< Vulkan: use the GPU whose name contains this (empty: the best one)
    bool vulkanValidation = false; ///< Vulkan validation layers (slow; when installed)
    bool nativeTextures = true;  ///< native sampled textures where supported; off: the exact path everywhere (A/B)
    bool bc7 = true;             ///< native BC7 textures where supported; off: decoded to RGBA8
    int matrixUnits = 1;         ///< 0: never (the portable form); 1: where supported; 2: always emit (to validate SPIR-V)
    bool rayQueryDevice = true;  ///< enable ray tracing on the device at all (rayQuery above picks per frame)
    bool memoryExtensions = true; ///< Vulkan memory budget / priority / pageable memory extensions
    bool subgroups = true;       ///< WebGPU subgroup operations
    bool warmUp = true;          ///< compile last run's programs at start (the program cache's warm-up list)
    bool metalArchive = true;    ///< Metal binary archive of compiled pipelines between runs
    bool metalFastMath = true;   ///< Metal fast math (off: precise, for cross-backend comparisons)
    bool metalTensorOps = true;  ///< Metal 4 tensor ops where the device has them
};

/// The process's switches (read anywhere in gfx).
const Switches& GetSwitches() noexcept;
/// Changes them (whole struct); a changed "plan" switch bumps PlanEpoch so renderers drop their compiled plans.
void SetSwitches(const Switches& s);
/// Counts plan-switch changes (renderers compare it each frame).
std::uint64_t PlanEpoch() noexcept;

} // namespace macro::gfx
