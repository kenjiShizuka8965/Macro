#pragma once
// Compute ray tracing without RT cores: a triangle BVH built on the CPU (binned SAH, leaves of up to 4 triangles)
// and flattened depth-first with "miss" links, so a kernel walks it stacklessly - the whole traversal state fits in
// one float4 (node, best t, best triangle), a LoopWhile. Uses: ray-traced shadows / AO, picking, lightmap baking.
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

/// The flattened tree and triangles, ready to upload (RtUpload).
struct RtScene {
    /// 8 words per node: min xyz + miss index (the node after this subtree); max xyz + (first triangle << 3 | count),
    /// count 0 = inner node (its first child is the next node).
    std::vector<std::uint32_t> nodes;
    /// 12 words per triangle, in leaf order: v0 xyz + original index; edge1 xyz, 0; edge2 xyz, 0.
    std::vector<std::uint32_t> triangles;
    /// 9 floats per triangle (its 3 vertices), in the same (leaf) order: hardware acceleration structures.
    std::vector<float> vertices;
    std::uint32_t nodeCount = 0, triangleCount = 0, depth = 0;
    /// Builds from a triangle list (3 positions each; `indices` empty = consecutive).
    static RtScene Build(std::span<const Vec3> positions, std::span<const std::uint32_t> indices = {});
};

struct RtBuffers {
    StorageBuffer nodes, triangles;
};
/// Uploads (or keeps, while `version` is unchanged) a scene under `name`. On backends with hardware ray queries
/// (FrameBuilder::HardwareRayQuery) `nodes` is an acceleration structure built from RtScene::vertices instead of
/// the BVH, and RtTrace traces with ray queries: callers do not change. A kernel graph built with its own
/// KernelContext (not inside a FrameBuilder call) must say which lowering matches the frame's buffers:
/// k.SetHardwareRayQuery(f.HardwareRayQuery()) - and key any program cache on it.
RtBuffers RtUpload(FrameBuilder& f, std::string_view name, const RtScene& scene, std::uint64_t version);

/// Traces one ray per lane inside a kernel or compute step: `nodes` and `triangles` are the step's buffer indices of
/// RtBuffers. Returns (t, triangle (original index as a float, -1 = none), barycentric u, v); t = tMax when nothing is hit.
/// `anyHit` stops at the first hit (shadow rays). At most `maxSteps` nodes are visited.
Expr RtTrace(KernelContext& k, int nodes, int triangles, Expr origin, Expr direction, float tMax, bool anyHit = false, int maxSteps = 2048);

} // namespace macro::gfx
