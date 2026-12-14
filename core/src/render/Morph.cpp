#include "macro/core/render/Morph.hpp"

#include <algorithm>
#include <cmath>

namespace macro {

SparseMorphTarget MakeSparseTarget(std::span<const Vec3> pos, std::span<const Vec3> nrm, float epsilon) {
    SparseMorphTarget t;
    const float e2 = epsilon * epsilon;
    for (std::size_t i = 0; i < pos.size(); ++i) {
        const Vec3 n = i < nrm.size() ? nrm[i] : Vec3{};
        if (pos[i].LengthSquared() <= e2 && n.LengthSquared() <= e2) { continue; }
        t.vertices.push_back(std::uint32_t(i)), t.positions.push_back(pos[i]);
        if (!nrm.empty()) { t.normals.push_back(n); }
    }
    return t;
}

void BlendMorphs(std::span<const Vertex3D> base, std::span<const SparseMorphTarget> targets, std::span<const float> weights, std::span<Vertex3D> out) {
    const std::size_t n = std::min(base.size(), out.size());
    // Positions and normals only (Vertex3D is 64 bytes; copying the whole vertex keeps uv/colour/skin in step).
    std::copy_n(base.begin(), n, out.begin());
    bool normalsMoved = false;
    for (std::size_t t = 0; t < targets.size() && t < weights.size(); ++t) {
        const float w = weights[t];
        if (w == 0.0f) { continue; }
        const SparseMorphTarget& m = targets[t];
        const bool hasNormals = !m.normals.empty();
        normalsMoved |= hasNormals;
        for (std::size_t k = 0; k < m.vertices.size(); ++k) {
            const std::uint32_t v = m.vertices[k];
            if (v >= n) { continue; }
            out[v].position = out[v].position + m.positions[k] * w;
            if (hasNormals) { out[v].normal = out[v].normal + m.normals[k] * w; }
        }
    }
    if (normalsMoved) {
        for (std::size_t i = 0; i < n; ++i) {
            const float l2 = out[i].normal.LengthSquared();
            if (l2 > 1e-12f && std::fabs(l2 - 1.0f) > 1e-6f) { out[i].normal = out[i].normal * (1.0f / std::sqrt(l2)); }
        }
    }
}

} // namespace macro
