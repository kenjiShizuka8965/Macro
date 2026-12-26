#pragma once
// Lightmap UVs (a second UV set): a mesh cut into charts that each lie nearly flat, every chart projected onto its
// own plane (true scale, rotated to its smallest bounding box) and the charts packed into one square atlas with
// `padding` texels between them. Our own, for the lightmap baker (docs/research/reports/2026-12-26-glim-notes.md);
// glim packs existing UVs and does not unwrap.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro {

struct UnwrapOptions {
    std::uint32_t resolution = 512; ///< atlas side in texels
    std::uint32_t padding = 2;      ///< empty texels kept between charts (and from the atlas edge): bilinear + mips
    float maxChartAngle = 50.0f;    ///< degrees a face may turn from its chart's mean normal (larger: fewer, more stretched charts)
    float weldDistance = 1e-5f;     ///< positions closer than this are the same point (hard-normal / UV seams join)
};

/// The unwrapped mesh: vertices split where charts meet (each new vertex points at the original it copies).
struct UnwrapResult {
    std::vector<std::uint32_t> vertexOf; ///< per new vertex: the original vertex index
    std::vector<Vec2> uv;                ///< per new vertex: lightmap UV in 0..1 (texel units / resolution)
    std::vector<std::uint32_t> indices;  ///< the triangles again, over the new vertices
    std::vector<std::uint32_t> chartOf;  ///< per triangle: its chart
    std::uint32_t charts = 0;
    float texelsPerUnit = 0.0f;          ///< the density the charts were packed at (texels per world unit)
    bool ok = false;                     ///< false: nothing to unwrap (no triangles) or the charts never fit
};

/// `positions` per vertex, `indices` a triangle list.
UnwrapResult Unwrap(std::span<const Vec3> positions, std::span<const std::uint32_t> indices, const UnwrapOptions& options = {});

/// Packs a lightmap UV into Vertex3D::lightmapUv (unorm16 x | y << 16).
inline std::uint32_t PackLightmapUv(Vec2 uv) {
    auto q = [](float v) { return std::uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); };
    return q(uv.x) | (q(uv.y) << 16);
}
struct MeshData;
/// `mesh` unwrapped: its vertices split where charts meet, each with lightmapUv set; ok = false leaves `mesh` as it was.
bool ApplyLightmapUvs(MeshData& mesh, const UnwrapOptions& options = {}, UnwrapResult* result = nullptr);

} // namespace macro
