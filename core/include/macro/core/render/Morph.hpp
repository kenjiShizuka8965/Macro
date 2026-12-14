#pragma once
// Morph targets (blendshapes) on the CPU: faces (visemes, blinks, expressions), corrective shapes. Each target is
// stored sparse (only the vertices it moves - a blink moves ~2% of a head), blended as
//   vertex = base + sum(weight_t * delta_t)
// then normals are renormalised, and the result is uploaded with IRenderer3D::UpdateMeshVertices. Skinning still
// runs after (the GPU / gfx skin the morphed bind pose), as glTF specifies.
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {

struct SparseMorphTarget {
    std::vector<std::uint32_t> vertices; ///< the vertices it moves (ascending)
    std::vector<Vec3> positions, normals; ///< deltas for those vertices (normals empty when the target has none)
};

/// Keeps the deltas whose length is above `epsilon` (metres for positions).
SparseMorphTarget MakeSparseTarget(std::span<const Vec3> positionDeltas, std::span<const Vec3> normalDeltas, float epsilon = 1e-7f);

/// out = base with every target added at its weight (weights.size() <= targets.size(); zero weights are skipped).
/// `out` must hold base.size() vertices; only positions and normals change.
void BlendMorphs(std::span<const Vertex3D> base, std::span<const SparseMorphTarget> targets, std::span<const float> weights, std::span<Vertex3D> out);

} // namespace macro
