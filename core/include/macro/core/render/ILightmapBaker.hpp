#pragma once
// Baked global illumination for static scenes: lightmaps (and later irradiance probes) computed on the GPU with the
// compute ray tracer (gfx/RayTracing.hpp) - path tracing from texels of a second UV set, denoised, written as
// texture atlases the renderers sample. Bakes run in the editor / a CLI tool or progressively in the background.
// Design notes: docs/design/LaterSystems.md#lightmaps.
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {

struct LightmapSettings {
    int texelsPerMetre = 16;
    int atlasSize = 2048;
    int samplesPerTexel = 256;   ///< progressive: the bake can stop early
    int bounces = 3;
    bool directLight = true;     ///< bake direct light too (else only indirect; direct stays dynamic)
    bool ambientOcclusion = true;
    bool denoise = true;         ///< edge-aware filter in texel space (OIDN-quality later, if licensable)
    bool directional = false;    ///< dominant-direction maps (normal-mapped surfaces)
};

/// A static mesh instance to bake: its geometry, transform and the UV2 set (generated when missing - xatlas, MIT).
struct LightmapInstance {
    const MeshData* mesh = nullptr;
    Mat4 world;
    Material3D material;          ///< albedo / emissive for bounces
    std::uint32_t atlas = 0;      ///< out: which atlas page
    Vec2 scale{1, 1}, offset{};   ///< out: UV2 -> atlas transform
};

struct LightmapResult {
    struct Page { int width = 0, height = 0; std::vector<float> rgb; }; ///< linear HDR (RGB16F when stored)
    std::vector<Page> pages;
    float progress = 0;           ///< 0..1 of samplesPerTexel
};

class ILightmapBaker {
public:
    virtual ~ILightmapBaker() = default;
    /// Starts (or restarts) a bake of these instances lit by `lights` and the sky; GPU work runs in slices so the
    /// app stays responsive. `progress` reports partial results that can be shown live.
    virtual void Begin(std::span<LightmapInstance> instances, std::span<const Light3D> lights, const LightmapSettings& settings) = 0;
    virtual bool Step(double budgetMs) = 0; ///< false when finished
    virtual const LightmapResult& Result() const = 0;
    virtual void Cancel() = 0;
};

} // namespace macro
