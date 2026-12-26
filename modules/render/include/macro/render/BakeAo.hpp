#pragma once
// Baked ambient occlusion per vertex (the bake tracer's first product): every mesh's triangles go into one BVH and
// each vertex sends cosine-weighted rays over its normal's hemisphere (gfx::BakeAo); the fraction that escape
// darkens the vertex colour. Static scenery only (bake once, in a tool or at load); meshes need enough vertices
// to carry the shading (a 2-triangle floor gets 4 samples).
#include <cstdint>
#include <span>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {
class IJobSystem;

struct AoBakeMesh {
    MeshData* mesh = nullptr;
    Mat4 world = Mat4::Identity();
    bool receives = true; ///< false: only occludes (its vertex colours stay)
};
struct AoBakeSettings {
    std::uint32_t rays = 64;
    float radius = 2.0f;   ///< occluders farther than this (world units) do not count
    float strength = 1.0f; ///< 0..1: how much of the occlusion goes into the colour
};
/// Multiplies each receiving vertex's colour (rgb) by its baked AO. Runs on the default gfx backend (the GPU where
/// gfx Switches::defaultBackend picks one, else the CPU). Returns the number of vertices baked.
std::size_t BakeVertexAo(std::span<const AoBakeMesh> meshes, const AoBakeSettings& settings = {}, IJobSystem* jobs = nullptr);

} // namespace macro
