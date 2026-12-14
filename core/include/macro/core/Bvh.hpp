#pragma once
// Bounding volume hierarchy over boxes: frustum, box and ray queries in O(log n) instead of testing every box.
// Plain core utility (no interface): the 3D scene, picking and broad phases use it.

#include <cstdint>
#include <cmath>
#include <span>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro {

class Bvh {
public:
    /// Builds the tree over `boxes` (item i = boxes[i]); empty boxes are never returned by queries.
    void Build(std::span<const Aabb> boxes);
    /// Updates the boxes of the same items without changing the tree (cheap; queries stay correct, but the tree
    /// gets looser as items move far: rebuild when Quality() rises well above 1).
    void Refit(std::span<const Aabb> boxes);
    /// Sum of node surface areas now / at the last Build (1 = as built).
    float Quality() const;
    std::size_t ItemCount() const { return m_items.size(); }

    /// fn(item) for every item whose box may intersect the frustum.
    template <typename Fn> void Query(const Frustum& frustum, Fn&& fn) const {
        Walk([&](const Aabb& b) { return frustum.Intersects(b); }, fn);
    }
    /// fn(item) for every item whose box overlaps `box`.
    template <typename Fn> void Query(const Aabb& box, Fn&& fn) const {
        Walk([&](const Aabb& b) { return Overlaps(b, box); }, fn);
    }
    /// fn(item, tEnter) for every item whose box the ray (origin + t * direction, 0 <= t <= maxT) passes through.
    template <typename Fn> void Raycast(Vec3 origin, Vec3 direction, float maxT, Fn&& fn) const {
        const Vec3 inv = SafeInverse(direction);
        float t = 0.0f;
        Walk([&](const Aabb& b) { return RayHits(b, origin, inv, maxT, t); }, [&](std::uint32_t item) { fn(item, t); }); // t: the item's
    }

    static bool Overlaps(const Aabb& a, const Aabb& b) {
        return !a.Empty() && !b.Empty() && a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y &&
               a.min.z <= b.max.z && b.min.z <= a.max.z;
    }
    /// 1 / direction with zero components made tiny but finite (fast-math builds assume no infinities).
    static Vec3 SafeInverse(Vec3 d) {
        auto r = [](float v) { return 1.0f / (std::fabs(v) < 1e-20f ? (v < 0 ? -1e-20f : 1e-20f) : v); };
        return {r(d.x), r(d.y), r(d.z)};
    }
    /// Slab test (`inv` from SafeInverse); `t` = where the ray enters the box.
    static bool RayHits(const Aabb& b, Vec3 origin, Vec3 inv, float maxT, float& t);

private:
    struct Node {
        Aabb box;
        std::uint32_t first = 0, count = 0; // leaf: items [first, first + count); inner: count 0, children first, first + 1
    };
    template <typename Test, typename Fn> void Walk(Test&& test, Fn&& fn) const {
        if (m_nodes.empty()) { return; }
        std::uint32_t stack[64], top = 0;
        stack[top++] = 0;
        while (top) {
            const Node& n = m_nodes[stack[--top]];
            if (!test(n.box)) { continue; }
            if (n.count) {
                for (std::uint32_t i = n.first; i < n.first + n.count; ++i) {
                    if (!m_boxes[m_items[i]].Empty() && test(m_boxes[m_items[i]])) { fn(m_items[i]); }
                }
            } else if (top + 2 <= 64) {
                stack[top++] = n.first, stack[top++] = n.first + 1;
            }
        }
    }
    std::uint32_t Split(std::uint32_t node, std::uint32_t first, std::uint32_t count, int depth);
    float Area() const;

    std::vector<Node> m_nodes;
    std::vector<std::uint32_t> m_items; // item indices, grouped by leaf
    std::vector<Aabb> m_boxes;          // by item
    float m_builtArea = 0.0f;
};

} // namespace macro
