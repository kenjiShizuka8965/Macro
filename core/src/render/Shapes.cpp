#include "macro/core/render/Shapes.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "macro/core/render/Render3D.hpp"

namespace macro::shapes {
namespace {

constexpr float kPi = 3.14159265358979f, kTau = 2.0f * kPi;

std::uint32_t Add(MeshData& m, Vec3 p, Vec3 n, Vec2 uv) {
    Vertex3D v;
    v.position = p, v.normal = n, v.uv = uv;
    m.vertices.push_back(v);
    return std::uint32_t(m.vertices.size() - 1);
}

/// A (rows + 1) x (cols + 1) vertex grid already added from `base`: two triangles per cell, counter-clockwise when
/// `flip` is false for a grid whose u runs along columns and v along rows as laid out by the caller.
void GridIndices(MeshData& m, std::uint32_t base, int cols, int rows, bool flip = false) {
    const auto row = std::uint32_t(cols + 1);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const std::uint32_t a = base + std::uint32_t(r) * row + std::uint32_t(c), b = a + row;
            if (flip) { m.indices.insert(m.indices.end(), {a, a + 1, b, a + 1, b + 1, b}); }
            else { m.indices.insert(m.indices.end(), {a, b, a + 1, a + 1, b, b + 1}); }
        }
    }
}

MeshData Done(MeshData m) {
    FinishMesh(m);
    return m;
}

} // namespace

MeshData Plane(Vec2 size, int segmentsX, int segmentsZ, Vec2 uvRepeat) {
    MeshData m;
    segmentsX = std::max(segmentsX, 1), segmentsZ = std::max(segmentsZ, 1);
    for (int z = 0; z <= segmentsZ; ++z) {
        for (int x = 0; x <= segmentsX; ++x) {
            const float u = float(x) / float(segmentsX), v = float(z) / float(segmentsZ);
            Add(m, {(u - 0.5f) * size.x, 0, (v - 0.5f) * size.y}, {0, 1, 0}, {u * uvRepeat.x, v * uvRepeat.y});
        }
    }
    GridIndices(m, 0, segmentsX, segmentsZ);
    return Done(std::move(m));
}

MeshData Box(Vec3 size, int segments) {
    MeshData m;
    segments = std::max(segments, 1);
    const Vec3 h = size * 0.5f;
    // Normal, then in-plane axes u, v with u x v = normal (counter-clockwise from outside).
    const Vec3 faces[6][3] = {{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}, {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}}, {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
                              {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}}, {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}}};
    for (const auto& f : faces) {
        const auto base = std::uint32_t(m.vertices.size());
        for (int j = 0; j <= segments; ++j) {
            for (int i = 0; i <= segments; ++i) {
                const float su = float(i) / float(segments) * 2.0f - 1.0f, sv = 1.0f - float(j) / float(segments) * 2.0f; // rows top to bottom
                Add(m, (f[0] + f[1] * su + f[2] * sv) * h, f[0], {float(i) / float(segments), float(j) / float(segments)});
            }
        }
        GridIndices(m, base, segments, segments);
    }
    return Done(std::move(m));
}

MeshData RoundedBox(Vec3 size, float radius, int segments) {
    // Each face is a grid whose lines sit where the rounded surface needs them: the flat middle, then rim steps at
    // x = inner + r * tan(theta) for theta up to 45 degrees (the neighbouring face covers 45..90). Every point P is then
    // pushed onto the surface: core = clamp(P, -inner, inner), position = core + r * normalize(P - core).
    const Vec3 half = size * 0.5f;
    radius = std::clamp(radius, 0.0f, std::min(half.x, std::min(half.y, half.z)));
    const Vec3 inner = half - Vec3{radius, radius, radius};
    const int k = std::max(1, (segments + 1) / 2);
    auto coords = [&](float in) {
        std::vector<float> c;
        for (int j = k; j >= 1; --j) { c.push_back(-(in + radius * std::tan(kPi * 0.25f * float(j) / float(k)))); }
        c.push_back(-in);
        if (in > 1e-6f) { c.push_back(in); }
        for (int j = 1; j <= k; ++j) { c.push_back(in + radius * std::tan(kPi * 0.25f * float(j) / float(k))); }
        return c;
    };
    const float in[3] = {inner.x, inner.y, inner.z}, hf[3] = {half.x, half.y, half.z};
    // Normal axis, u axis (+-), v axis (+-): u x v = normal.
    struct Face { int n; float ns; int u; float us; int v; float vs; };
    const Face faces[6] = {{0, 1, 2, -1, 1, 1}, {0, -1, 2, 1, 1, 1}, {1, 1, 0, 1, 2, -1}, {1, -1, 0, 1, 2, 1}, {2, 1, 0, 1, 1, 1}, {2, -1, 0, -1, 1, 1}};
    MeshData m;
    for (const Face& f : faces) {
        const std::vector<float> cu = coords(in[f.u]), cv = coords(in[f.v]);
        const auto base = std::uint32_t(m.vertices.size());
        const float spanU = cu.back() - cu.front(), spanV = cv.back() - cv.front();
        for (std::size_t j = cv.size(); j-- > 0;) { // rows from +v down
            for (std::size_t i = 0; i < cu.size(); ++i) {
                float p[3];
                p[f.n] = hf[f.n] * f.ns, p[f.u] = cu[i] * f.us, p[f.v] = cv[j] * f.vs;
                float c[3];
                for (int a = 0; a < 3; ++a) { c[a] = std::clamp(p[a], -in[a], in[a]); }
                const Vec3 core{c[0], c[1], c[2]}, d = Vec3{p[0], p[1], p[2]} - core;
                const Vec3 n = d.LengthSquared() > 0 ? d.Normalized() : Vec3{0, 1, 0};
                Add(m, core + n * radius, n, {(cu[i] - cu.front()) / spanU, (cv.back() - cv[j]) / spanV});
            }
        }
        GridIndices(m, base, int(cu.size()) - 1, int(cv.size()) - 1);
    }
    return Done(std::move(m));
}

MeshData UvSphere(float radius, int segments, int rings) { return MakeSphere(radius, segments, rings); }

MeshData IcoSphere(float radius, int subdivisions) {
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    std::vector<Vec3> p = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (Vec3& v : p) { v = v.Normalized(); }
    std::vector<std::uint32_t> tri = {0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                                      3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
    subdivisions = std::clamp(subdivisions, 0, 7);
    for (int s = 0; s < subdivisions; ++s) {
        std::unordered_map<std::uint64_t, std::uint32_t> mid;
        auto middle = [&](std::uint32_t a, std::uint32_t b) {
            const std::uint64_t key = std::uint64_t(std::min(a, b)) << 32 | std::max(a, b);
            if (const auto it = mid.find(key); it != mid.end()) { return it->second; }
            p.push_back(((p[a] + p[b]) * 0.5f).Normalized());
            return mid[key] = std::uint32_t(p.size() - 1);
        };
        std::vector<std::uint32_t> next;
        next.reserve(tri.size() * 4);
        for (std::size_t i = 0; i < tri.size(); i += 3) {
            const std::uint32_t a = tri[i], b = tri[i + 1], c = tri[i + 2], ab = middle(a, b), bc = middle(b, c), ca = middle(c, a);
            next.insert(next.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
        }
        tri = std::move(next);
    }
    MeshData m;
    auto uvOf = [](Vec3 n) { return Vec2{0.5f + std::atan2(n.x, n.z) / kTau, std::acos(std::clamp(n.y, -1.0f, 1.0f)) / kPi}; };
    for (const Vec3& n : p) { Add(m, n * radius, n, uvOf(n)); }
    // Triangles crossing the u seam get their own copies with u + 1 (no texture smear across the seam).
    for (std::size_t i = 0; i < tri.size(); i += 3) {
        std::uint32_t* t3 = &tri[i];
        const float u0 = m.vertices[t3[0]].uv.x, u1 = m.vertices[t3[1]].uv.x, u2 = m.vertices[t3[2]].uv.x;
        const float hi = std::max(u0, std::max(u1, u2));
        if (hi - std::min(u0, std::min(u1, u2)) > 0.5f) {
            for (int k = 0; k < 3; ++k) {
                if (hi - m.vertices[t3[k]].uv.x > 0.5f) {
                    Vertex3D v = m.vertices[t3[k]];
                    v.uv.x += 1.0f;
                    m.vertices.push_back(v);
                    t3[k] = std::uint32_t(m.vertices.size() - 1);
                }
            }
        }
    }
    m.indices = std::move(tri);
    return Done(std::move(m));
}

MeshData CubeSphere(float radius, int segments) {
    MeshData m = Box({2, 2, 2}, std::max(segments, 1));
    for (Vertex3D& v : m.vertices) {
        // The "spherified cube" mapping: evener cells than normalising the cube directly.
        const Vec3 p = v.position, q{p.x * p.x, p.y * p.y, p.z * p.z};
        const Vec3 n{p.x * std::sqrt(1.0f - q.y / 2 - q.z / 2 + q.y * q.z / 3), p.y * std::sqrt(1.0f - q.z / 2 - q.x / 2 + q.z * q.x / 3),
                     p.z * std::sqrt(1.0f - q.x / 2 - q.y / 2 + q.x * q.y / 3)};
        v.normal = n.Normalized(), v.position = v.normal * radius;
    }
    m.bounds = {};
    for (Vertex3D& v : m.vertices) { v.tangent = {1, 0, 0, 1}; }
    return Done(std::move(m));
}

MeshData Cylinder(const CylinderDesc& d) {
    MeshData m;
    const int seg = std::max(d.segments, 3), hs = std::max(d.heightSegments, 1);
    const float h = d.height * 0.5f;
    const float slope = (d.radiusBottom - d.radiusTop) / std::max(d.height, 1e-6f); // side normal's y
    for (int j = 0; j <= hs; ++j) {
        const float t = float(j) / float(hs), y = h - t * d.height, r = d.radiusTop + (d.radiusBottom - d.radiusTop) * t;
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), s = std::sin(a), c = std::cos(a);
            Add(m, {r * s, y, r * c}, Vec3{s, slope, c}.Normalized(), {float(i) / float(seg), t});
        }
    }
    GridIndices(m, 0, seg, hs);
    auto cap = [&](bool top) {
        const float r = top ? d.radiusTop : d.radiusBottom, y = top ? h : -h;
        if (r <= 0.0f) { return; }
        const Vec3 n{0, top ? 1.0f : -1.0f, 0};
        const std::uint32_t centre = Add(m, {0, y, 0}, n, {0.5f, 0.5f});
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), s = std::sin(a), c = std::cos(a);
            Add(m, {r * s, y, r * c}, n, {0.5f + s * 0.5f, 0.5f - c * 0.5f * n.y});
        }
        for (int i = 0; i < seg; ++i) {
            const std::uint32_t a = centre + 1 + std::uint32_t(i), b = a + 1;
            if (top) { m.indices.insert(m.indices.end(), {centre, a, b}); } else { m.indices.insert(m.indices.end(), {centre, b, a}); }
        }
    };
    if (d.capTop) { cap(true); }
    if (d.capBottom) { cap(false); }
    return Done(std::move(m));
}

MeshData Cone(float radius, float height, int segments, bool cap) {
    return Cylinder({.radiusTop = 0.0f, .radiusBottom = radius, .height = height, .segments = segments, .heightSegments = 1, .capTop = false, .capBottom = cap});
}

MeshData Capsule(const CapsuleDesc& d) {
    const float r = std::max(d.radius, 1e-4f), half = std::max(d.height * 0.5f - r, 0.0f);
    const int rings = std::max(d.rings, 2);
    std::vector<Vec2> profile; // bottom pole to top pole, as a lathe profile
    for (int i = 0; i <= rings; ++i) { const float a = -kPi * 0.5f + kPi * 0.5f * float(i) / float(rings); profile.push_back({r * std::cos(a), -half + r * std::sin(a)}); }
    for (int i = 0; i <= rings; ++i) { const float a = kPi * 0.5f * float(i) / float(rings); profile.push_back({r * std::cos(a), half + r * std::sin(a)}); }
    MeshData m = Lathe(profile, d.segments);
    // Exact normals (the lathe's averaged ones are off where the hemispheres meet the side).
    for (Vertex3D& v : m.vertices) {
        const Vec3 c{0, std::clamp(v.position.y, -half, half), 0};
        const Vec3 n = v.position - c;
        if (n.LengthSquared() > 0) { v.normal = n.Normalized(); }
    }
    return m;
}

MeshData Torus(const TorusDesc& d) {
    MeshData m;
    const int seg = std::max(d.segments, 3), sides = std::max(d.sides, 3);
    for (int j = 0; j <= sides; ++j) {
        const float b = kTau * float(j) / float(sides), cb = std::cos(b), sb = std::sin(b);
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), ca = std::cos(a), sa = std::sin(a);
            const Vec3 n{sa * cb, sb, ca * cb};
            Add(m, Vec3{sa * d.radius, 0, ca * d.radius} + n * d.tube, n, {float(i) / float(seg), float(j) / float(sides)});
        }
    }
    GridIndices(m, 0, seg, sides, true);
    return Done(std::move(m));
}

MeshData Disc(float radius, int segments, float innerRadius) {
    MeshData m;
    const int seg = std::max(segments, 3);
    const Vec3 up{0, 1, 0};
    if (innerRadius <= 0.0f) {
        const std::uint32_t centre = Add(m, {}, up, {0.5f, 0.5f});
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), s = std::sin(a), c = std::cos(a);
            Add(m, {radius * s, 0, radius * c}, up, {0.5f + s * 0.5f, 0.5f + c * 0.5f});
        }
        for (int i = 0; i < seg; ++i) { m.indices.insert(m.indices.end(), {centre, centre + 1 + std::uint32_t(i), centre + 2 + std::uint32_t(i)}); }
    } else {
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), s = std::sin(a), c = std::cos(a), k = innerRadius / radius;
            Add(m, {radius * s, 0, radius * c}, up, {0.5f + s * 0.5f, 0.5f + c * 0.5f});
            Add(m, {innerRadius * s, 0, innerRadius * c}, up, {0.5f + s * 0.5f * k, 0.5f + c * 0.5f * k});
        }
        for (int i = 0; i < seg; ++i) {
            const auto o = std::uint32_t(i * 2), in = o + 1, o2 = o + 2, in2 = o + 3;
            m.indices.insert(m.indices.end(), {in, o, o2, in, o2, in2});
        }
    }
    return Done(std::move(m));
}

MeshData Lathe(std::span<const Vec2> profile, int segments) {
    MeshData m;
    if (profile.size() < 2) { return m; }
    const int seg = std::max(segments, 3);
    std::vector<float> along(profile.size(), 0.0f); // v: arc length
    for (std::size_t i = 1; i < profile.size(); ++i) { along[i] = along[i - 1] + (profile[i] - profile[i - 1]).Length(); }
    const float total = std::max(along.back(), 1e-6f);
    for (std::size_t j = 0; j < profile.size(); ++j) {
        // The profile's 2D normal (outward: tangent turned clockwise), averaged over the neighbouring segments.
        const Vec2 prev = profile[j > 0 ? j - 1 : j], next = profile[j + 1 < profile.size() ? j + 1 : j];
        Vec2 tan = next - prev;
        const float tl = tan.Length();
        tan = tl > 0 ? tan * (1.0f / tl) : Vec2{0, 1};
        const Vec2 n2{tan.y, -tan.x};
        for (int i = 0; i <= seg; ++i) {
            const float a = kTau * float(i) / float(seg), s = std::sin(a), c = std::cos(a);
            Add(m, {profile[j].x * s, profile[j].y, profile[j].x * c}, Vec3{n2.x * s, n2.y, n2.x * c}.Normalized(), {float(i) / float(seg), 1.0f - along[j] / total});
        }
    }
    GridIndices(m, 0, seg, int(profile.size()) - 1, true);
    return Done(std::move(m));
}

MeshData Extrude(std::span<const Vec2> outline, float depth, bool caps) {
    MeshData m;
    if (outline.size() < 3) { return m; }
    std::vector<Vec2> poly(outline.begin(), outline.end());
    float area = 0.0f; // signed, in (x, -z) so counter-clockwise seen from +Y is positive
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec2 a = poly[i], b = poly[(i + 1) % poly.size()];
        area += a.x * -b.y - b.x * -a.y;
    }
    if (area < 0) { std::reverse(poly.begin(), poly.end()); }
    const std::size_t n = poly.size();
    float perimeter = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec2 a = poly[i], b = poly[(i + 1) % n];
        const float len = (b - a).Length();
        const Vec3 nrm = Vec3{-(b.y - a.y), 0, b.x - a.x}.Normalized(); // outward for counter-clockwise (seen from +Y)
        const std::uint32_t base = Add(m, {a.x, 0, a.y}, nrm, {perimeter, 1});
        Add(m, {b.x, 0, b.y}, nrm, {perimeter + len, 1}), Add(m, {b.x, depth, b.y}, nrm, {perimeter + len, 0}), Add(m, {a.x, depth, a.y}, nrm, {perimeter, 0});
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        perimeter += len;
    }
    if (caps) { // ear clipping on the counter-clockwise polygon
        std::vector<std::uint32_t> ears;
        std::vector<std::size_t> left(n);
        for (std::size_t i = 0; i < n; ++i) { left[i] = i; }
        auto cross = [](Vec2 o, Vec2 a, Vec2 b) { return (a.x - o.x) * -(b.y - o.y) - -(a.y - o.y) * (b.x - o.x); };
        std::size_t guard = 0;
        while (left.size() > 3 && guard++ < n * n) {
            bool clipped = false;
            for (std::size_t i = 0; i < left.size(); ++i) {
                const std::size_t ia = left[(i + left.size() - 1) % left.size()], ib = left[i], ic = left[(i + 1) % left.size()];
                const Vec2 a = poly[ia], b = poly[ib], c = poly[ic];
                if (cross(a, b, c) <= 0) { continue; } // reflex
                bool inside = false;
                for (std::size_t k : left) {
                    if (k == ia || k == ib || k == ic) { continue; }
                    const Vec2 p = poly[k];
                    if (cross(a, b, p) >= 0 && cross(b, c, p) >= 0 && cross(c, a, p) >= 0) { inside = true; break; }
                }
                if (inside) { continue; }
                ears.insert(ears.end(), {std::uint32_t(ia), std::uint32_t(ib), std::uint32_t(ic)});
                left.erase(left.begin() + std::ptrdiff_t(i));
                clipped = true;
                break;
            }
            if (!clipped) { break; } // degenerate outline: stop rather than loop
        }
        if (left.size() == 3) { ears.insert(ears.end(), {std::uint32_t(left[0]), std::uint32_t(left[1]), std::uint32_t(left[2])}); }
        Aabb box;
        for (const Vec2& p : poly) { box.Add(Vec3{p.x, 0, p.y}); }
        const Vec3 ext = box.max - box.min;
        auto capUv = [&](Vec2 p) { return Vec2{(p.x - box.min.x) / std::max(ext.x, 1e-6f), (p.y - box.min.z) / std::max(ext.z, 1e-6f)}; };
        const auto top = std::uint32_t(m.vertices.size());
        for (const Vec2& p : poly) { Add(m, {p.x, depth, p.y}, {0, 1, 0}, capUv(p)); }
        const auto bottom = std::uint32_t(m.vertices.size());
        for (const Vec2& p : poly) { Add(m, {p.x, 0, p.y}, {0, -1, 0}, capUv(p)); }
        for (std::size_t i = 0; i < ears.size(); i += 3) {
            m.indices.insert(m.indices.end(), {top + ears[i], top + ears[i + 1], top + ears[i + 2]});
            m.indices.insert(m.indices.end(), {bottom + ears[i], bottom + ears[i + 2], bottom + ears[i + 1]});
        }
    }
    return Done(std::move(m));
}

MeshData Heightfield(std::span<const float> heights, int columns, Vec2 size, Vec2 uvRepeat) {
    MeshData m;
    if (columns < 2 || heights.size() < std::size_t(columns) * 2) { return m; }
    const int rows = int(heights.size() / std::size_t(columns));
    const float dx = size.x / float(columns - 1), dz = size.y / float(rows - 1);
    auto at = [&](int x, int z) { return heights[std::size_t(std::clamp(z, 0, rows - 1)) * std::size_t(columns) + std::size_t(std::clamp(x, 0, columns - 1))]; };
    for (int z = 0; z < rows; ++z) {
        for (int x = 0; x < columns; ++x) {
            const float u = float(x) / float(columns - 1), v = float(z) / float(rows - 1);
            const Vec3 n = Vec3{(at(x - 1, z) - at(x + 1, z)) / (2 * dx), 1.0f, (at(x, z - 1) - at(x, z + 1)) / (2 * dz)}.Normalized();
            Add(m, {(u - 0.5f) * size.x, at(x, z), (v - 0.5f) * size.y}, n, {u * uvRepeat.x, v * uvRepeat.y});
        }
    }
    GridIndices(m, 0, columns - 1, rows - 1);
    return Done(std::move(m));
}

MeshData Transformed(MeshData mesh, const Mat4& t) {
    const Mat4 normalMatrix = t.Inverse().Transposed();
    const bool mirrored = Dot(Cross(Vec3{t.m[0][0], t.m[0][1], t.m[0][2]}, Vec3{t.m[1][0], t.m[1][1], t.m[1][2]}), Vec3{t.m[2][0], t.m[2][1], t.m[2][2]}) < 0;
    for (Vertex3D& v : mesh.vertices) {
        v.position = t.TransformPoint(v.position);
        const Vec3 n = normalMatrix.TransformDirection(v.normal);
        v.normal = n.LengthSquared() > 0 ? n.Normalized() : v.normal;
        const Vec3 tg = t.TransformDirection({v.tangent.x, v.tangent.y, v.tangent.z});
        const Vec3 tn = tg.LengthSquared() > 0 ? tg.Normalized() : Vec3{1, 0, 0};
        v.tangent = {tn.x, tn.y, tn.z, mirrored ? -v.tangent.w : v.tangent.w};
    }
    if (mirrored && mesh.topology == MeshData::Topology::Triangles) { // keep the faces counter-clockwise
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) { std::swap(mesh.indices[i + 1], mesh.indices[i + 2]); }
    }
    mesh.bounds = {};
    FinishMesh(mesh, false);
    return mesh;
}

MeshData Inverted(MeshData mesh) {
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) { std::swap(mesh.indices[i + 1], mesh.indices[i + 2]); }
    for (Vertex3D& v : mesh.vertices) { v.normal = -v.normal, v.tangent.w = -v.tangent.w; }
    return mesh;
}

MeshData Merge(std::span<const std::pair<MeshData, Mat4>> parts) {
    MeshData m;
    for (const auto& [part, t] : parts) {
        const MeshData moved = Transformed(part, t);
        const auto base = std::uint32_t(m.vertices.size());
        m.vertices.insert(m.vertices.end(), moved.vertices.begin(), moved.vertices.end());
        for (std::uint32_t i : moved.indices) { m.indices.push_back(base + i); }
        m.skinned |= moved.skinned;
    }
    FinishMesh(m, false);
    return m;
}

MeshData Merge(std::initializer_list<std::pair<MeshData, Mat4>> parts) { return Merge(std::span<const std::pair<MeshData, Mat4>>(parts.begin(), parts.size())); }

} // namespace macro::shapes
