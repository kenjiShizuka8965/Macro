// Mesh helpers and Camera3D (declared with the 3D frontend interface, Render3D.hpp).
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "macro/core/render/Render3D.hpp"

namespace macro {

void FinishMesh(MeshData& mesh, bool computeTangents) {
    if (mesh.bounds.Empty()) {
        for (const Vertex3D& v : mesh.vertices) { mesh.bounds.Add(v.position); }
    }
    if (!computeTangents) { return; }
    const bool defaults = std::all_of(mesh.vertices.begin(), mesh.vertices.end(), [](const Vertex3D& v) { return v.tangent == Vec4{1, 0, 0, 1}; });
    if (!defaults) { return; }
    // Per-triangle tangents from UV derivatives, accumulated per vertex, then Gram-Schmidt against the normal
    // (Lengyel 2001). Close to MikkTSpace for well-behaved UVs; exporters should supply tangents for baked maps.
    std::vector<Vec3> tan(mesh.vertices.size()), bitan(mesh.vertices.size());
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const std::uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        const Vertex3D &va = mesh.vertices[a], &vb = mesh.vertices[b], &vc = mesh.vertices[c];
        const Vec3 e1 = vb.position - va.position, e2 = vc.position - va.position;
        const Vec2 d1 = vb.uv - va.uv, d2 = vc.uv - va.uv;
        const float det = d1.x * d2.y - d2.x * d1.y;
        if (std::fabs(det) < 1e-12f) { continue; }
        const float r = 1.0f / det;
        const Vec3 t = (e1 * d2.y - e2 * d1.y) * r, bt = (e2 * d1.x - e1 * d2.x) * r;
        for (std::uint32_t k : {a, b, c}) { tan[k] += t, bitan[k] += bt; }
    }
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        Vertex3D& v = mesh.vertices[i];
        Vec3 t = (tan[i] - v.normal * Dot(v.normal, tan[i])).Normalized();
        if (t.LengthSquared() < 0.5f) { // no UVs: any vector perpendicular to the normal
            t = Cross(std::fabs(v.normal.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, v.normal).Normalized();
        }
        const float w = Dot(Cross(v.normal, t), bitan[i]) < 0 ? -1.0f : 1.0f;
        v.tangent = {t.x, t.y, t.z, w};
    }
}

MeshData MakeBox(Vec3 size) {
    MeshData m;
    const Vec3 h = size * 0.5f;
    // One face per axis direction: normal, then two in-plane axes (u, v) so that u x v = normal (CCW from outside).
    const Vec3 faces[6][3] = {{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}, {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}}, {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
                              {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}}, {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}}};
    for (const auto& f : faces) {
        const auto base = std::uint32_t(m.vertices.size());
        for (int i = 0; i < 4; ++i) {
            const float su = (i == 1 || i == 2) ? 1.0f : -1.0f, sv = i >= 2 ? 1.0f : -1.0f;
            Vertex3D v;
            v.position = (f[0] + f[1] * su + f[2] * sv) * h;
            v.normal = f[0];
            v.uv = {su * 0.5f + 0.5f, 0.5f - sv * 0.5f};
            m.vertices.push_back(v);
        }
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    FinishMesh(m);
    return m;
}

MeshData MakeSphere(float radius, int segments, int rings) {
    MeshData m;
    segments = std::max(segments, 3), rings = std::max(rings, 2);
    for (int r = 0; r <= rings; ++r) {
        const float phi = kPi * float(r) / float(rings); // 0 at the top
        for (int s = 0; s <= segments; ++s) {
            const float theta = kTau * float(s) / float(segments);
            Vertex3D v;
            v.normal = {std::sin(phi) * std::sin(theta), std::cos(phi), std::sin(phi) * std::cos(theta)};
            v.position = v.normal * radius;
            v.uv = {float(s) / float(segments), float(r) / float(rings)};
            m.vertices.push_back(v);
        }
    }
    const auto row = std::uint32_t(segments + 1);
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            const std::uint32_t a = std::uint32_t(r) * row + std::uint32_t(s), b = a + row;
            m.indices.insert(m.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    FinishMesh(m);
    return m;
}

MeshData MakePlane(Vec2 size, Vec2 uvRepeat) {
    MeshData m;
    const Vec2 h = size * 0.5f;
    const Vec2 corners[4] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}}; // x, z (z towards the viewer = +1)
    for (const Vec2& c : corners) {
        Vertex3D v;
        v.position = {c.x * h.x, 0, c.y * h.y};
        v.normal = {0, 1, 0};
        v.uv = {(c.x * 0.5f + 0.5f) * uvRepeat.x, (0.5f - c.y * 0.5f) * uvRepeat.y};
        m.vertices.push_back(v);
    }
    m.indices = {0, 1, 2, 0, 2, 3};
    FinishMesh(m);
    return m;
}

Camera3D Camera3D::LookAt(Vec3 eye, Vec3 target, float fovY) {
    Camera3D c;
    c.position = eye;
    c.fovY = fovY;
    // Rotation whose -Z points at the target: the inverse of the LookAt view matrix's rotation part.
    const Mat4 view = Mat4::LookAt(eye, target);
    const Vec3 x{view.m[0][0], view.m[1][0], view.m[2][0]}, y{view.m[0][1], view.m[1][1], view.m[2][1]}, z{view.m[0][2], view.m[1][2], view.m[2][2]};
    const float trace = x.x + y.y + z.z;
    Quat q;
    if (trace > 0) {
        const float s = std::sqrt(trace + 1.0f) * 2;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(1.0f + x.x - y.y - z.z) * 2;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(1.0f + y.y - x.x - z.z) * 2;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(1.0f + z.z - x.x - y.y) * 2;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    c.rotation = q.Normalized();
    return c;
}

} // namespace macro

namespace macro {

MeshData SimplifyMesh(const MeshData& mesh, float cellSize) {
    // Vertex clustering: every vertex goes to its grid cell; the first vertex seen in a cell represents it.
    MeshData out;
    out.skinned = mesh.skinned;
    const float inv = 1.0f / std::max(cellSize, 1e-6f);
    std::unordered_map<std::uint64_t, std::uint32_t> cells;
    std::vector<std::uint32_t> remap(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 p = mesh.vertices[i].position;
        auto cell = [&](float v) { return std::uint64_t(std::int64_t(std::floor(v * inv)) & 0x1FFFFF); }; // 21 bits per axis
        const std::uint64_t key = cell(p.x) | cell(p.y) << 21 | cell(p.z) << 42;
        auto [it, added] = cells.try_emplace(key, std::uint32_t(out.vertices.size()));
        if (added) {
            out.vertices.push_back(mesh.vertices[i]);
            out.vertices.back().tangent = {1, 0, 0, 1}; // recomputed by FinishMesh
        }
        remap[i] = it->second;
    }
    for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const std::uint32_t a = remap[mesh.indices[t]], b = remap[mesh.indices[t + 1]], c = remap[mesh.indices[t + 2]];
        if (a != b && b != c && a != c) { out.indices.insert(out.indices.end(), {a, b, c}); }
    }
    FinishMesh(out);
    return out;
}

} // namespace macro
