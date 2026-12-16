#include "macro/core/audio/Acoustics.hpp"

#include <algorithm>
#include <cmath>

namespace macro::dsp {

std::uint16_t AcousticScene::AddMaterial(const AcousticMaterial& m) {
    m_materials.push_back(m);
    return std::uint16_t(m_materials.size() - 1);
}

void AcousticScene::AddMesh(std::span<const Vec3> p, std::span<const std::uint32_t> idx, std::uint16_t material) {
    for (std::size_t i = 0; i + 2 < idx.size(); i += 3) {
        if (idx[i] >= p.size() || idx[i + 1] >= p.size() || idx[i + 2] >= p.size()) { continue; } // bad index: skip the triangle
        const Vec3 a = p[idx[i]], b = p[idx[i + 1]], c = p[idx[i + 2]];
        const Vec3 n = Cross(b - a, c - a);
        if (n.LengthSquared() < 1e-12f) { continue; } // degenerate
        m_tris.push_back({a, b - a, c - a, n.Normalized(), std::min<std::uint16_t>(material, std::uint16_t(m_materials.size() - 1))});
    }
}

void AcousticScene::Clear() { m_tris.clear(), m_bvh.Build({}); }

void AcousticScene::Build() {
    std::vector<Aabb> boxes(m_tris.size());
    for (std::size_t i = 0; i < m_tris.size(); ++i) {
        boxes[i].Add(m_tris[i].a), boxes[i].Add(m_tris[i].a + m_tris[i].e1), boxes[i].Add(m_tris[i].a + m_tris[i].e2);
        boxes[i].min = boxes[i].min - Vec3{1e-4f, 1e-4f, 1e-4f}, boxes[i].max = boxes[i].max + Vec3{1e-4f, 1e-4f, 1e-4f}; // flat boxes
    }
    m_bvh.Build(boxes);
}

bool AcousticScene::HitTri(const Tri& tri, Vec3 o, Vec3 d, float maxT, float& t) const { // Moller-Trumbore
    const Vec3 p = Cross(d, tri.e2);
    const float det = Dot(tri.e1, p);
    if (std::fabs(det) < 1e-12f) { return false; }
    const float inv = 1.0f / det;
    const Vec3 s = o - tri.a;
    const float u = Dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) { return false; }
    const Vec3 q = Cross(s, tri.e1);
    const float v = Dot(d, q) * inv;
    if (v < 0.0f || u + v > 1.0f) { return false; }
    t = Dot(tri.e2, q) * inv;
    return t > 1e-4f && t <= maxT;
}

bool AcousticScene::Raycast(Vec3 origin, Vec3 direction, float maxT, Hit& hit) const {
    bool any = false;
    float best = maxT;
    m_bvh.Raycast(origin, direction, maxT, [&](std::uint32_t i, float tEnter) {
        float t;
        if (tEnter <= best && HitTri(m_tris[i], origin, direction, best, t)) { best = t, hit.triangle = i, any = true; }
    });
    if (any) {
        hit.t = best;
        const Vec3 n = m_tris[hit.triangle].n;
        hit.normal = Dot(n, direction) > 0 ? n * -1.0f : n;
    }
    return any;
}

float AcousticScene::Transmission(Vec3 a, Vec3 b) const {
    const Vec3 d = b - a;
    const float len = d.Length();
    if (len < 1e-5f || m_tris.empty()) { return 1.0f; }
    const Vec3 dir = d * (1.0f / len);
    // A solid wall is crossed twice (entry and exit face): an exit within 1 m of an entry of the same material is
    // the same wall, counted once (a single-face wall counts once too).
    std::vector<std::pair<float, std::uint32_t>> hits;
    m_bvh.Raycast(a, dir, len, [&](std::uint32_t i, float) {
        float t;
        if (HitTri(m_tris[i], a, dir, len - 1e-4f, t)) { hits.push_back({t, m_tris[i].material}); }
    });
    std::sort(hits.begin(), hits.end());
    float pass = 1.0f, entry = -1e9f;
    std::uint32_t wall = ~0u;
    for (const auto& [t, material] : hits) {
        if (material == wall && t - entry < 1.0f) { wall = ~0u; continue; } // the exit face
        pass *= m_materials[material].transmission, wall = material, entry = t;
    }
    return pass;
}

Vec3 AcousticScene::SphereDirection(int i, int count) {
    const float golden = 2.39996323f; // pi * (3 - sqrt 5)
    const float y = 1.0f - 2.0f * (float(i) + 0.5f) / float(count);
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    const float a = golden * float(i);
    return {r * std::cos(a), y, r * std::sin(a)};
}

AcousticScene::Room AcousticScene::EstimateRoom(Vec3 listener, int rays, float maxDistance) const {
    Room room;
    int hits = 0;
    double distance = 0, absorption = 0;
    for (int i = 0; i < rays; ++i) {
        Hit h;
        if (Raycast(listener, SphereDirection(i, rays), maxDistance, h)) {
            ++hits, distance += h.t, absorption += m_materials[m_tris[h.triangle].material].absorption;
        }
    }
    if (hits == 0) { return room; }
    room.enclosure = float(hits) / float(rays);
    room.meanFreePath = float(distance / hits);
    // Rays that escape count as fully absorbing (open sides let the sound out).
    room.absorption = std::clamp(float((absorption + double(rays - hits)) / rays), 0.01f, 0.99f);
    room.rt60 = 0.161f * (room.meanFreePath / 4.0f) / -std::log(1.0f - room.absorption); // Eyring, V/S = mfp / 4
    // Freeverb: a comb of delay D and feedback g decays 60 dB in -3 D / log10 g; the mean comb delay is ~31.5 ms.
    const float g = std::pow(10.0f, -3.0f * 0.0315f / std::max(room.rt60, 0.05f));
    room.reverb.roomSize = std::clamp((g - 0.7f) / 0.28f, 0.0f, 1.0f);
    room.reverb.damping = std::clamp(room.absorption * 1.5f, 0.1f, 0.9f);
    room.reverb.wet = 0.35f, room.reverb.dry = 1.0f, room.reverb.width = 1.0f;
    room.reverb.preDelayMs = std::clamp(room.meanFreePath / kSpeedOfSound * 1000.0f, 0.0f, 80.0f);
    room.amount = room.enclosure;
    return room;
}

std::size_t AcousticScene::EarlyReflections(Vec3 listener, Vec3 emitter, std::span<Reflection> out, int rays) const {
    struct Plane { Vec3 n; float d; std::uint32_t tri; };
    std::vector<Plane> planes;
    for (int i = 0; i < rays; ++i) {
        Hit h;
        if (!Raycast(listener, SphereDirection(i, rays), 100.0f, h)) { continue; }
        const Vec3 p = listener + SphereDirection(i, rays) * h.t;
        const Plane pl{h.normal, Dot(h.normal, p), h.triangle};
        const bool seen = std::any_of(planes.begin(), planes.end(), [&](const Plane& q) { return Dot(q.n, pl.n) > 0.999f && std::fabs(q.d - pl.d) < 0.01f; });
        if (!seen) { planes.push_back(pl); }
    }
    const float direct = std::max((emitter - listener).Length(), 0.1f);
    std::vector<Reflection> found;
    for (const Plane& pl : planes) {
        const float le = Dot(pl.n, listener) - pl.d, ee = Dot(pl.n, emitter) - pl.d;
        if (le <= 1e-3f || ee <= 1e-3f) { continue; } // both must be in front of the surface
        const Vec3 image = emitter - pl.n * (2.0f * ee);
        const Vec3 toImage = image - listener;
        const float pathLen = toImage.Length();
        const Vec3 dir = toImage * (1.0f / pathLen);
        Hit h; // the bounce point must be on real geometry of this plane, reachable from the listener...
        if (!Raycast(listener, dir, pathLen, h) || std::fabs(Dot(pl.n, h.normal) - 1.0f) > 1e-3f || std::fabs(h.t - pathLen * le / (le + ee)) > 0.02f) { continue; }
        const Vec3 point = listener + dir * h.t;
        if (Transmission(point + pl.n * 1e-3f, emitter) < 0.999f) { continue; } // ...and see the emitter
        const float absorption = m_materials[m_tris[h.triangle].material].absorption;
        found.push_back({point, dir, (pathLen - direct) / kSpeedOfSound, std::sqrt(1.0f - absorption) * direct / pathLen});
    }
    std::sort(found.begin(), found.end(), [](const Reflection& a, const Reflection& b) { return a.gain > b.gain; });
    const std::size_t n = std::min(found.size(), out.size());
    std::copy_n(found.begin(), n, out.begin());
    return n;
}

} // namespace macro::dsp
