// The gfx library's developer switches (gfx/Switches.hpp) as engine settings: dev.gfx.<name>, category "Developer"
// (not in players' menus). `--set dev.gfx.reorder=off`, the settings file or a console change them; they reach gfx
// at once (live and plan switches apply next frame; device switches when a render device is next created).
#include "GfxSwitchSettings.hpp"

#include <cmath>

#include "macro/core/Settings.hpp"
#include "macro/gfx/Switches.hpp"

namespace macro {

namespace {

struct Toggle { const char* key; bool gfx::Switches::*field; const char* label; const char* help; bool device; };

const Toggle kToggles[] = {
    {"dev.gfx.hostCompute", &gfx::Switches::hostCompute, "Host compute", "small kernels may run on the CPU; off: always the device (A/B)", false},
    {"dev.gfx.rayQuery", &gfx::Switches::rayQuery, "Hardware ray queries", "use them where the device has them; off: the BVH walk in compute", false},
    {"dev.gfx.interlock", &gfx::Switches::interlock, "Fragment interlock", "ordered per-pixel writes (OIT); off: the unordered path", false},
    {"dev.gfx.memoryCheck", &gfx::Switches::memoryCheck, "Log memory findings", "the plan checker's findings (errors are always logged)", false},
    {"dev.gfx.heapDebug", &gfx::Switches::heapDebug, "Log GPU heap use", "what fills the heap, each new plan", false},
    {"dev.gfx.gpuProfile", &gfx::Switches::gpuProfile, "GPU profile", "per-step timings, logged every ~2 s", false},
    {"dev.gfx.reorder", &gfx::Switches::reorder, "Reorder steps", "independent steps by dependency level (fewer barriers)", false},
    {"dev.gfx.fullBarriers", &gfx::Switches::fullBarriers, "Full barriers", "between all steps instead of tracked dependencies (debugging)", false},
    {"dev.gfx.vulkanValidation", &gfx::Switches::vulkanValidation, "Vulkan validation", "Khronos validation layers (slow; when installed)", true},
    {"dev.gfx.nativeTextures", &gfx::Switches::nativeTextures, "Native textures", "sampled textures where supported; off: the exact path (A/B)", true},
    {"dev.gfx.bc7", &gfx::Switches::bc7, "BC7 textures", "native BC7 where supported; off: decoded to RGBA8", true},
    {"dev.gfx.rayQueryDevice", &gfx::Switches::rayQueryDevice, "Enable ray tracing", "on the device at all (dev.gfx.rayQuery picks per frame)", true},
    {"dev.gfx.memoryExtensions", &gfx::Switches::memoryExtensions, "Memory extensions", "Vulkan memory budget / priority / pageable", true},
    {"dev.gfx.subgroups", &gfx::Switches::subgroups, "Subgroups", "WebGPU subgroup operations", true},
    {"dev.gfx.warmUp", &gfx::Switches::warmUp, "Program warm-up", "compile last run's programs at start", true},
    {"dev.gfx.metalArchive", &gfx::Switches::metalArchive, "Metal archive", "keep compiled pipelines between runs", true},
    {"dev.gfx.metalFastMath", &gfx::Switches::metalFastMath, "Metal fast math", "off: precise (cross-backend comparisons)", true},
    {"dev.gfx.metalTensorOps", &gfx::Switches::metalTensorOps, "Metal tensor ops", "Metal 4 tensor ops where the device has them", true},
};

} // namespace

void DefineGfxSwitchSettings(Settings& s) {
    const gfx::Switches d;
    for (const Toggle& t : kToggles) {
        s.Define({.key = t.key, .label = t.label, .category = "Developer", .help = t.help, .kind = SettingKind::Toggle,
                  .apply = t.device ? SettingApply::Restart : SettingApply::Live, .defaultValue = (d.*t.field) ? 1.0 : 0.0});
    }
    s.Define({.key = "dev.gfx.debug", .label = "Renderer debug output", .category = "Developer", .help = "1: each new plan logged; 2: + the generated shader code",
              .kind = SettingKind::Integer, .defaultValue = double(d.debug), .min = 0, .max = 2});
    s.Define({.key = "dev.gfx.matrixUnits", .label = "Matrix units", .category = "Developer", .help = "never / where supported / always emit (to validate SPIR-V)",
              .kind = SettingKind::Choice, .apply = SettingApply::Restart, .defaultValue = double(d.matrixUnits), .choices = {"off", "auto", "force"}});
    s.Define({.key = "dev.gfx.vulkanDevice", .label = "Vulkan device", .category = "Developer", .help = "use the GPU whose name contains this (empty: the best)",
              .kind = SettingKind::Text, .apply = SettingApply::Restart});
    s.Define({.key = "dev.gfx.dumpSpirv", .label = "Dump SPIR-V to", .category = "Developer", .help = "a folder: every Vulkan kernel's SPIR-V is written there",
              .kind = SettingKind::Text});
}

void ApplyGfxSwitchSettings(const Settings& s) {
    gfx::Switches w = gfx::GetSwitches(); // (keeps what the engine sets itself: defaultBackend)
    for (const Toggle& t : kToggles) {
        if (s.Has(t.key)) { w.*t.field = s.GetBool(t.key); }
    }
    if (s.Has("dev.gfx.debug")) { w.debug = int(s.GetInt("dev.gfx.debug")); }
    if (s.Has("dev.gfx.matrixUnits")) { w.matrixUnits = int(s.GetInt("dev.gfx.matrixUnits")); }
    if (s.Has("dev.gfx.vulkanDevice")) { w.vulkanDevice = s.GetText("dev.gfx.vulkanDevice"); }
    if (s.Has("dev.gfx.dumpSpirv")) { w.dumpSpirv = s.GetText("dev.gfx.dumpSpirv"); }
    gfx::SetSwitches(w);
}

} // namespace macro
