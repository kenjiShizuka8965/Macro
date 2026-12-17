#pragma once
// Froxel volumetric fog (core/render/FogSettings.hpp): BuildFroxels integrates the fog grid for a view (one compute
// pass, one thread per screen column marching the distance slices), ApplyFroxels is the per-pixel lookup a lit
// fragment program calls on its linear radiance: radiance * transmittance + in-scattered light.
#include <array>
#include <string>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/FogSettings.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct FroxelView {
    Mat4 viewProjection{};          ///< the camera's
    Vec3 camera{};
    Vec3 toSun{0, 1, 0};            ///< unit vector towards the sun
    Vec3 sun{};                     ///< sun colour * intensity (linear)
    Vec3 sky{};                     ///< sky light (linear)
    Image shadowMap{};              ///< optional: the sun's shadow map (depth packed as in the 3D renderer)
    Mat4 shadowViewProjection{};
    float shadowBias = 0.002f;
};

/// Words: (gridX * gridY * (gridZ + 1)) cells of 4 floats: in-scattered rgb, transmittance; slice z = the fog between
/// the camera and distance maxDistance * (z / gridZ)^2.
StorageBuffer BuildFroxels(FrameBuilder& f, std::string_view name, const FogSettings& fog, const FroxelView& view);

/// The uniforms ApplyFroxels reads (append them to the program's uniforms in this order).
std::array<std::array<float, 4>, 6> FroxelUniforms(const FogSettings& fog, const Mat4& viewProjection);
/// radiance (linear rgb) seen at `world` from `camera`, through the fog in `buffer`; u = the 6 FroxelUniforms nodes.
/// Past maxDistance the fog goes on analytically (the density at that height, the far cells' colour): no hard edge.
Expr ApplyFroxels(KernelContext& k, int buffer, Expr radiance, Expr world, Expr camera, const std::array<Expr, 6>& u);

} // namespace macro::gfx
