#pragma once
// Lightmap baking on the GPU (or the software backend): irradiance per lightmap texel from lights (shadow rays
// through RayTracing.hpp's BVH or hardware ray queries) plus diffuse bounces through a lighting cache - each bounce
// reads the light already in the lightmap where its rays land instead of tracing whole paths (glim's approach,
// docs/research/reports/2026-12-26-glim-notes.md). The UVs come from core/render/Unwrap.
//
// What is stored: irradiance E (linear RGB, in the lights' units: a light of colour I gives I cos / (d^2 + 1)) per texel;
// the engine's renderer shows a diffuse surface as albedo * E (no 1 / pi in its light units).
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/RayTracing.hpp"

namespace macro::gfx::lib {

/// The scene to bake: every triangle both receives (has lightmap UVs) and blocks / bounces light.
struct LightmapScene {
    std::vector<Vec3> positions, normals; ///< per vertex (normals unit; smooth shading interpolates them)
    std::vector<Vec2> uv;                 ///< per vertex: lightmap UV (0..1, Unwrap)
    std::vector<std::uint32_t> indices;   ///< triangle list
    std::vector<Vec3> albedo;             ///< per triangle (linear; empty: 0.7 grey)
    /// Textured albedo (optional): the bounces see albedo x texture, baked per lightmap texel on the CPU (a "meta
    /// pass"). Each texture: linear RGBA, sampled bilinear and repeating at the vertices' material UVs.
    struct Texture { std::uint32_t width = 0, height = 0; std::vector<float> rgba; };
    std::vector<Vec2> materialUv;         ///< per vertex (texture coordinates)
    std::vector<int> texture;             ///< per triangle: index into textures (-1 / missing: untextured)
    std::vector<Texture> textures;
};

struct LightmapLight {
    enum class Kind : std::uint8_t { Point, Directional, Spot };
    Kind kind = Kind::Point;
    Vec3 position{}, direction{0, -1, 0}; ///< direction: where the light shines (directional, spot)
    Vec3 colour{1, 1, 1};                 ///< linear, times intensity; point / spot fall off as I / (d^2 + 1) (the engine's lights)
    float range = 0.0f;                   ///< point / spot: light fades to 0 here (smooth window); 0 = inverse square only
    float spotCos = 0.7f, spotSoftCos = 0.8f; ///< spot: outer / inner cone cosines
};

struct LightmapOptions {
    std::uint32_t resolution = 256; ///< the lightmap's side in texels (the UVs were unwrapped for it)
    std::uint32_t bounces = 2;      ///< diffuse bounces through the lighting cache (0 = direct only)
    std::uint32_t rays = 64;        ///< hemisphere rays per texel per bounce
    Vec3 sky{0, 0, 0};              ///< radiance of rays that leave the scene
    float bias = 1e-3f;             ///< ray origins lifted off the surface (world units)
    std::uint32_t dilate = 2;       ///< texels outside the charts filled from neighbours (bilinear and mips stay clean)
    /// Edge-aware smoothing of the bounced light (not the direct light: its shadows stay sharp): an a-trous filter
    /// of this many passes over the lightmap, weighted by the texels' world distance and normals, so light does not
    /// bleed across corners or between charts that touch in the atlas. 0 = off.
    std::uint32_t denoisePasses = 3;
    /// Leak fix (glim's): before baking, each texel sends 8 short rays along its surface (1.5 texels long); one that
    /// meets a back face shows the texel sits inside closed geometry (a floor running under a wall), and the texel moves
    /// just past that face, so it sees the light on the right side instead of the dark inside.
    bool fixLeaks = true;
};

struct Lightmap {
    std::uint32_t width = 0, height = 0;
    std::vector<float> irradiance; ///< RGBA per texel (rgb = E, a = 1 where a chart covers the texel, else 0 - dilated texels keep 0)
    std::uint32_t texels = 0;      ///< covered texels baked
};

/// Bakes in one frame of `renderer` (waited for). Texels are found on the CPU (texel centres inside each
/// triangle in UV space, plus edge texels within half a texel), ordered along a Morton curve so neighbouring threads
/// trace coherent rays.
Lightmap BakeLightmap(Renderer& renderer, const LightmapScene& scene, std::span<const LightmapLight> lights, const LightmapOptions& options = {});

} // namespace macro::gfx::lib
