#include "macro/core/Bvh.hpp"

#include <algorithm>
#include <cmath>

namespace macro {

namespace {

constexpr std::uint32_t kLeafItems = 4;
constexpr int kMaxDepth = 40; // keeps the query stack (64) safe

float SurfaceArea(const Aabb& b) {
    if (b.Empty()) { return 0.0f; }
    const Vec3 d = b.max - b.min;
    return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
}

} // namespace

void Bvh::Build(std::span<const Aabb> boxes) {
    m_boxes.assign(boxes.begin(), boxes.end());
    m_items.resize(m_boxes.size());
    for (std::uint32_t i = 0; i < m_items.size(); ++i) { m_items[i] = i; }
    m_nodes.clear();
    if (m_boxes.empty()) { m_builtArea = 0; return; }
    m_nodes.reserve(m_boxes.size() / 2 + 1);
    m_nodes.push_back({});
    Split(0, 0, std::uint32_t(m_items.size()), 0);
    m_builtArea = Area();
}

/// Node `node` gets items [first, first + count): its box, then either a leaf or a median split on the longest axis
/// of the item centres (simple and good enough for scenes; a SAH split would make tighter trees).
std::uint32_t Bvh::Split(std::uint32_t node, std::uint32_t first, std::uint32_t count, int depth) {
    Aabb box, centres;
    for (std::uint32_t i = first; i < first + count; ++i) {
        box.Add(m_boxes[m_items[i]]);
        if (!m_boxes[m_items[i]].Empty()) { centres.Add(m_boxes[m_items[i]].Center()); }
    }
    m_nodes[node].box = box;
    if (count <= kLeafItems || depth >= kMaxDepth || centres.Empty()) {
        m_nodes[node].first = first, m_nodes[node].count = count;
        return node;
    }
    const Vec3 size = centres.max - centres.min;
    const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
    const auto key = [&](std::uint32_t item) { const Vec3 c = m_boxes[item].Center(); return axis == 0 ? c.x : axis == 1 ? c.y : c.z; };
    const std::uint32_t half = count / 2;
    std::nth_element(m_items.begin() + first, m_items.begin() + first + half, m_items.begin() + first + count,
                     [&](std::uint32_t a, std::uint32_t b) { return key(a) < key(b); });
    const std::uint32_t children = std::uint32_t(m_nodes.size());
    m_nodes.push_back({}), m_nodes.push_back({});
    m_nodes[node].first = children, m_nodes[node].count = 0;
    Split(children, first, half, depth + 1);
    Split(children + 1, first + half, count - half, depth + 1);
    return node;
}

void Bvh::Refit(std::span<const Aabb> boxes) {
    if (boxes.size() != m_boxes.size()) { Build(boxes); return; }
    std::copy(boxes.begin(), boxes.end(), m_boxes.begin());
    // Children always come after their parent, so a backwards pass sees children first.
    for (std::size_t n = m_nodes.size(); n-- > 0;) {
        Node& node = m_nodes[n];
        Aabb box;
        if (node.count) {
            for (std::uint32_t i = node.first; i < node.first + node.count; ++i) { box.Add(m_boxes[m_items[i]]); }
        } else {
            box.Add(m_nodes[node.first].box), box.Add(m_nodes[node.first + 1].box);
        }
        node.box = box;
    }
}

float Bvh::Area() const {
    float a = 0.0f;
    for (const Node& n : m_nodes) { a += SurfaceArea(n.box); }
    return a;
}

float Bvh::Quality() const { return m_builtArea > 0.0f ? Area() / m_builtArea : 1.0f; }

bool Bvh::RayHits(const Aabb& b, Vec3 origin, Vec3 inv, float maxT, float& t) {
    if (b.Empty()) { return false; }
    float t0 = 0.0f, t1 = maxT;
    const float o[3] = {origin.x, origin.y, origin.z}, iv[3] = {inv.x, inv.y, inv.z};
    const float lo[3] = {b.min.x, b.min.y, b.min.z}, hi[3] = {b.max.x, b.max.y, b.max.z};
    for (int a = 0; a < 3; ++a) {
        float tn = (lo[a] - o[a]) * iv[a], tf = (hi[a] - o[a]) * iv[a];
        if (tn > tf) { std::swap(tn, tf); }
        t0 = std::max(t0, tn), t1 = std::min(t1, tf);
        if (t0 > t1) { return false; }
    }
    t = t0;
    return true;
}

} // namespace macro
