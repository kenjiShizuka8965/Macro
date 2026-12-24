#include "macro/render/BakeAo.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/RayTracing.hpp"

namespace macro {

std::size_t BakeVertexAo(std::span<const AoBakeMesh> meshes, const AoBakeSettings& settings, IJobSystem* jobs) {
    std::vector<Vec3> triangles, points, normals;
    for (const AoBakeMesh& m : meshes) {
        if (!m.mesh || m.mesh->topology != MeshData::Topology::Triangles) { continue; }
        const MeshData& d = *m.mesh;
        const std::size_t corners = d.indices.empty() ? d.vertices.size() / 3 * 3 : d.indices.size() / 3 * 3;
        for (std::size_t c = 0; c < corners; ++c) {
            const std::size_t i = d.indices.empty() ? c : d.indices[c];
            if (i < d.vertices.size()) { triangles.push_back(m.world.TransformPoint(d.vertices[i].position)); }
        }
        if (!m.receives) { continue; }
        for (const Vertex3D& v : d.vertices) {
            points.push_back(m.world.TransformPoint(v.position));
            normals.push_back(m.world.TransformDirection(v.normal));
        }
    }
    if (points.empty() || triangles.size() < 3) { return 0; }
    triangles.resize(triangles.size() / 3 * 3);
    const gfx::RtScene scene = gfx::RtScene::Build(triangles);
    gfx::Renderer renderer(jobs, gfx::CompileOptions{});
    const std::vector<float> ao = gfx::BakeAo(renderer, scene, points, normals, std::max(settings.rays, 1u), settings.radius);
    const float strength = std::clamp(settings.strength, 0.0f, 1.0f);
    std::size_t at = 0;
    for (const AoBakeMesh& m : meshes) {
        if (!m.mesh || m.mesh->topology != MeshData::Topology::Triangles || !m.receives) { continue; }
        for (Vertex3D& v : m.mesh->vertices) {
            const float k = 1.0f - strength * (1.0f - (at < ao.size() ? ao[at] : 1.0f));
            ++at;
            auto scale = [k](std::uint32_t c, int shift) { return std::uint32_t(std::lround(float((c >> shift) & 255u) * k)) << shift; };
            v.color = scale(v.color, 0) | scale(v.color, 8) | scale(v.color, 16) | (v.color & 0xFF000000u);
        }
    }
    return at;
}

} // namespace macro
