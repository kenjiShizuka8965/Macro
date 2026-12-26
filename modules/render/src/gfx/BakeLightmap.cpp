#include "macro/render/BakeLightmap.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "macro/core/render/Unwrap.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/Lightmap.hpp"

namespace macro {

LightmapBakeResult BakeSceneLightmap(std::span<const LightmapBakeMesh> meshes, std::span<const Light3D> lights, const LightmapBakeSettings& settings, IJobSystem* jobs) {
    LightmapBakeResult out;
    // All triangles in world space, one list (faces stay in mesh order: mesh m owns a contiguous range).
    std::vector<Vec3> positions, normals;
    std::vector<std::uint32_t> indices, faceStart{0};
    std::vector<Vec3> faceAlbedo;
    std::vector<Vec2> materialUv;
    std::vector<int> faceTexture;
    gfx::lib::LightmapScene scene;
    std::vector<std::uint32_t> vertexStart;
    for (const LightmapBakeMesh& m : meshes) {
        vertexStart.push_back(std::uint32_t(positions.size()));
        if (m.mesh && m.mesh->topology == MeshData::Topology::Triangles) {
            const MeshData& d = *m.mesh;
            const std::uint32_t base = std::uint32_t(positions.size());
            for (const Vertex3D& v : d.vertices) { positions.push_back(m.world.TransformPoint(v.position)), normals.push_back(m.world.TransformDirection(v.normal).Normalized()), materialUv.push_back(v.uv); }
            int texture = -1;
            if (m.albedoTexels && m.albedoWidth && m.albedoHeight) {
                texture = int(scene.textures.size());
                scene.textures.push_back({m.albedoWidth, m.albedoHeight, std::vector<float>(m.albedoTexels, m.albedoTexels + std::size_t(m.albedoWidth) * m.albedoHeight * 4)});
            }
            const std::size_t corners = d.indices.empty() ? d.vertices.size() / 3 * 3 : d.indices.size() / 3 * 3;
            for (std::size_t c = 0; c < corners; ++c) { indices.push_back(base + (d.indices.empty() ? std::uint32_t(c) : d.indices[c])); }
            faceAlbedo.insert(faceAlbedo.end(), corners / 3, m.albedo);
            faceTexture.insert(faceTexture.end(), corners / 3, texture);
        }
        faceStart.push_back(std::uint32_t(indices.size() / 3));
    }
    UnwrapOptions uo;
    uo.resolution = settings.resolution, uo.padding = settings.padding;
    const UnwrapResult u = Unwrap(positions, indices, uo);
    if (!u.ok) { return out; }
    // The bake, on the merged scene.
    scene.indices = u.indices, scene.uv = u.uv, scene.albedo = faceAlbedo, scene.texture = faceTexture;
    for (std::uint32_t v : u.vertexOf) { scene.positions.push_back(positions[v]), scene.normals.push_back(normals[v]), scene.materialUv.push_back(materialUv[v]); }
    std::vector<gfx::lib::LightmapLight> baked;
    for (const Light3D& l : lights) {
        gfx::lib::LightmapLight b;
        b.kind = l.type == Light3D::Type::Directional ? gfx::lib::LightmapLight::Kind::Directional : l.type == Light3D::Type::Spot ? gfx::lib::LightmapLight::Kind::Spot : gfx::lib::LightmapLight::Kind::Point;
        b.position = l.position, b.direction = l.direction;
        auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }; // (the renderer decodes light colours)
        b.colour = Vec3{lin(l.color.r), lin(l.color.g), lin(l.color.b)} * l.intensity;
        b.range = l.type == Light3D::Type::Directional ? 0.0f : l.range;
        b.spotCos = std::cos(l.outerCone), b.spotSoftCos = std::cos(l.innerCone);
        baked.push_back(b);
    }
    gfx::Renderer renderer(jobs, gfx::CompileOptions{});
    gfx::lib::LightmapOptions o;
    o.resolution = settings.resolution, o.bounces = settings.bounces, o.rays = settings.rays, o.sky = settings.sky;
    const gfx::lib::Lightmap map = gfx::lib::BakeLightmap(renderer, scene, baked, o);
    // Each mesh: its faces' new vertices (copies of its own, lightmapUv set), indices renumbered.
    for (std::size_t mi = 0; mi < meshes.size(); ++mi) {
        MeshData* d = meshes[mi].mesh;
        if (!d || d->topology != MeshData::Topology::Triangles) { continue; }
        std::unordered_map<std::uint32_t, std::uint32_t> local;
        std::vector<Vertex3D> vertices;
        std::vector<std::uint32_t> idx;
        for (std::uint32_t f = faceStart[mi]; f < faceStart[mi + 1]; ++f) {
            for (int c = 0; c < 3; ++c) {
                const std::uint32_t nv = u.indices[f * 3 + std::uint32_t(c)];
                auto [it, fresh] = local.try_emplace(nv, std::uint32_t(vertices.size()));
                if (fresh) {
                    Vertex3D v = d->vertices[u.vertexOf[nv] - vertexStart[mi]];
                    v.lightmapUv = PackLightmapUv(u.uv[nv]);
                    vertices.push_back(v);
                }
                idx.push_back(it->second);
            }
        }
        d->vertices = std::move(vertices), d->indices = std::move(idx), d->bounds = {};
    }
    out.width = map.width, out.height = map.height, out.rgba = map.irradiance, out.charts = u.charts, out.texels = map.texels, out.ok = true;
    return out;
}

} // namespace macro
