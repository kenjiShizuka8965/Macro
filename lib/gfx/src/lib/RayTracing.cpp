// Compute ray tracing (RayTracing.hpp): binned-SAH BVH build, depth-first flattening with miss links, and the
// stackless traversal kernel (Möller-Trumbore triangle tests, 4 per leaf unrolled).
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/lib/RayTracing.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <functional>

namespace macro::gfx {

using namespace lib; // (gfx standard library helpers)

namespace {

struct BuildTri { Aabb box; Vec3 centre; std::uint32_t index; };
struct BuildNode { Aabb box; int left = -1, right = -1; std::uint32_t first = 0, count = 0; };


float Area(const Aabb& b) {
    if (b.Empty()) { return 0.0f; }
    const Vec3 d = b.max - b.min;
    return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
}

} // namespace

RtScene RtScene::Build(std::span<const Vec3> positions, std::span<const std::uint32_t> indices) {
    RtScene out;
    const std::size_t triCount = (indices.empty() ? positions.size() : indices.size()) / 3;
    auto vertex = [&](std::size_t t, int c) {
        const std::size_t i = indices.empty() ? t * 3 + std::size_t(c) : indices[t * 3 + std::size_t(c)];
        return i < positions.size() ? positions[i] : Vec3{};
    };
    std::vector<BuildTri> tris(triCount);
    for (std::size_t t = 0; t < triCount; ++t) {
        Aabb b;
        for (int c = 0; c < 3; ++c) { b.Add(vertex(t, c)); }
        tris[t] = {b, b.Center(), std::uint32_t(t)};
    }
    std::vector<BuildNode> nodes;
    std::uint32_t maxDepth = 0;
    // Binned SAH (12 bins per axis); leaves of at most 4 triangles (the traversal tests 4 unrolled).
    std::function<int(std::uint32_t, std::uint32_t, std::uint32_t)> build = [&](std::uint32_t first, std::uint32_t count, std::uint32_t depth) -> int {
        maxDepth = std::max(maxDepth, depth);
        BuildNode node;
        Aabb centres;
        for (std::uint32_t i = first; i < first + count; ++i) { node.box.Add(tris[i].box.min), node.box.Add(tris[i].box.max), centres.Add(tris[i].centre); }
        const int id = int(nodes.size());
        nodes.push_back(node);
        if (count <= 4 || depth > 60) {
            nodes[std::size_t(id)].first = first, nodes[std::size_t(id)].count = count;
            if (count > 4) { nodes[std::size_t(id)].count = 4; } // (pathological depth: truncated, never in practice)
            return id;
        }
        constexpr int kBins = 12;
        float bestCost = 1e30f;
        int bestAxis = -1, bestSplit = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const float lo = (&centres.min.x)[axis], hi = (&centres.max.x)[axis];
            if (hi - lo < 1e-9f) { continue; }
            std::array<Aabb, kBins> bins;
            std::array<std::uint32_t, kBins> counts{};
            for (std::uint32_t i = first; i < first + count; ++i) {
                const int b = std::min(kBins - 1, int(((&tris[i].centre.x)[axis] - lo) / (hi - lo) * kBins));
                bins[std::size_t(b)].Add(tris[i].box.min), bins[std::size_t(b)].Add(tris[i].box.max), ++counts[std::size_t(b)];
            }
            for (int split = 1; split < kBins; ++split) {
                Aabb l, r;
                std::uint32_t nl = 0, nr = 0;
                for (int b = 0; b < split; ++b) { if (counts[std::size_t(b)]) { l.Add(bins[std::size_t(b)].min), l.Add(bins[std::size_t(b)].max), nl += counts[std::size_t(b)]; } }
                for (int b = split; b < kBins; ++b) { if (counts[std::size_t(b)]) { r.Add(bins[std::size_t(b)].min), r.Add(bins[std::size_t(b)].max), nr += counts[std::size_t(b)]; } }
                const float cost = Area(l) * float(nl) + Area(r) * float(nr);
                if (nl && nr && cost < bestCost) { bestCost = cost, bestAxis = axis, bestSplit = split; }
            }
        }
        std::uint32_t mid = first + count / 2;
        if (bestAxis >= 0) {
            const float lo = (&centres.min.x)[bestAxis], hi = (&centres.max.x)[bestAxis];
            auto it = std::partition(tris.begin() + first, tris.begin() + first + count, [&](const BuildTri& t) {
                return std::min(kBins - 1, int(((&t.centre.x)[bestAxis] - lo) / (hi - lo) * kBins)) < bestSplit;
            });
            mid = std::uint32_t(it - tris.begin());
            if (mid == first || mid == first + count) { mid = first + count / 2; }
        }
        const int l = build(first, mid - first, depth + 1), r = build(mid, first + count - mid, depth + 1);
        nodes[std::size_t(id)].left = l, nodes[std::size_t(id)].right = r;
        return id;
    };
    if (triCount) { build(0, std::uint32_t(triCount), 0); }
    // Depth-first flattening: an inner node's first child follows it; miss = the node after its subtree.
    std::vector<std::uint32_t> order;
    std::vector<std::uint32_t> miss;
    std::function<void(int)> flatten = [&](int n) {
        const std::uint32_t at = std::uint32_t(order.size());
        order.push_back(std::uint32_t(n)), miss.push_back(0);
        if (nodes[std::size_t(n)].left >= 0) { flatten(nodes[std::size_t(n)].left), flatten(nodes[std::size_t(n)].right); }
        miss[at] = std::uint32_t(order.size());
    };
    if (!nodes.empty()) { flatten(0); }
    auto bits = [](float f) { return std::bit_cast<std::uint32_t>(f); };
    out.nodes.reserve(order.size() * 8);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const BuildNode& n = nodes[order[i]];
        std::uint32_t info = 0;
        if (n.left < 0) { // leaf: its triangles go to the triangle list now
            info = std::uint32_t(out.triangles.size() / 12) << 3 | n.count;
            for (std::uint32_t t = n.first; t < n.first + n.count; ++t) {
                const std::size_t src = tris[t].index;
                const Vec3 v0 = vertex(src, 0), e1 = vertex(src, 1) - v0, e2 = vertex(src, 2) - v0;
                out.triangles.insert(out.triangles.end(), {bits(v0.x), bits(v0.y), bits(v0.z), std::uint32_t(src), bits(e1.x), bits(e1.y), bits(e1.z), 0u,
                                                           bits(e2.x), bits(e2.y), bits(e2.z), 0u});
                const Vec3 v1 = vertex(src, 1), v2 = vertex(src, 2); // (hardware acceleration structures: plain vertices, same order)
                out.vertices.insert(out.vertices.end(), {v0.x, v0.y, v0.z, v1.x, v1.y, v1.z, v2.x, v2.y, v2.z});
            }
        }
        out.nodes.insert(out.nodes.end(), {bits(n.box.min.x), bits(n.box.min.y), bits(n.box.min.z), miss[i], bits(n.box.max.x), bits(n.box.max.y), bits(n.box.max.z), info});
    }
    out.nodeCount = std::uint32_t(order.size()), out.triangleCount = std::uint32_t(triCount), out.depth = maxDepth;
    return out;
}

RtBuffers RtUpload(FrameBuilder& f, std::string_view name, const RtScene& scene, std::uint64_t version) {
    static const std::uint32_t kEmpty[12] = {};
    static const float kEmptyTriangle[9] = {}; // (a degenerate triangle: nothing is ever hit)
    const std::span<const std::uint32_t> nodes = scene.nodes.empty() ? std::span<const std::uint32_t>(kEmpty, 8) : std::span<const std::uint32_t>(scene.nodes);
    const std::span<const std::uint32_t> tris = scene.triangles.empty() ? std::span<const std::uint32_t>(kEmpty, 12) : std::span<const std::uint32_t>(scene.triangles);
    if (f.HardwareRayQuery()) { // "nodes" = the acceleration structure's address; the triangles give original indices
        const std::span<const float> v = scene.vertices.empty() ? std::span<const float>(kEmptyTriangle, 9) : std::span<const float>(scene.vertices);
        return {f.AccelerationStructure(std::string(name) + ".accel", v, version),
                f.Storage(std::string(name) + ".triangles", std::uint32_t(tris.size()), tris, version)};
    }
    return {f.Storage(std::string(name) + ".nodes", std::uint32_t(nodes.size()), nodes, version),
            f.Storage(std::string(name) + ".triangles", std::uint32_t(tris.size()), tris, version)};
}

Expr RtTrace(KernelContext& k, int nodes, int triangles, Expr origin, Expr direction, float tMax, bool anyHit, int maxSteps) {
    if (k.HardwareRayQuery()) { // ray query against RtUpload's acceleration structure (same results as the walk below)
        const Expr hit = k.RayQueryHit(k.Load(nodes, Bits(0u)), origin, direction, 1e-5f, tMax, anyHit);
        const Expr found = 1.0f - Less(hit.y(), Expr(0.0f));
        const Expr original = k.LoadWord(triangles, IAdd(IMul(ToInt(Max(hit.y(), Expr(0.0f))), Bits(12u)), Bits(3u))); // v0.w: the index
        return Combine(hit.x(), Select(found, ToFloat(original), Expr(-1.0f)), hit.z(), hit.w());
    }
    const Expr o = Combine(origin.x(), origin.y(), origin.z(), Expr(0.0f)), d = Combine(direction.x(), direction.y(), direction.z(), Expr(0.0f));
    auto safeInv = [](Expr c) { return 1.0f / Select(Less(Abs(c), Expr(1e-20f)), Expr(1e-20f), c); };
    const Expr inv = Combine(safeInv(d.x()), safeInv(d.y()), safeInv(d.z()), Expr(0.0f));
    auto xyz = [](Expr v) { return Combine(v.x(), v.y(), v.z(), Expr(0.0f)); };
    // acc = (node, best t, best triangle, unused). The walk ends when node runs past the tree (miss of the root).
    const Expr result = k.LoopWhile(std::clamp(maxSteps, 1, 4096), Combine(Expr(0.0f), Expr(tMax), Expr(-1.0f), Expr(0.0f)), [&](Expr, Expr acc) {
        const Expr at = IMul(ToInt(acc.x()), Bits(8));
        const Expr lo = k.Load(nodes, at), hi = k.Load(nodes, IAdd(at, Bits(4)));
        const Expr t0 = (xyz(lo) - o) * inv, t1 = (xyz(hi) - o) * inv;
        const Expr tn = Min(t0, t1), tf = Max(t0, t1);
        const Expr tEnter = Max(Max(Max(tn.x(), tn.y()), tn.z()), Expr(0.0f)), tExit = Min(Min(Min(tf.x(), tf.y()), tf.z()), acc.y());
        const Expr hitBox = 1.0f - Less(tExit, tEnter);
        const Expr info = hi.w();
        const Expr count = ToFloat(IAnd(info, Bits(7))), first = IShr(info, Bits(3));
        Expr best = acc.y(), tri = acc.z();
        for (int i = 0; i < 4; ++i) { // the leaf's triangles (count 0 for inner nodes: none tested)
            const Expr active = hitBox * Less(Expr(float(i)), count);
            const Expr ta = IMul(IAdd(first, Bits(std::uint32_t(i))), Bits(12));
            const Expr v0 = k.Load(triangles, ta), e1 = k.Load(triangles, IAdd(ta, Bits(4))), e2 = k.Load(triangles, IAdd(ta, Bits(8)));
            const Expr p = Cross3(d, xyz(e2));
            const Expr det = Dot3(xyz(e1), p);
            const Expr invDet = 1.0f / Select(Less(Abs(det), Expr(1e-12f)), Expr(1e-12f), det);
            const Expr s = o - xyz(v0);
            const Expr u = Dot3(s, p) * invDet;
            const Expr q = Cross3(s, xyz(e1));
            const Expr v = Dot3(d, q) * invDet;
            const Expr t = Dot3(xyz(e2), q) * invDet;
            const Expr ok = active * Less(Expr(1e-12f), Abs(det)) * (1.0f - Less(u, Expr(0.0f))) * (1.0f - Less(v, Expr(0.0f))) * (1.0f - Less(Expr(1.0f), u + v)) *
                            Less(Expr(1e-5f), t) * Less(t, best);
            best = Select(ok, t, best), tri = Select(ok, ToFloat(first) + float(i), tri); // the slot (leaf order)
        }
        const Expr leaf = Less(Expr(0.5f), count);
        const Expr next = Select(hitBox * (1.0f - leaf), acc.x() + 1.0f, ToFloat(lo.w())); // descend into the first child, else skip
        Expr keepGoing = Less(next, ToFloat(k.Load(nodes, Bits(0)).w())); // past the root's miss (= the node count): done
        if (anyHit) { keepGoing = keepGoing * Less(tri, Expr(0.0f)); }
        return std::pair{Combine(next, best, tri, Expr(0.0f)), keepGoing - 0.5f};
    });
    // The best hit's barycentrics and original index (its triangle loaded once more).
    const Expr found = 1.0f - Less(result.z(), Expr(0.0f));
    const Expr ta = IMul(ToInt(Max(result.z(), Expr(0.0f))), Bits(12));
    const Expr v0 = k.Load(triangles, ta), e1 = k.Load(triangles, IAdd(ta, Bits(4))), e2 = k.Load(triangles, IAdd(ta, Bits(8)));
    const Expr p = Cross3(d, xyz(e2));
    const Expr det = Dot3(xyz(e1), p);
    const Expr invDet = 1.0f / Select(Less(Abs(det), Expr(1e-12f)), Expr(1e-12f), det);
    const Expr sv = o - xyz(v0);
    const Expr u = Dot3(sv, p) * invDet, v = Dot3(d, Cross3(sv, xyz(e1))) * invDet;
    return Combine(result.y(), Select(found, ToFloat(v0.w()), Expr(-1.0f)), Select(found, u, Expr(0.0f)), Select(found, v, Expr(0.0f)));
}

} // namespace macro::gfx
