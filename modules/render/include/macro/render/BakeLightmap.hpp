#pragma once
// Baked lightmaps for static scenery: the meshes are unwrapped together into one atlas (core/render/Unwrap, in world
// space so texel density is even across them), baked with the given lights (gfx::lib::BakeLightmap: shadows and
// diffuse bounces) and returned as an RGBA16F texture's floats. Each mesh comes back with its vertices split at the
// charts and lightmapUv set: create it (again) and draw it with Material3D::lightmapTexture, leaving the baked lights
// out of the live scene. Bake once, at load or in a tool.
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {
class IJobSystem;

struct LightmapBakeMesh {
    MeshData* mesh = nullptr;          ///< rewritten: vertices split, lightmapUv set
    Mat4 world = Mat4::Identity();     ///< where it stands (it is drawn with this transform)
    Vec3 albedo{0.7f, 0.7f, 0.7f};     ///< linear, for the bounces (its material's base colour)
    /// Its base colour texture for the bounces (optional): linear RGBA floats, width x height, at the vertices' uv.
    const float* albedoTexels = nullptr;
    std::uint32_t albedoWidth = 0, albedoHeight = 0;
};
struct LightmapBakeSettings {
    std::uint32_t resolution = 512, padding = 2;
    std::uint32_t bounces = 2, rays = 128;
    Vec3 sky{0, 0, 0};                 ///< radiance of rays that leave the scene (lights' units)
};
struct LightmapBakeResult {
    std::uint32_t width = 0, height = 0;
    std::vector<float> rgba;           ///< irradiance per texel (TextureDesc RGBA16F, linear filtering)
    std::uint32_t charts = 0, texels = 0;
    bool ok = false;
};
/// Bakes on the default gfx backend (the GPU where gfx Switches::defaultBackend picks one - dev.gfx.defaultBackend, set from render.renderer - else the CPU).
LightmapBakeResult BakeSceneLightmap(std::span<const LightmapBakeMesh> meshes, std::span<const Light3D> lights, const LightmapBakeSettings& settings = {},
                                     IJobSystem* jobs = nullptr);

} // namespace macro
