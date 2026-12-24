// Compute ray tracing (RayTracing.hpp): binned-SAH BVH build collapsed to a 4-wide tree, and the traversal kernel:
// ordered descent with a 12-entry stack held in registers (Möller-Trumbore triangle tests, 4 per leaf unrolled).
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
    // Collapse to a 4-wide tree: each inner node takes up to 4 children, opening its largest inner child until
    // there are 4 (or only leaves). Nodes are written breadth-first (a node's index is known when its parent is).
    auto bits = [](float f) { return std::bit_cast<std::uint32_t>(f); };
    auto leafRef = [&](const BuildNode& n) {
        const std::uint32_t first = std::uint32_t(out.triangles.size() / 12);
        for (std::uint32_t t = n.first; t < n.first + n.count; ++t) {
            const std::size_t src = tris[t].index;
            const Vec3 v0 = vertex(src, 0), e1 = vertex(src, 1) - v0, e2 = vertex(src, 2) - v0;
            out.triangles.insert(out.triangles.end(), {bits(v0.x), bits(v0.y), bits(v0.z), std::uint32_t(src), bits(e1.x), bits(e1.y), bits(e1.z), 0u,
                                                       bits(e2.x), bits(e2.y), bits(e2.z), 0u});
            const Vec3 v1 = vertex(src, 1), v2 = vertex(src, 2); // (hardware acceleration structures: plain vertices, same order)
            out.vertices.insert(out.vertices.end(), {v0.x, v0.y, v0.z, v1.x, v1.y, v1.z, v2.x, v2.y, v2.z});
        }
        return -1.0f - float(first * 4 + (std::max(n.count, 1u) - 1)); // (count 0: an empty scene's leaf, never hit)
    };
    std::vector<int> queue; // build nodes whose wide node is written at queue index
    if (!nodes.empty()) { queue.push_back(0); }
    out.nodes.reserve(nodes.size() * 14);
    for (std::size_t q = 0; q < queue.size(); ++q) {
        std::vector<int> kids;
        const BuildNode& root = nodes[std::size_t(queue[q])];
        if (root.left < 0) { kids.push_back(queue[q]); } // (a leaf at the root: one leaf child)
        else { kids = {root.left, root.right}; }
        while (kids.size() < 4) {
            int open = -1;
            float best = -1.0f;
            for (std::size_t i = 0; i < kids.size(); ++i) {
                const BuildNode& n = nodes[std::size_t(kids[i])];
                if (n.left >= 0 && Area(n.box) > best) { best = Area(n.box), open = int(i); }
            }
            if (open < 0) { break; }
            const BuildNode& n = nodes[std::size_t(kids[std::size_t(open)])];
            kids[std::size_t(open)] = n.left, kids.push_back(n.right);
        }
        std::array<std::uint32_t, 28> w{};
        for (int c = 0; c < 4; ++c) {
            Aabb box;
            float ref = 0.0f;
            if (c < int(kids.size())) {
                const BuildNode& n = nodes[std::size_t(kids[std::size_t(c)])];
                box = n.box;
                if (n.left < 0) { ref = leafRef(n); }
                else { ref = float(queue.size()), queue.push_back(kids[std::size_t(c)]); }
            }
            const bool empty = c >= int(kids.size()) || box.Empty();
            const Vec3 lo = empty ? Vec3{1e30f, 1e30f, 1e30f} : box.min, hi = empty ? Vec3{-1e30f, -1e30f, -1e30f} : box.max;
            w[std::size_t(c)] = bits(lo.x), w[std::size_t(4 + c)] = bits(lo.y), w[std::size_t(8 + c)] = bits(lo.z);
            w[std::size_t(12 + c)] = bits(hi.x), w[std::size_t(16 + c)] = bits(hi.y), w[std::size_t(20 + c)] = bits(hi.z);
            w[std::size_t(24 + c)] = bits(empty ? -1.0f : ref);
        }
        out.nodes.insert(out.nodes.end(), w.begin(), w.end());
    }
    out.nodeCount = std::uint32_t(queue.size()), out.triangleCount = std::uint32_t(triCount), out.depth = maxDepth;
    return out;
}

RtBuffers RtUpload(FrameBuilder& f, std::string_view name, const RtScene& scene, std::uint64_t version) {
    static const std::uint32_t kEmpty[12] = {};
    static const float kEmptyTriangle[9] = {}; // (a degenerate triangle: nothing is ever hit)
    static const std::array<std::uint32_t, 28> kEmptyNode = [] { // four empty slots: nothing is ever hit
        std::array<std::uint32_t, 28> w{};
        for (int i = 0; i < 12; ++i) { w[std::size_t(i)] = std::bit_cast<std::uint32_t>(1e30f), w[std::size_t(12 + i)] = std::bit_cast<std::uint32_t>(-1e30f); }
        for (int i = 24; i < 28; ++i) { w[std::size_t(i)] = std::bit_cast<std::uint32_t>(-1.0f); }
        return w;
    }();
    const std::span<const std::uint32_t> nodes = scene.nodes.empty() ? std::span<const std::uint32_t>(kEmptyNode) : std::span<const std::uint32_t>(scene.nodes);
    const std::span<const std::uint32_t> tris = scene.triangles.empty() ? std::span<const std::uint32_t>(kEmpty, 12) : std::span<const std::uint32_t>(scene.triangles);
    if (f.HardwareRayQuery()) { // "nodes" = the acceleration structure's address; the triangles give original indices
        const std::span<const float> v = scene.vertices.empty() ? std::span<const float>(kEmptyTriangle, 9) : std::span<const float>(scene.vertices);
        return {f.AccelerationStructure(std::string(name) + ".accel", v, version),
                f.Storage(std::string(name) + ".triangles", std::uint32_t(tris.size()), tris, version)};
    }
    return {f.Storage(std::string(name) + ".nodes", std::uint32_t(nodes.size()), nodes, version),
            f.Storage(std::string(name) + ".triangles", std::uint32_t(tris.size()), tris, version)};
}

#ifndef MACRO_RT_STACK_REGS
#define MACRO_RT_STACK_REGS 4
#endif
constexpr int kRtStackRegs = MACRO_RT_STACK_REGS;

Expr RtTrace(KernelContext& k, int nodes, int triangles, Expr origin, Expr direction, float tMax, bool anyHit, int maxSteps) {
    if (k.HardwareRayQuery()) { // ray query against RtUpload's acceleration structure (same results as the walk below)
        const Expr hit = k.RayQueryHit(k.Load(nodes, Bits(0u)), origin, direction, 1e-5f, tMax, anyHit);
        const Expr found = 1.0f - Less(hit.y(), Expr(0.0f));
        const Expr original = k.LoadWord(triangles, IAdd(IMul(ToInt(Max(hit.y(), Expr(0.0f))), Bits(12u)), Bits(3u))); // v0.w: the index
        return Combine(hit.x(), Select(found, ToFloat(original), Expr(-1.0f)), hit.z(), hit.w());
    }
    const Expr o = Combine(origin.x(), origin.y(), origin.z(), Expr(0.0f)), d = Combine(direction.x(), direction.y(), direction.z(), Expr(0.0f));
    auto safeInv = [](Expr c) { return 1.0f / Select(Less(Abs(c), Expr(1e-20f)), Expr(1e-20f), c); };
    const Expr ix = safeInv(d.x()), iy = safeInv(d.y()), iz = safeInv(d.z());
    auto xyz = [](Expr v) { return Combine(v.x(), v.y(), v.z(), Expr(0.0f)); };
    // State: (current ref, best t, best triangle slot, stack depth + 16 if entries were lost) and a 12-entry stack in
    // three float4s, top = s[0].x. Refs: >= 0 a wide node, < 0 a leaf (-1 - (first * 4 + count - 1)). Each step
    // either tests a wide node's 4 boxes (the nearest hit child next, the other hits pushed far-first) or a leaf's
    // triangles, then pops. A push past 12 drops the bottom entry; the walk then restarts at the root once the stack
    // runs dry (with the best t found so far: correct, only slower - needs many hit siblings at every level).
    constexpr float kNone = -1e9f;
    constexpr int kRegs = kRtStackRegs;                         // float4s of stack
    constexpr float kCap = float(kRegs * 4), kLost = 64.0f;      // entries; the "entries were lost" flag
    std::vector<Expr> init(std::size_t(kRegs) + 1, Expr(kNone));
    init[0] = Combine(Expr(0.0f), Expr(tMax), Expr(-1.0f), Expr(0.0f));
    const std::vector<Expr> result = k.LoopWhile(std::clamp(maxSteps, 1, 4096), init, [&](Expr, const std::vector<Expr>& acc) {
        const Expr st = acc[0];
        std::vector<Expr> sk(acc.begin() + 1, acc.end());
        const Expr ref = st.x();
        const Expr isLeaf = Less(ref, Expr(0.0f));
        Expr best = st.y(), tri = st.z();
        // ---- a leaf: up to 4 triangles (inactive when this is a wide node)
        const Expr code = Max(-1.0f - ref, Expr(0.0f));
        const Expr firstF = Floor(code * 0.25f);
        const Expr count = (code - firstF * 4.0f + 1.0f) * isLeaf;
        const Expr first = ToInt(firstF);
        for (int i = 0; i < 4; ++i) {
            const Expr active = Less(Expr(float(i)), count);
            const Expr ta = IMul(IAdd(first, Bits(std::uint32_t(i))), Bits(12));
            const Expr v0 = k.Load(triangles, ta), e1 = k.Load(triangles, IAdd(ta, Bits(4))), e2 = k.Load(triangles, IAdd(ta, Bits(8)));
            const Expr p = Cross3(d, xyz(e2));
            const Expr det = Dot3(xyz(e1), p);
            const Expr invDet = 1.0f / Select(Less(Abs(det), Expr(1e-12f)), Expr(1e-12f), det);
            const Expr sv = o - xyz(v0);
            const Expr u = Dot3(sv, p) * invDet;
            const Expr q = Cross3(sv, xyz(e1));
            const Expr v = Dot3(d, q) * invDet;
            const Expr t = Dot3(xyz(e2), q) * invDet;
            const Expr ok = active * Less(Expr(1e-12f), Abs(det)) * (1.0f - Less(u, Expr(0.0f))) * (1.0f - Less(v, Expr(0.0f))) * (1.0f - Less(Expr(1.0f), u + v)) *
                            Less(Expr(1e-5f), t) * Less(t, best);
            best = Select(ok, t, best), tri = Select(ok, firstF + float(i), tri); // the slot (leaf order)
        }
        // ---- a wide node: its 4 child boxes at once (lanes = children)
        const Expr at = IMul(ToInt(Max(ref, Expr(0.0f))), Bits(28));
        auto row = [&](std::uint32_t r) { return k.Load(nodes, IAdd(at, Bits(r * 4))); };
        const Expr tx0 = (row(0) - o.x()) * ix, ty0 = (row(1) - o.y()) * iy, tz0 = (row(2) - o.z()) * iz;
        const Expr tx1 = (row(3) - o.x()) * ix, ty1 = (row(4) - o.y()) * iy, tz1 = (row(5) - o.z()) * iz;
        const Expr refs = row(6);
        const Expr tEnter = Max(Max(Min(tx0, tx1), Min(ty0, ty1)), Max(Min(tz0, tz1), Expr(0.0f)));
        const Expr tExit = Min(Min(Max(tx0, tx1), Max(ty0, ty1)), Min(Max(tz0, tz1), best));
        const Expr hit = (1.0f - Less(tExit, tEnter)) * (1.0f - isLeaf);
        // Sort the 4 (distance, ref) pairs, misses last (5 compare-swaps).
        std::array<Expr, 4> dist = {Select(hit.x(), tEnter.x(), Expr(1e30f)), Select(hit.y(), tEnter.y(), Expr(1e30f)), Select(hit.z(), tEnter.z(), Expr(1e30f)),
                                    Select(hit.w(), tEnter.w(), Expr(1e30f))};
        std::array<Expr, 4> child = {refs.x(), refs.y(), refs.z(), refs.w()};
        auto swap = [&](int a, int b) {
            const Expr c = Less(dist[std::size_t(b)], dist[std::size_t(a)]);
            const Expr da = Select(c, dist[std::size_t(b)], dist[std::size_t(a)]), db = Select(c, dist[std::size_t(a)], dist[std::size_t(b)]);
            const Expr ra = Select(c, child[std::size_t(b)], child[std::size_t(a)]), rb = Select(c, child[std::size_t(a)], child[std::size_t(b)]);
            dist[std::size_t(a)] = da, dist[std::size_t(b)] = db, child[std::size_t(a)] = ra, child[std::size_t(b)] = rb;
        };
        swap(0, 1), swap(2, 3), swap(0, 2), swap(1, 3), swap(1, 2);
        Expr depth = st.w();
        // Push the farther hits (3, 2, 1: the nearest of them ends on top).
        for (int i = 3; i >= 1; --i) {
            const Expr push = Less(dist[std::size_t(i)], Expr(1e29f));
            const Expr n = depth - Floor(depth * (1.0f / kLost)) * kLost; // entries held
            const Expr lost = Less(Expr(kCap - 0.5f), n) * push;          // full: the bottom one goes
            for (int r = kRegs - 1; r >= 0; --r) {
                const Expr in = r == 0 ? child[std::size_t(i)] : sk[std::size_t(r - 1)].w();
                sk[std::size_t(r)] = Select(push, Combine(in, sk[std::size_t(r)].x(), sk[std::size_t(r)].y(), sk[std::size_t(r)].z()), sk[std::size_t(r)]);
            }
            depth = depth + push - lost + Select(lost * (1.0f - Less(Expr(kLost - 0.5f), depth)), Expr(kLost), Expr(0.0f)); // (lost flag set once)
        }
        // Next: the nearest hit child, else pop, else (stack empty) restart if entries were lost, else done.
        const Expr descend = Less(dist[0], Expr(1e29f));
        const Expr n = depth - Floor(depth * (1.0f / kLost)) * kLost;
        const Expr lostFlag = Less(Expr(kLost - 0.5f), depth);
        const Expr canPop = Less(Expr(0.5f), n);
        const Expr pop = (1.0f - descend) * canPop;
        const Expr restart = (1.0f - descend) * (1.0f - canPop) * lostFlag;
        const Expr next = Select(descend, child[0], Select(pop, sk[0].x(), Expr(0.0f)));
        for (int r = 0; r < kRegs; ++r) {
            const Expr in = r + 1 < kRegs ? sk[std::size_t(r + 1)].x() : Expr(kNone);
            sk[std::size_t(r)] = Select(pop, Combine(sk[std::size_t(r)].y(), sk[std::size_t(r)].z(), sk[std::size_t(r)].w(), in), sk[std::size_t(r)]);
        }
        depth = depth - pop - restart * kLost;
        Expr keepGoing = Max(Max(descend, pop), restart);
        if (anyHit) { keepGoing = keepGoing * Less(tri, Expr(0.0f)); }
        std::vector<Expr> out{Combine(next, best, tri, depth)};
        out.insert(out.end(), sk.begin(), sk.end());
        return std::pair{out, keepGoing - 0.5f};
    });
    const Expr resultState = result[0];
    // The best hit's barycentrics and original index (its triangle loaded once more).
    const Expr found = 1.0f - Less(resultState.z(), Expr(0.0f));
    const Expr ta = IMul(ToInt(Max(resultState.z(), Expr(0.0f))), Bits(12));
    const Expr v0 = k.Load(triangles, ta), e1 = k.Load(triangles, IAdd(ta, Bits(4))), e2 = k.Load(triangles, IAdd(ta, Bits(8)));
    const Expr p = Cross3(d, xyz(e2));
    const Expr det = Dot3(xyz(e1), p);
    const Expr invDet = 1.0f / Select(Less(Abs(det), Expr(1e-12f)), Expr(1e-12f), det);
    const Expr sv = o - xyz(v0);
    const Expr u = Dot3(sv, p) * invDet, v = Dot3(d, Cross3(sv, xyz(e1))) * invDet;
    return Combine(resultState.y(), Select(found, ToFloat(v0.w()), Expr(-1.0f)), Select(found, u, Expr(0.0f)), Select(found, v, Expr(0.0f)));
}

std::vector<float> BakeAo(Renderer& renderer, const RtScene& scene, std::span<const Vec3> points, std::span<const Vec3> normals, std::uint32_t rays, float radius) {
    const std::uint32_t n = std::uint32_t(std::min(points.size(), normals.size()));
    std::vector<float> ao(n, 1.0f);
    if (n == 0 || scene.triangleCount == 0 || rays == 0) { return ao; }
    std::vector<std::uint32_t> in(std::size_t(n) * 8);
    for (std::uint32_t i = 0; i < n; ++i) {
        const Vec3 nn = normals[i].Length() > 1e-8f ? normals[i].Normalized() : Vec3{0, 1, 0};
        const float w[8] = {points[i].x, points[i].y, points[i].z, 0.0f, nn.x, nn.y, nn.z, 0.0f};
        for (int k = 0; k < 8; ++k) { in[std::size_t(i) * 8 + std::size_t(k)] = std::bit_cast<std::uint32_t>(w[k]); }
    }
    static std::uint64_t bakes = 0;
    const std::string tag = "bake.ao." + std::to_string(++bakes); // (a new scene each call)
    constexpr std::uint32_t kRow = 1024;
    const std::uint32_t rows = (n + kRow - 1) / kRow;
    FrameBuilder& f = renderer.BeginFrame();
    const RtBuffers bvh = RtUpload(f, tag, scene, 1);
    const StorageBuffer bufs[] = {bvh.nodes, bvh.triangles, f.Storage(tag + ".points", n * 8, in, 1), f.Storage(tag + ".ao", rows * kRow)};
    const float invRays = 1.0f / float(rays);
    f.Compute("bake ao", n, 1, {}, bufs, [n, rays, radius, invRays](KernelContext& k) {
        const Expr i = k.ThreadIndex();
        const Expr at = Select(Less(ToFloat(i), Expr(float(n) - 0.5f)), IMul(i, Bits(8u)), Bits(0xFFFFFFF0u));
        const Expr p = k.Load(2, at), nn = k.Load(2, IAdd(at, Bits(4u)));
        const Expr helper = Select(Less(Abs(nn.y()), Expr(0.99f)), Combine(0.0f, 1.0f, 0.0f, 0.0f), Combine(1.0f, 0.0f, 0.0f, 0.0f));
        const Expr t = Normalize3(Combine(helper.y() * nn.z() - helper.z() * nn.y(), helper.z() * nn.x() - helper.x() * nn.z(), helper.x() * nn.y() - helper.y() * nn.x(), 0.0f));
        const Expr b = Combine(nn.y() * t.z() - nn.z() * t.y(), nn.z() * t.x() - nn.x() * t.z(), nn.x() * t.y() - nn.y() * t.x(), 0.0f);
        const Expr seed = ToFloat(i);
        const Expr h1 = Fract(Sin(seed * 12.9898f) * 43758.5453f), h2 = Fract(Sin(seed * 78.233f) * 43758.5453f); // (per-point shift)
        const Expr origin = p + nn * 1e-3f;
        const Expr open = k.Loop(int(rays), Expr(0.0f), [&](Expr r, Expr acc) {
            const Expr u = Fract(r * 0.7548776662f + h1 + 0.5f), v = Fract(r * 0.5698402910f + h2 + 0.5f); // R2
            const Expr radial = Sqrt(u), phi = v * 6.2831853f;
            const Expr dir = t * (radial * Cos(phi)) + b * (radial * Sin(phi)) + nn * Sqrt(Max(1.0f - u, Expr(0.0f)));
            const Expr hit = RtTrace(k, 0, 1, origin, dir, radius, true);
            return acc + Select(hit.y() + 0.5f, Expr(0.0f), Expr(1.0f)); // (hit.y >= 0: a triangle)
        });
        return k.StoreWord(3, Select(Less(ToFloat(i), Expr(float(n) - 0.5f)), i, Bits(0xFFFFFFF0u)), open.x() * invRays);
    });
    const ReadbackId id = f.Readback(f.Kernel("bake ao read", {}, std::span<const StorageBuffer>(bufs + 3, 1), {kRow, rows, Format::RGBA32F}, [](KernelContext& k) {
        const Expr px = k.Pixel();
        return k.LoadWord(0, ToInt((px.y() - 0.5f) * float(kRow) + px.x() - 0.5f));
    }));
    renderer.EndFrame();
    if (const ImageData* d = renderer.Read(id)) {
        for (std::uint32_t i = 0; i < n && std::size_t(i) * 4 < d->rgba.size(); ++i) { ao[i] = d->rgba[std::size_t(i) * 4]; }
    }
    return ao;
}

} // namespace macro::gfx
