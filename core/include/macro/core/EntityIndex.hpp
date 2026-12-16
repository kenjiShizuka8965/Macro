#pragma once
// Spatial index of entities by bounding box: "what is near here / in view / under this ray" without testing every
// entity. Over Bvh: moves refit the tree (cheap), adds / removes rebuild it at the next query, and so does a refit
// tree that has grown loose (Quality > 2). Good for hundreds to tens of thousands of entities; call Set every frame
// for the movers only.
//
//     EntityIndex index;
//     index.Set(car, bounds);                          // add or move
//     index.Query(Aabb{p - r, p + r}, [&](Entity e) { ... });
//     index.Nearest(p, maxDistance);                   // closest box (e.g. "interact with")
#include <cmath>
#include <unordered_map>
#include <vector>

#include "macro/core/Bvh.hpp"
#include "macro/core/Ecs.hpp"

namespace macro {

class EntityIndex {
public:
    void Set(Entity e, const Aabb& box) {
        const auto key = Key(e);
        if (auto it = m_slots.find(key); it != m_slots.end()) {
            m_boxes[it->second] = box;
            m_moved = true;
            return;
        }
        m_slots.emplace(key, std::uint32_t(m_entities.size()));
        m_entities.push_back(e), m_boxes.push_back(box);
        m_rebuild = true;
    }
    void Remove(Entity e) {
        const auto it = m_slots.find(Key(e));
        if (it == m_slots.end()) { return; }
        const std::uint32_t slot = it->second, last = std::uint32_t(m_entities.size() - 1);
        if (slot != last) { // move the last one into the hole
            m_entities[slot] = m_entities[last], m_boxes[slot] = m_boxes[last];
            m_slots[Key(m_entities[slot])] = slot;
        }
        m_entities.pop_back(), m_boxes.pop_back();
        m_slots.erase(it);
        m_rebuild = true;
    }
    void Clear() { m_slots.clear(), m_entities.clear(), m_boxes.clear(), m_rebuild = true; }
    bool Contains(Entity e) const { return m_slots.count(Key(e)) != 0; }
    std::size_t Size() const { return m_entities.size(); }

    template <typename Fn> void Query(const Aabb& box, Fn&& fn) const {
        Prepare();
        m_bvh.Query(box, [&](std::uint32_t i) { if (Bvh::Overlaps(m_boxes[i], box)) { fn(m_entities[i]); } });
    }
    template <typename Fn> void Query(const Frustum& frustum, Fn&& fn) const {
        Prepare();
        m_bvh.Query(frustum, [&](std::uint32_t i) { fn(m_entities[i]); });
    }
    /// Entities whose box is within `radius` of `centre` (box distance, not just overlap of the sphere's box).
    template <typename Fn> void QuerySphere(Vec3 centre, float radius, Fn&& fn) const {
        Query(Aabb{centre - Vec3{radius, radius, radius}, centre + Vec3{radius, radius, radius}}, [&](Entity e) {
            if (DistanceSquared(m_boxes[m_slots.at(Key(e))], centre) <= radius * radius) { fn(e); }
        });
    }
    /// fn(entity, t) for every box the ray passes through (t = where it enters; unordered).
    template <typename Fn> void Raycast(Vec3 origin, Vec3 direction, float maxT, Fn&& fn) const {
        Prepare();
        m_bvh.Raycast(origin, direction, maxT, [&](std::uint32_t i, float t) { fn(m_entities[i], t); });
    }
    /// The entity whose box is closest to p (distance 0 inside it), within maxDistance; invalid if none.
    Entity Nearest(Vec3 p, float maxDistance) const {
        Entity best{};
        float bestD = maxDistance * maxDistance;
        Query(Aabb{p - Vec3{maxDistance, maxDistance, maxDistance}, p + Vec3{maxDistance, maxDistance, maxDistance}}, [&](Entity e) {
            const float d = DistanceSquared(m_boxes[m_slots.at(Key(e))], p);
            if (d <= bestD) { bestD = d, best = e; }
        });
        return best;
    }
    const Aabb* Bounds(Entity e) const {
        const auto it = m_slots.find(Key(e));
        return it == m_slots.end() ? nullptr : &m_boxes[it->second];
    }

    static float DistanceSquared(const Aabb& b, Vec3 p) {
        const float dx = std::fmax(std::fmax(b.min.x - p.x, 0.0f), p.x - b.max.x);
        const float dy = std::fmax(std::fmax(b.min.y - p.y, 0.0f), p.y - b.max.y);
        const float dz = std::fmax(std::fmax(b.min.z - p.z, 0.0f), p.z - b.max.z);
        return dx * dx + dy * dy + dz * dz;
    }

private:
    static std::uint64_t Key(Entity e) { return (std::uint64_t(e.generation) << 32) | e.index; }
    void Prepare() const {
        if (m_rebuild) { m_bvh.Build(m_boxes), m_rebuild = m_moved = false; }
        else if (m_moved) {
            m_bvh.Refit(m_boxes), m_moved = false;
            if (m_bvh.Quality() > 2.0f) { m_bvh.Build(m_boxes); }
        }
    }
    std::unordered_map<std::uint64_t, std::uint32_t> m_slots;
    std::vector<Entity> m_entities;
    std::vector<Aabb> m_boxes;
    mutable Bvh m_bvh;
    mutable bool m_rebuild = true, m_moved = false;
};

} // namespace macro
