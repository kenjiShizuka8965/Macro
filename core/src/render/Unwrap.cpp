#include "macro/core/render/Unwrap.hpp"

#include "macro/core/render/RenderTypes3D.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace macro {

namespace {

struct Chart {
    std::vector<std::uint32_t> faces;
    Vec3 normal{};                     // the seed face's (unit): the chart's plane
    std::vector<Vec2> corner;          // per face corner (3 per face, in `faces` order): world units in the chart's plane
    Vec2 lo{}, size{};                 // bounding box of `corner`
    std::uint32_t x = 0, y = 0;        // packed position (texels, the box's minimum corner minus padding)
};

/// Positions within `weld` of each other get one id (grid hash; neighbours checked so a point near a cell edge joins).
std::vector<std::uint32_t> Weld(std::span<const Vec3> p, float weld) {
    std::vector<std::uint32_t> id(p.size());
    const float cell = std::max(weld, 1e-12f) * 4.0f;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
    auto key = [](std::int64_t x, std::int64_t y, std::int64_t z) {
        return std::uint64_t(x * 73856093) ^ std::uint64_t(y * 19349663) ^ std::uint64_t(z * 83492791);
    };
    std::uint32_t next = 0;
    std::vector<std::uint32_t> firstOf; // id -> a vertex holding it
    for (std::uint32_t v = 0; v < p.size(); ++v) {
        const std::int64_t gx = std::int64_t(std::floor(p[v].x / cell)), gy = std::int64_t(std::floor(p[v].y / cell)), gz = std::int64_t(std::floor(p[v].z / cell));
        std::uint32_t found = ~0u;
        for (int dz = -1; dz <= 1 && found == ~0u; ++dz) {
            for (int dy = -1; dy <= 1 && found == ~0u; ++dy) {
                for (int dx = -1; dx <= 1 && found == ~0u; ++dx) {
                    const auto it = grid.find(key(gx + dx, gy + dy, gz + dz));
                    if (it == grid.end()) { continue; }
                    for (std::uint32_t other : it->second) {
                        if ((p[other] - p[v]).LengthSquared() <= weld * weld) { found = id[other]; break; }
                    }
                }
            }
        }
        id[v] = found != ~0u ? found : next++;
        grid[key(gx, gy, gz)].push_back(v);
    }
    return id;
}

/// Rectangles (with padding) into a square of side `side`, tallest first, skyline bottom-left. False if any won't fit.
bool PackSkyline(std::vector<Chart>& charts, float scale, std::uint32_t side, std::uint32_t pad) {
    std::vector<std::uint32_t> order(charts.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) { order[i] = i; }
    auto w = [&](const Chart& c) { return std::uint32_t(std::ceil(c.size.x * scale)) + 1 + pad; }; // (+1: the triangles' edge texels)
    auto h = [&](const Chart& c) { return std::uint32_t(std::ceil(c.size.y * scale)) + 1 + pad; };
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return h(charts[a]) > h(charts[b]); });
    std::vector<std::uint32_t> sky(side, pad); // the skyline: per column, the first free row (padding from the edge)
    for (std::uint32_t i : order) {
        Chart& c = charts[i];
        const std::uint32_t cw = w(c), ch = h(c);
        if (cw + pad > side || ch + pad > side) { return false; }
        std::uint32_t bestX = ~0u, bestY = ~0u;
        for (std::uint32_t x = pad; x + cw <= side; ++x) { // the lowest place along the skyline
            const std::uint32_t y = *std::max_element(sky.begin() + x, sky.begin() + x + cw);
            if (y + ch <= side && y < bestY) { bestY = y, bestX = x; }
        }
        if (bestX == ~0u) { return false; }
        c.x = bestX, c.y = bestY;
        std::fill(sky.begin() + bestX, sky.begin() + bestX + cw, bestY + ch);
    }
    return true;
}

} // namespace

UnwrapResult Unwrap(std::span<const Vec3> positions, std::span<const std::uint32_t> indices, const UnwrapOptions& options) {
    UnwrapResult out;
    const std::uint32_t faces = std::uint32_t(indices.size() / 3);
    if (faces == 0 || positions.empty()) { return out; }
    for (std::uint32_t i : indices) { if (i >= positions.size()) { return out; } }
    const std::vector<std::uint32_t> weld = Weld(positions, options.weldDistance);
    // Faces: normal, area; edges between faces (by welded corners).
    std::vector<Vec3> faceNormal(faces);
    std::vector<float> faceArea(faces);
    for (std::uint32_t f = 0; f < faces; ++f) {
        const Vec3 a = positions[indices[f * 3]], b = positions[indices[f * 3 + 1]], c = positions[indices[f * 3 + 2]];
        const Vec3 n = Cross(b - a, c - a);
        faceArea[f] = n.Length() * 0.5f;
        faceNormal[f] = faceArea[f] > 0 ? n * (0.5f / faceArea[f]) : Vec3{0, 1, 0};
    }
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> edgeFaces;
    auto edgeKey = [&](std::uint32_t a, std::uint32_t b) { const std::uint64_t x = weld[a], y = weld[b]; return x < y ? (x << 32) | y : (y << 32) | x; };
    for (std::uint32_t f = 0; f < faces; ++f) {
        for (int e = 0; e < 3; ++e) { edgeFaces[edgeKey(indices[f * 3 + e], indices[f * 3 + (e + 1) % 3])].push_back(f); }
    }
    // Charts: grow from the largest unassigned face across shared edges while faces stay within the angle of the
    // seed's normal (such faces never fold over in the chart's plane, and shrink by at most cos(angle) there).
    const float cosMax = std::cos(options.maxChartAngle * 0.017453293f);
    std::vector<std::uint32_t> chartOf(faces, ~0u), byArea(faces);
    for (std::uint32_t f = 0; f < faces; ++f) { byArea[f] = f; }
    std::sort(byArea.begin(), byArea.end(), [&](std::uint32_t a, std::uint32_t b) { return faceArea[a] > faceArea[b]; });
    std::vector<Chart> charts;
    for (std::uint32_t seed : byArea) {
        if (chartOf[seed] != ~0u) { continue; }
        const std::uint32_t id = std::uint32_t(charts.size());
        Chart& c = charts.emplace_back();
        c.normal = faceNormal[seed]; // (fixed: every face stays within the angle of it, so the projection keeps >= cos(angle) of each area)
        std::vector<std::uint32_t> frontier{seed};
        chartOf[seed] = id;
        while (!frontier.empty()) {
            const std::uint32_t f = frontier.back();
            frontier.pop_back();
            c.faces.push_back(f);
            for (int e = 0; e < 3; ++e) {
                for (std::uint32_t g : edgeFaces[edgeKey(indices[f * 3 + e], indices[f * 3 + (e + 1) % 3])]) {
                    if (chartOf[g] != ~0u || Dot(faceNormal[g], c.normal) < cosMax) { continue; }
                    chartOf[g] = id;
                    frontier.push_back(g);
                }
            }
        }
    }
    // Each chart flat in its plane, turned to the smallest bounding box (tried every 5 degrees up to 90).
    for (Chart& c : charts) {
        const Vec3 n = c.normal;
        const Vec3 t = Cross(std::fabs(n.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, n).Normalized(), b = Cross(n, t);
        std::vector<Vec2> flat;
        flat.reserve(c.faces.size() * 3);
        for (std::uint32_t f : c.faces) {
            for (int k = 0; k < 3; ++k) { const Vec3 p = positions[indices[f * 3 + k]]; flat.push_back({Dot(p, t), Dot(p, b)}); }
        }
        float bestArea = 1e30f, bestAngle = 0;
        for (int step = 0; step < 18; ++step) {
            const float a = float(step) * 0.0872665f, ca = std::cos(a), sa = std::sin(a);
            float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
            for (const Vec2& q : flat) {
                const float x = q.x * ca - q.y * sa, y = q.x * sa + q.y * ca;
                x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            }
            if ((x1 - x0) * (y1 - y0) < bestArea) { bestArea = (x1 - x0) * (y1 - y0), bestAngle = a; }
        }
        const float ca = std::cos(bestAngle), sa = std::sin(bestAngle);
        Vec2 lo{1e30f, 1e30f}, hi{-1e30f, -1e30f};
        c.corner.resize(flat.size());
        for (std::size_t i = 0; i < flat.size(); ++i) {
            const Vec2 q{flat[i].x * ca - flat[i].y * sa, flat[i].x * sa + flat[i].y * ca};
            c.corner[i] = q;
            lo = {std::min(lo.x, q.x), std::min(lo.y, q.y)}, hi = {std::max(hi.x, q.x), std::max(hi.y, q.y)};
        }
        c.lo = lo, c.size = hi - lo;
        if (hi.y - lo.y > hi.x - lo.x) { // tall charts turned flat (the skyline packs wide ones better)
            for (Vec2& q : c.corner) { q = {q.y, -q.x}; }
            c.lo = {lo.y, -hi.x}, c.size = {hi.y - lo.y, hi.x - lo.x};
        }
    }
    // The largest density at which everything fits (binary search on texels per world unit).
    const std::uint32_t side = std::max<std::uint32_t>(options.resolution, 8), pad = options.padding;
    float total = 0;
    for (const Chart& c : charts) { total += (c.size.x + 1e-6f) * (c.size.y + 1e-6f); }
    float lo = 0.0f, hi = float(side) / std::sqrt(std::max(total, 1e-12f)) * 2.0f;
    while (PackSkyline(charts, hi, side, pad)) { lo = hi, hi *= 2.0f; if (hi > 1e9f) { break; } }
    for (int it = 0; it < 24; ++it) {
        const float mid = (lo + hi) * 0.5f;
        if (PackSkyline(charts, mid, side, pad)) { lo = mid; } else { hi = mid; }
    }
    if (lo <= 0.0f || !PackSkyline(charts, lo, side, pad)) { return out; }
    // New vertices: one per (chart, original vertex).
    std::unordered_map<std::uint64_t, std::uint32_t> made;
    out.indices.resize(indices.size());
    out.chartOf.resize(faces);
    for (std::uint32_t ci = 0; ci < charts.size(); ++ci) {
        const Chart& c = charts[ci];
        for (std::size_t k = 0; k < c.faces.size(); ++k) {
            const std::uint32_t f = c.faces[k];
            out.chartOf[f] = ci;
            for (int j = 0; j < 3; ++j) {
                const std::uint32_t v = indices[f * 3 + std::uint32_t(j)];
                const std::uint64_t key = (std::uint64_t(ci) << 32) | v;
                auto [it, fresh] = made.try_emplace(key, std::uint32_t(out.vertexOf.size()));
                if (fresh) {
                    const Vec2 q = (c.corner[k * 3 + std::size_t(j)] - c.lo) * lo; // texels from the chart's corner
                    out.vertexOf.push_back(v);
                    out.uv.push_back({(float(c.x) + 0.5f + q.x) / float(side), (float(c.y) + 0.5f + q.y) / float(side)});
                }
                out.indices[f * 3 + std::uint32_t(j)] = it->second;
            }
        }
    }
    out.charts = std::uint32_t(charts.size()), out.texelsPerUnit = lo, out.ok = true;
    return out;
}

bool ApplyLightmapUvs(MeshData& mesh, const UnwrapOptions& options, UnwrapResult* result) {
    if (mesh.topology != MeshData::Topology::Triangles) { return false; }
    std::vector<Vec3> positions(mesh.vertices.size());
    for (std::size_t i = 0; i < positions.size(); ++i) { positions[i] = mesh.vertices[i].position; }
    std::vector<std::uint32_t> indices = mesh.indices;
    if (indices.empty()) { for (std::uint32_t i = 0; i < positions.size(); ++i) { indices.push_back(i); } }
    UnwrapResult u = Unwrap(positions, indices, options);
    if (!u.ok) { return false; }
    std::vector<Vertex3D> vertices(u.vertexOf.size());
    for (std::size_t v = 0; v < vertices.size(); ++v) { vertices[v] = mesh.vertices[u.vertexOf[v]], vertices[v].lightmapUv = PackLightmapUv(u.uv[v]); }
    mesh.vertices = std::move(vertices), mesh.indices = u.indices;
    if (result) { *result = std::move(u); }
    return true;
}

} // namespace macro
