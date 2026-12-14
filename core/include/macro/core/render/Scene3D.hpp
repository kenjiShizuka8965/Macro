#pragma once
// A retained set of static or slow-moving 3D objects, kept in a BVH: each view submits only what it can see.
//
//   Scene3D scene;
//   const auto rock = scene.Add(rockMesh, rockMaterial, world, rockData.bounds);
//   r3.BeginView(target, camera, clear);
//   scene.Draw(r3, camera.Projection(aspect) * camera.View()); // or a light's frustum, an XR eye's ...
//   r3.EndView();
//
// Plain frontend code over IRenderer3D (no backend). Objects outside the frustum are not submitted, so they cast no
// shadows into it: pass a frustum that also covers the shadow casters when that matters (DrawAll skips the test).

#include <cstdint>
#include <optional>
#include <vector>

#include "macro/core/Bvh.hpp"
#include "macro/core/render/Render3D.hpp"

namespace macro {

class Scene3D {
public:
    struct ObjectId {
        std::uint32_t value = 0; // 0 = none
        bool IsValid() const { return value != 0; }
    };
    struct Hit {
        ObjectId object;
        float distance = 0.0f; // along the ray, to the object's bounds
    };

    /// `localBounds`: the mesh's bounds (MeshData::bounds).
    ObjectId Add(MeshId mesh, const Material3D& material, const Mat4& world, const Aabb& localBounds);
    void Remove(ObjectId id);
    void SetTransform(ObjectId id, const Mat4& world);
    void SetMaterial(ObjectId id, const Material3D& material);
    void SetVisible(ObjectId id, bool visible);
    std::size_t Count() const { return m_live; }

    /// Submits the visible objects whose bounds intersect `viewProjection`'s frustum; returns how many.
    std::uint32_t Draw(IRenderer3D& renderer, const Mat4& viewProjection);
    std::uint32_t DrawAll(IRenderer3D& renderer);
    /// The nearest object whose bounds the ray hits (bounds only: refine with a physics or mesh test if needed).
    std::optional<Hit> Raycast(Vec3 origin, Vec3 direction, float maxDistance = 1e30f);
    /// Every visible object whose bounds overlap `box`.
    std::vector<ObjectId> Overlapping(const Aabb& box);

private:
    struct Object {
        MeshId mesh{};
        Material3D material{};
        Mat4 world{};
        Aabb localBounds{};
        bool live = false, visible = true;
    };
    void Update(); // rebuilds or refits the BVH when objects changed
    Aabb WorldBounds(const Object& o) const { return o.live && o.visible ? o.localBounds.Transformed(o.world) : Aabb{}; }

    std::vector<Object> m_objects; // slot = id - 1
    std::vector<std::uint32_t> m_free;
    std::vector<Aabb> m_boxes;
    Bvh m_bvh;
    std::size_t m_live = 0;
    bool m_rebuild = false, m_refit = false;
};

} // namespace macro
