#include "macro/core/render/Scene3D.hpp"

namespace macro {

Scene3D::ObjectId Scene3D::Add(MeshId mesh, const Material3D& material, const Mat4& world, const Aabb& localBounds) {
    std::uint32_t slot;
    if (!m_free.empty()) {
        slot = m_free.back(), m_free.pop_back();
    } else {
        slot = std::uint32_t(m_objects.size()), m_objects.emplace_back();
    }
    m_objects[slot] = Object{mesh, material, world, localBounds, true, true};
    ++m_live, m_rebuild = true;
    return ObjectId{slot + 1};
}

void Scene3D::Remove(ObjectId id) {
    if (!id.IsValid() || id.value > m_objects.size() || !m_objects[id.value - 1].live) { return; }
    m_objects[id.value - 1].live = false;
    m_free.push_back(id.value - 1);
    --m_live, m_refit = true; // its box becomes empty: never returned
}

void Scene3D::SetTransform(ObjectId id, const Mat4& world) {
    if (id.IsValid() && id.value <= m_objects.size()) { m_objects[id.value - 1].world = world, m_refit = true; }
}

void Scene3D::SetMaterial(ObjectId id, const Material3D& material) {
    if (id.IsValid() && id.value <= m_objects.size()) { m_objects[id.value - 1].material = material; }
}

void Scene3D::SetVisible(ObjectId id, bool visible) {
    if (id.IsValid() && id.value <= m_objects.size()) { m_objects[id.value - 1].visible = visible, m_refit = true; }
}

void Scene3D::Update() {
    if (!m_rebuild && !m_refit) { return; }
    m_boxes.resize(m_objects.size());
    for (std::size_t i = 0; i < m_objects.size(); ++i) { m_boxes[i] = WorldBounds(m_objects[i]); }
    // Moving objects loosen the tree: rebuild once it is twice as loose as when built.
    if (m_rebuild || m_bvh.ItemCount() != m_boxes.size()) {
        m_bvh.Build(m_boxes);
    } else {
        m_bvh.Refit(m_boxes);
        if (m_bvh.Quality() > 2.0f) { m_bvh.Build(m_boxes); }
    }
    m_rebuild = m_refit = false;
}

std::uint32_t Scene3D::Draw(IRenderer3D& renderer, const Mat4& viewProjection) {
    Update();
    std::uint32_t n = 0;
    m_bvh.Query(Frustum::FromMatrix(viewProjection), [&](std::uint32_t i) {
        const Object& o = m_objects[i];
        renderer.Draw(o.mesh, o.material, o.world), ++n;
    });
    return n;
}

std::uint32_t Scene3D::DrawAll(IRenderer3D& renderer) {
    std::uint32_t n = 0;
    for (const Object& o : m_objects) {
        if (o.live && o.visible) { renderer.Draw(o.mesh, o.material, o.world), ++n; }
    }
    return n;
}

std::optional<Scene3D::Hit> Scene3D::Raycast(Vec3 origin, Vec3 direction, float maxDistance) {
    Update();
    const float length = direction.Length();
    if (length <= 0.0f) { return std::nullopt; }
    const Vec3 dir = direction * (1.0f / length);
    std::optional<Hit> best;
    m_bvh.Raycast(origin, dir, maxDistance, [&](std::uint32_t i, float t) {
        if (!best || t < best->distance) { best = Hit{ObjectId{i + 1}, t}; }
    });
    return best;
}

std::vector<Scene3D::ObjectId> Scene3D::Overlapping(const Aabb& box) {
    Update();
    std::vector<ObjectId> out;
    m_bvh.Query(box, [&](std::uint32_t i) { out.push_back(ObjectId{i + 1}); });
    return out;
}

} // namespace macro
