// Projectile ballistics and swept collision (see Projectiles.hpp).
#include "macro/core/Projectiles.hpp"
#include "macro/core/audio/Dsp.hpp"
#include <algorithm>
#include <cmath>

namespace macro::ballistics {

namespace {
// Standard drag functions, Cd against Mach (E.D. Lowry, "Exterior Ballistic Tables Based on Numerical Integration",
// Winchester-Western, 1965 - the tables every ballistic calculator uses).
constexpr float kG1[][2] = {{0.00f, 0.2629f}, {0.05f, 0.2558f}, {0.10f, 0.2487f}, {0.15f, 0.2413f}, {0.20f, 0.2344f}, {0.25f, 0.2278f}, {0.30f, 0.2214f}, {0.35f, 0.2155f}, {0.40f, 0.2104f}, {0.45f, 0.2061f}, {0.50f, 0.2032f}, {0.55f, 0.2020f}, {0.60f, 0.2034f}, {0.70f, 0.2165f}, {0.725f, 0.2230f}, {0.75f, 0.2313f}, {0.775f, 0.2417f}, {0.80f, 0.2546f}, {0.825f, 0.2706f}, {0.85f, 0.2901f}, {0.875f, 0.3136f}, {0.90f, 0.3415f}, {0.925f, 0.3734f}, {0.95f, 0.4084f}, {0.975f, 0.4448f}, {1.0f, 0.4805f}, {1.025f, 0.5136f}, {1.05f, 0.5427f}, {1.075f, 0.5677f}, {1.10f, 0.5883f}, {1.125f, 0.6053f}, {1.15f, 0.6191f}, {1.20f, 0.6393f}, {1.25f, 0.6518f}, {1.30f, 0.6589f}, {1.35f, 0.6621f}, {1.40f, 0.6625f}, {1.45f, 0.6607f}, {1.50f, 0.6573f}, {1.55f, 0.6528f}, {1.60f, 0.6474f}, {1.65f, 0.6413f}, {1.70f, 0.6347f}, {1.75f, 0.6280f}, {1.80f, 0.6210f}, {1.85f, 0.6141f}, {1.90f, 0.6072f}, {1.95f, 0.6003f}, {2.00f, 0.5934f}, {2.05f, 0.5867f}, {2.10f, 0.5804f}, {2.15f, 0.5743f}, {2.20f, 0.5685f}, {2.25f, 0.5630f}, {2.30f, 0.5577f}, {2.35f, 0.5527f}, {2.40f, 0.5481f}, {2.45f, 0.5438f}, {2.50f, 0.5397f}, {2.60f, 0.5325f}, {2.70f, 0.5264f}, {2.80f, 0.5211f}, {2.90f, 0.5168f}, {3.00f, 0.5133f}, {3.10f, 0.5105f}, {3.20f, 0.5084f}, {3.30f, 0.5067f}, {3.40f, 0.5054f}, {3.50f, 0.5040f}, {3.60f, 0.5030f}, {3.70f, 0.5022f}, {3.80f, 0.5016f}, {3.90f, 0.5010f}, {4.00f, 0.5006f}, {4.20f, 0.4998f}, {4.40f, 0.4995f}, {4.60f, 0.4992f}, {4.80f, 0.4990f}, {5.00f, 0.4988f}};
constexpr float kG7[][2] = {{0.00f, 0.1198f}, {0.05f, 0.1197f}, {0.10f, 0.1196f}, {0.15f, 0.1194f}, {0.20f, 0.1193f}, {0.25f, 0.1194f}, {0.30f, 0.1194f}, {0.35f, 0.1194f}, {0.40f, 0.1193f}, {0.45f, 0.1193f}, {0.50f, 0.1194f}, {0.55f, 0.1193f}, {0.60f, 0.1194f}, {0.65f, 0.1197f}, {0.70f, 0.1202f}, {0.725f, 0.1207f}, {0.75f, 0.1215f}, {0.775f, 0.1226f}, {0.80f, 0.1242f}, {0.825f, 0.1266f}, {0.85f, 0.1306f}, {0.875f, 0.1368f}, {0.90f, 0.1464f}, {0.925f, 0.1660f}, {0.95f, 0.2054f}, {0.975f, 0.2993f}, {1.0f, 0.3803f}, {1.025f, 0.4015f}, {1.05f, 0.4043f}, {1.075f, 0.4034f}, {1.10f, 0.4014f}, {1.125f, 0.3987f}, {1.15f, 0.3955f}, {1.20f, 0.3884f}, {1.25f, 0.3810f}, {1.30f, 0.3732f}, {1.35f, 0.3657f}, {1.40f, 0.3580f}, {1.50f, 0.3440f}, {1.55f, 0.3376f}, {1.60f, 0.3315f}, {1.65f, 0.3260f}, {1.70f, 0.3209f}, {1.75f, 0.3160f}, {1.80f, 0.3117f}, {1.85f, 0.3078f}, {1.90f, 0.3042f}, {1.95f, 0.3010f}, {2.00f, 0.2980f}, {2.05f, 0.2951f}, {2.10f, 0.2922f}, {2.15f, 0.2892f}, {2.20f, 0.2864f}, {2.25f, 0.2835f}, {2.30f, 0.2807f}, {2.35f, 0.2779f}, {2.40f, 0.2752f}, {2.45f, 0.2725f}, {2.50f, 0.2697f}, {2.55f, 0.2670f}, {2.60f, 0.2643f}, {2.65f, 0.2615f}, {2.70f, 0.2588f}, {2.75f, 0.2561f}, {2.80f, 0.2533f}, {2.85f, 0.2506f}, {2.90f, 0.2479f}, {2.95f, 0.2451f}, {3.00f, 0.2424f}, {3.10f, 0.2368f}, {3.20f, 0.2313f}, {3.30f, 0.2258f}, {3.40f, 0.2205f}, {3.50f, 0.2154f}, {3.60f, 0.2106f}, {3.70f, 0.2060f}, {3.80f, 0.2017f}, {3.90f, 0.1975f}, {4.00f, 0.1935f}, {4.20f, 0.1861f}, {4.40f, 0.1793f}, {4.60f, 0.1730f}, {4.80f, 0.1672f}, {5.00f, 0.1618f}};

template <std::size_t N> float Lookup(const float (&t)[N][2], float mach) {
    if (mach <= t[0][0]) { return t[0][1]; }
    if (mach >= t[N - 1][0]) { return t[N - 1][1]; }
    std::size_t lo = 0, hi = N - 1;
    while (hi - lo > 1) { const std::size_t mid = (lo + hi) / 2; (t[mid][0] <= mach ? lo : hi) = mid; }
    const float f = (mach - t[lo][0]) / (t[hi][0] - t[lo][0]);
    return t[lo][1] + (t[hi][1] - t[lo][1]) * f;
}
} // namespace

float DragCoefficient(DragModel model, float mach) { return model == DragModel::G1 ? Lookup(kG1, mach) : Lookup(kG7, mach); }

float Atmosphere::Density() const {
    const float celsius = temperatureK - 273.15f;
    const float saturation = 610.78f * std::exp(17.27f * celsius / (celsius + 237.3f)); // Tetens, Pa
    const float vapour = std::clamp(humidity, 0.0f, 1.0f) * saturation;
    return (pressurePa - vapour) / (287.058f * temperatureK) + vapour / (461.495f * temperatureK);
}
float Atmosphere::SpeedOfSound() const { return dsp::SpeedOfSound(temperatureK); }

// ---- terrain ---------------------------------------------------------------------------------------------------------

float Heightfield::HeightAt(float x, float z) const {
    if (width < 1 || depth < 1 || heights.size() < std::size_t(width) * std::size_t(depth)) { return -1e30f; }
    const float gx = std::clamp((x - origin.x) / cellSize, 0.0f, float(width - 1)), gz = std::clamp((z - origin.y) / cellSize, 0.0f, float(depth - 1));
    const int x0 = std::min(int(gx), width - 1), z0 = std::min(int(gz), depth - 1);
    const int x1 = std::min(x0 + 1, width - 1), z1 = std::min(z0 + 1, depth - 1);
    const float fx = gx - float(x0), fz = gz - float(z0);
    auto h = [&](int cx, int cz) { return heights[std::size_t(cz) * std::size_t(width) + std::size_t(cx)]; };
    return (h(x0, z0) * (1 - fx) + h(x1, z0) * fx) * (1 - fz) + (h(x0, z1) * (1 - fx) + h(x1, z1) * fx) * fz;
}

bool Heightfield::Segment(Vec3 p0, Vec3 p1, float& t) const {
    // March at half-cell steps along the ground (a bilinear surface bends inside a cell: half a cell catches it), then
    // bisect the step where the segment went under.
    const float run = std::sqrt((p1.x - p0.x) * (p1.x - p0.x) + (p1.z - p0.z) * (p1.z - p0.z));
    const int steps = std::max(1, int(std::ceil(run / (cellSize * 0.5f))));
    auto above = [&](float s) { const Vec3 p = p0 + (p1 - p0) * s; return p.y - HeightAt(p.x, p.z); };
    float prevS = 0.0f, prev = above(0.0f);
    if (prev < 0.0f) { t = 0.0f; return true; }
    for (int i = 1; i <= steps; ++i) {
        const float s = float(i) / float(steps), cur = above(s);
        if (cur < 0.0f) {
            float lo = prevS, hi = s;
            for (int k = 0; k < 20; ++k) { const float mid = (lo + hi) * 0.5f; (above(mid) < 0.0f ? hi : lo) = mid; }
            t = hi;
            return true;
        }
        prevS = s, prev = cur;
    }
    return false;
}

// ---- hitboxes --------------------------------------------------------------------------------------------------------

namespace {
/// Distance from point p to segment a-b.
float PointSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const float len2 = Dot(ab, ab);
    const float s = len2 > 0 ? std::clamp(Dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    return (p - (a + ab * s)).Length();
}
} // namespace

bool SegmentCapsule(Vec3 p0, Vec3 p1, const Capsule& c, float& t) {
    // The distance from a point moving along a line to a segment is convex in t: find its minimum (golden section),
    // and if that is inside the radius, the first crossing lies between 0 and there (bisection).
    auto d = [&](float s) { return PointSegment(p0 + (p1 - p0) * s, c.a, c.b) - c.radius; };
    if (d(0.0f) <= 0.0f) { t = 0.0f; return true; }
    float lo = 0.0f, hi = 1.0f;
    for (int k = 0; k < 32; ++k) {
        const float m1 = lo + (hi - lo) * 0.381966f, m2 = hi - (hi - lo) * 0.381966f;
        (d(m1) < d(m2) ? hi : lo) = d(m1) < d(m2) ? m2 : m1;
    }
    const float best = (lo + hi) * 0.5f;
    if (d(best) > 0.0f) { return false; }
    lo = 0.0f, hi = best;
    for (int k = 0; k < 24; ++k) { const float mid = (lo + hi) * 0.5f; (d(mid) <= 0.0f ? hi : lo) = mid; }
    t = hi;
    return true;
}

void HitboxHistory::Record(double time, std::span<const Capsule> capsules) {
    while (!m_frames.empty() && m_frames.front().time < time - double(seconds)) { m_frames.erase(m_frames.begin()); }
    if (!m_frames.empty() && m_frames.back().time >= time) { m_frames.back().capsules.assign(capsules.begin(), capsules.end()); return; }
    m_frames.push_back({time, std::vector<Capsule>(capsules.begin(), capsules.end())});
}

void HitboxHistory::At(double time, std::vector<Capsule>& out) const {
    out.clear();
    if (m_frames.empty()) { return; }
    if (time <= m_frames.front().time) { out = m_frames.front().capsules; return; }
    if (time >= m_frames.back().time) { out = m_frames.back().capsules; return; }
    std::size_t i = 1;
    while (m_frames[i].time < time) { ++i; }
    const Frame& a = m_frames[i - 1];
    const Frame& b = m_frames[i];
    const float f = float((time - a.time) / (b.time - a.time));
    out = a.capsules;
    for (std::size_t k = 0; k < out.size() && k < b.capsules.size(); ++k) {
        out[k].a = a.capsules[k].a + (b.capsules[k].a - a.capsules[k].a) * f;
        out[k].b = a.capsules[k].b + (b.capsules[k].b - a.capsules[k].b) * f;
    }
}

// ---- the system ------------------------------------------------------------------------------------------------------

std::uint32_t ProjectileSystem::Spawn(double time, Vec3 position, Vec3 velocity, std::uint16_t ammoType, std::uint32_t owner, float viewDelay) {
    const std::uint32_t id = m_next++;
    m_px.push_back(position.x), m_py.push_back(position.y), m_pz.push_back(position.z);
    m_vx.push_back(velocity.x), m_vy.push_back(velocity.y), m_vz.push_back(velocity.z);
    m_delay.push_back(std::max(viewDelay, 0.0f));
    m_time.push_back(time), m_born.push_back(time);
    m_id.push_back(id), m_owner.push_back(owner), m_ammo.push_back(ammoType);
    return id;
}

void ProjectileSystem::Remove(std::size_t i) {
    auto pop = [i](auto& v) { v[i] = v.back(); v.pop_back(); };
    pop(m_px), pop(m_py), pop(m_pz), pop(m_vx), pop(m_vy), pop(m_vz), pop(m_delay), pop(m_time), pop(m_born), pop(m_id), pop(m_owner), pop(m_ammo);
}

void ProjectileSystem::Step(double now, float dt, std::vector<Impact>& out) {
    const double end = now + double(dt);
    // the hitboxes each view delay sees this step (5 ms buckets: shots with similar delays share one broad phase)
    // (sets persist across steps per bucket: the tree is refitted, not rebuilt, while the capsule count stays)
    for (HitboxSet& s : m_sets) { s.used = false; }
    auto setFor = [&](float delay) -> const HitboxSet* {
        if (!hitboxes || hitboxes->Empty()) { return nullptr; }
        const int bucket = int(std::lround(delay * 200.0f));
        HitboxSet* s = nullptr;
        for (HitboxSet& x : m_sets) { if (x.bucket == bucket) { s = &x; break; } }
        if (s && s->used) { return s; }
        if (!s) { s = &m_sets.emplace_back(), s->bucket = bucket; }
        s->used = true;
        const std::size_t before = s->capsules.size();
        hitboxes->At(end - double(bucket) / 200.0, s->capsules);
        s->boxes.resize(s->capsules.size());
        for (std::size_t k = 0; k < s->capsules.size(); ++k) {
            const Capsule& c = s->capsules[k];
            const Vec3 r{c.radius, c.radius, c.radius};
            s->boxes[k] = {Min(c.a, c.b) - r, Max(c.a, c.b) + r};
        }
        if (before == s->capsules.size() && s->bvh.ItemCount() == before && s->bvh.Quality() < 1.5f) { s->bvh.Refit(s->boxes); } else { s->bvh.Build(s->boxes); }
        return s;
    };
    const Atmosphere air = atmosphere;
    for (std::size_t i = 0; i < m_id.size();) {
        const float h = float(end - m_time[i]);
        if (h <= 0.0f) { ++i; continue; } // (fired after this step)
        const Ammo a = m_ammo[i] < ammo.size() ? ammo[m_ammo[i]] : Ammo{};
        const Vec3 p0{m_px[i], m_py[i], m_pz[i]};
        Vec3 v{m_vx[i], m_vy[i], m_vz[i]};
        const Atmosphere local = atmosphereAt ? atmosphereAt(p0) : air;
        const float rho = local.Density(), sound = local.SpeedOfSound();
        const float k = a.ballisticCoefficient > 0 ? 3.14159265f * rho / (8.0f * a.ballisticCoefficient * 703.0696f) : 0.0f; // (lb/in^2 -> kg/m^2)
        auto accel = [&](Vec3 vel) {
            const Vec3 rel = vel - local.wind;
            const float speed = rel.Length();
            return gravity - rel * (k * speed * DragCoefficient(a.model, speed / sound));
        };
        // midpoint step (second order): drag changes fast at the muzzle
        const Vec3 vMid = v + accel(v) * (h * 0.5f);
        const Vec3 p1 = p0 + vMid * h;
        v = v + accel(vMid) * h;
        // the segment against terrain, world and hitboxes: the earliest hit wins
        float best = 2.0f;
        Impact hit;
        float t = 0.0f;
        if (terrain && terrain->Segment(p0, p1, t) && t < best) { best = t, hit.what = Impact::What::Terrain, hit.id = 0; }
        const Vec3 seg = p1 - p0;
        const float len = seg.Length();
        if (world && len > 0.0f) {
            const Vec3 dir = seg * (1.0f / len);
            world->Raycast(p0, dir, len, [&](std::uint32_t item, float enter) {
                const float te = enter / len;
                if (te < best) { best = te, hit.what = Impact::What::World, hit.id = item; }
            });
        }
        if (const HitboxSet* s = setFor(m_delay[i]); s && len > 0.0f) {
            const Vec3 dir = seg * (1.0f / len);
            s->bvh.Raycast(p0, dir, len, [&](std::uint32_t item, float) {
                float tc = 0.0f;
                if (SegmentCapsule(p0, p1, s->capsules[item], tc) && tc < best) { best = tc, hit.what = Impact::What::Hitbox, hit.id = s->capsules[item].id; }
            });
        }
        if (best <= 1.0f) {
            hit.projectile = m_id[i], hit.owner = m_owner[i];
            hit.point = p0 + seg * best;
            hit.velocity = Vec3{m_vx[i], m_vy[i], m_vz[i]} + (v - Vec3{m_vx[i], m_vy[i], m_vz[i]}) * best;
            hit.time = m_time[i] + double(h * best);
            out.push_back(hit);
            Remove(i);
            continue;
        }
        if (end - m_born[i] > double(a.maxSeconds)) {
            Impact e;
            e.what = Impact::What::Expired, e.projectile = m_id[i], e.owner = m_owner[i], e.point = p1, e.velocity = v, e.time = end;
            out.push_back(e);
            Remove(i);
            continue;
        }
        m_px[i] = p1.x, m_py[i] = p1.y, m_pz[i] = p1.z, m_vx[i] = v.x, m_vy[i] = v.y, m_vz[i] = v.z, m_time[i] = end;
        ++i;
    }
}

} // namespace macro::ballistics
