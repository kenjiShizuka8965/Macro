#include "macro/core/anim/Locomotion.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace macro::anim {
namespace {

constexpr float kLn2x4 = 2.7725887f; // 4 ln 2

float WrapAngle(float a) {
    constexpr float pi = 3.14159265f;
    a = std::fmod(a + pi, 2.0f * pi);
    return (a < 0 ? a + 2.0f * pi : a) - pi;
}

Vec3 Flat(Vec3 v, Vec3 up) { return v - up * Dot(v, up); }

/// Path state at time t: interpolated between samples, extrapolated with the end velocities outside them.
TrajectorySample At(std::span<const TrajectorySample> path, float t) {
    if (path.empty()) { return {}; }
    if (t <= path.front().time) {
        TrajectorySample s = path.front();
        s.position = s.position - s.velocity * (s.time - t), s.time = t;
        return s;
    }
    for (std::size_t i = 1; i < path.size(); ++i) {
        if (t <= path[i].time) {
            const TrajectorySample& a = path[i - 1];
            const TrajectorySample& b = path[i];
            const float w = (t - a.time) / std::max(b.time - a.time, 1e-6f);
            return {t, a.position + (b.position - a.position) * w, a.velocity + (b.velocity - a.velocity) * w, a.yaw + WrapAngle(b.yaw - a.yaw) * w};
        }
    }
    TrajectorySample s = path.back();
    s.position = s.position + s.velocity * (t - s.time), s.time = t;
    return s;
}

Vec3 QuatLog(Quat q) { // scaled axis (angle * axis), shortest way round
    if (q.w < 0) { q = {-q.x, -q.y, -q.z, -q.w}; }
    const float s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (s < 1e-7f) { return {q.x * 2.0f, q.y * 2.0f, q.z * 2.0f}; }
    const float angle = 2.0f * std::atan2(s, q.w);
    return Vec3{q.x, q.y, q.z} * (angle / s);
}
Quat QuatExp(Vec3 v) {
    const float angle = v.Length();
    if (angle < 1e-7f) { return Quat{v.x * 0.5f, v.y * 0.5f, v.z * 0.5f, 1.0f}.Normalized(); }
    return Quat::AxisAngle(v * (1.0f / angle), angle);
}

} // namespace

Vec3 QuatToScaledAxis(Quat q) { return QuatLog(q); }
Quat ScaledAxisToQuat(Vec3 v) { return QuatExp(v); }

float HalflifeToDamping(float halflife) { return kLn2x4 / std::max(halflife, 1e-5f); }

void SpringDamperExact(float& x, float& v, float goal, float halflife, float dt) {
    const float y = HalflifeToDamping(halflife) * 0.5f;
    const float j0 = x - goal, j1 = v + j0 * y, e = std::exp(-y * dt);
    x = e * (j0 + j1 * dt) + goal;
    v = e * (v - j1 * y * dt);
}

void DecaySpringExact(Vec3& x, Vec3& v, float halflife, float dt) {
    const float y = HalflifeToDamping(halflife) * 0.5f, e = std::exp(-y * dt);
    const Vec3 j1 = v + x * y;
    x = (x + j1 * dt) * e;
    v = (v - j1 * (y * dt)) * e;
}

// ---- CharacterSpring ---------------------------------------------------------------------------------------------

namespace {
/// Holden's spring_character_update: velocity springs to vGoal; position is its exact integral.
void CharacterStep(Vec3& x, Vec3& v, Vec3& a, Vec3 vGoal, float halflife, float dt) {
    const float y = HalflifeToDamping(halflife) * 0.5f, e = std::exp(-y * dt);
    const Vec3 j0 = v - vGoal, j1 = a + j0 * y;
    x = x + (j1 * -1.0f * (1.0f / (y * y)) + (j0 * -1.0f - j1 * dt) * (1.0f / y)) * e + j1 * (1.0f / (y * y)) + j0 * (1.0f / y) + vGoal * dt;
    v = (j0 + j1 * dt) * e + vGoal;
    a = (a - j1 * (y * dt)) * e;
}
} // namespace

void CharacterSpring::Update(Vec3 desiredVelocity, float desiredYaw, float dt) {
    CharacterStep(position, velocity, acceleration, desiredVelocity, halflife, dt);
    const float goal = yaw + WrapAngle(desiredYaw - yaw); // (the short way round)
    SpringDamperExact(yaw, yawVelocity, goal, yawHalflife, dt);
    yaw = WrapAngle(yaw);
}

void CharacterSpring::Predict(Vec3 desiredVelocity, float desiredYaw, float step, std::span<TrajectorySample> out) const {
    const float goal = yaw + WrapAngle(desiredYaw - yaw);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const float t = step * float(i + 1);
        Vec3 x = position, v = velocity, a = acceleration;
        CharacterStep(x, v, a, desiredVelocity, halflife, t); // (exact: one evaluation per sample, any t)
        float r = yaw, rv = yawVelocity;
        SpringDamperExact(r, rv, goal, yawHalflife, t);
        out[i] = {t, x, v, WrapAngle(r)};
    }
}

const char* TerrainName(Terrain t) {
    switch (t) {
    case Terrain::Flat: return "flat";
    case Terrain::Slope: return "slope";
    case Terrain::StairUp: return "stairs up";
    case Terrain::StairDown: return "stairs down";
    case Terrain::Gap: return "gap";
    }
    return "?";
}

// ---- FootstepPlanner ---------------------------------------------------------------------------------------------

const Foothold* FootstepPlanner::Next(int side) const {
    for (const Foothold& f : m_footholds) {
        if (f.side == side) { return &f; }
    }
    return nullptr;
}

void FootstepPlanner::Plan(std::span<const TrajectorySample> path, Vec3 up, const IAnimationProbe& probe, int nextSide, float toNextFootfall, float ground) {
    const Settings& s = settings;
    const float maxStep = s.maxStep * scale, spacing = s.probeSpacing * scale, range = s.probeRange * scale, riserMin = s.riserMin * scale;
    const float halfFoot = 0.5f * s.contactLength * scale, margin = s.treadMargin * scale;
    const int samples = std::max(3, int(std::lround(2.0f * range / spacing)) + 1);
    m_footholds.clear();
    m_rays = 0;
    std::vector<Cached> next;
    next.reserve(std::size_t(std::max(s.footfalls, 0)));
    float ref = ground; // the support height the next foot leaves from
    float plannedSpan = 0, nominalSpan = 0;
    float firstPlanned = 0, firstNominal = 0;
    Vec3 firstFwd{};
    bool haveFirst = false;
    for (int k = 0; k < s.footfalls; ++k) {
        const float t = toNextFootfall + float(k) * s.stepPeriod;
        const TrajectorySample at = At(path, t);
        Vec3 fwd = Flat(at.velocity, up);
        if (fwd.Length() < 0.05f) { fwd = Flat(Vec3{-std::sin(at.yaw), 0, -std::cos(at.yaw)}, up); }
        fwd = fwd.Normalized();
        const Vec3 right = Cross(fwd, up).Normalized();
        const int side = (nextSide + k) & 1;
        const Vec3 nominal = Flat(at.position, up) + right * ((side == 1 ? 1.0f : -1.0f) * s.hipHalfWidth * scale);
        // Cached: the same footfall planned last time from (nearly) the same spot and support height - steady walking
        // probes about one new footfall per step instead of all of them every frame.
        const float tol = s.reuseDistance * scale;
        const Cached* hit = nullptr;
        for (const Cached& c : m_cache) {
            if (c.foothold.side == side && (c.nominal - nominal).Length() < tol && std::fabs(c.ref - ref) < 0.25f * tol) { hit = &c; break; }
        }
        if (hit) {
            Foothold f = hit->foothold;
            f.time = t;
            next.push_back({f, hit->nominal, hit->ref}); // (the spot it was probed from: drift past tol re-probes)
            if (f.valid) {
                ref = Dot(f.point, up);
                const float plannedAlong = Dot(Flat(f.point, up), fwd), nominalAlong = Dot(nominal, fwd);
                if (!haveFirst) { firstPlanned = plannedAlong, firstNominal = nominalAlong, firstFwd = fwd, haveFirst = true; }
                else if (Dot(fwd, firstFwd) > 0.7f) { plannedSpan = plannedAlong - firstPlanned, nominalSpan = nominalAlong - firstNominal; }
            }
            m_footholds.push_back(f);
            continue;
        }
        const float refBefore = ref;
        // Whiskers: down-casts along the path around the footfall, from a step above the support height.
        m_whiskers.clear();
        for (int j = 0; j < samples; ++j) {
            const float along = -range + float(j) * spacing;
            m_whiskers.push_back({nominal + fwd * along + up * (ref + maxStep), up * -1.0f, 2.0f * maxStep});
        }
        m_hits.assign(m_whiskers.size(), std::nullopt);
        probe.RaycastBatch(m_whiskers, m_hits);
        m_rays += std::uint32_t(m_whiskers.size());
        auto height = [&](int j) { return m_hits[std::size_t(j)] ? Dot(m_hits[std::size_t(j)]->point, up) : NAN; };
        auto heightAt = [&](float along) {
            ++m_rays;
            const auto h = probe.Raycast(nominal + fwd * along + up * (ref + maxStep), up * -1.0f, 2.0f * maxStep);
            return h ? Dot(h->point, up) : NAN;
        };
        // Treads: runs of whiskers at one height (a jump of riserMin between neighbours is a stair edge).
        struct Run { int first, last; float h; float back, front; bool edgeBack, edgeFront; };
        std::vector<Run> runs;
        for (int j = 0; j < samples; ++j) {
            const float h = height(j);
            if (std::isnan(h)) { continue; }
            if (!runs.empty() && runs.back().last == j - 1 && std::fabs(h - height(j - 1)) < riserMin * 0.5f) { runs.back().last = j; continue; }
            runs.push_back({j, j, h, 0, 0, false, false});
        }
        const float lo = -range, hi = range;
        auto edge = [&](int a, int b) { // refine the edge between whisker a and b (b = a + 1) by bisection
            float x0 = -range + float(a) * spacing, x1 = -range + float(b) * spacing;
            const float ha = height(a);
            for (int it = 0; it < 4; ++it) {
                const float m = 0.5f * (x0 + x1), hm = heightAt(m);
                if (!std::isnan(hm) && std::fabs(hm - ha) < riserMin * 0.5f) { x0 = m; } else { x1 = m; }
            }
            return 0.5f * (x0 + x1);
        };
        for (std::size_t r = 0; r < runs.size(); ++r) {
            Run& run = runs[r];
            run.h = height((run.first + run.last) / 2);
            run.edgeBack = run.first > 0, run.edgeFront = run.last < samples - 1; // (a whisker window bound is no edge)
            run.back = run.edgeBack ? edge(run.first - 1, run.first) : lo - 1.0f;
            run.front = run.edgeFront ? edge(run.last, run.last + 1) : hi + 1.0f;
        }
        Foothold f;
        f.time = t, f.side = side, f.point = nominal + up * ref;
        // Candidates: the nominal point clamped into each reachable tread (foot clear of nose and riser); the
        // nearest wins, so a footfall short of a riser moves back onto its tread or on to the next one.
        float bestAlong = 0, bestCost = 1e9f;
        const Run* best = nullptr;
        for (const Run& run : runs) {
            if (std::fabs(run.h - ref) > maxStep) { continue; } // a wall or a drop too deep for one step
            const float a = run.back + halfFoot + margin, b = run.front - halfFoot - margin;
            const float along = a <= b ? std::clamp(0.0f, a, b) : 0.5f * (run.back + run.front);
            const float cost = std::fabs(along) + (a <= b ? 0.0f : 0.2f); // (a tread too short for the foot: last resort)
            if (cost < bestCost) { bestCost = cost, bestAlong = along, best = &run; }
        }
        if (!best || bestCost > range) {
            f.kind = Terrain::Gap, f.valid = false;
        } else {
            f.valid = true;
            f.point = nominal + fwd * bestAlong;
            f.point = f.point - up * Dot(f.point, up) + up * best->h;
            const int j = std::clamp(int(std::lround((bestAlong + range) / spacing)), best->first, best->last);
            f.normal = m_hits[std::size_t(j)] ? m_hits[std::size_t(j)]->normal : up;
            const float dh = best->h - ref;
            // Stairs: the tread is bounded by a jump on the side the foot came from; a slope rises smoothly instead.
            // (walking forward, up or down, the edge is behind the tread: the whisker before it is the last tread)
            const float behind = best->edgeBack ? height(best->first - 1) : NAN;
            float riser = std::isnan(behind) ? 0.0f : best->h - behind;
            if (riser == 0.0f && std::fabs(dh) >= riserMin * 0.75f && !m_footholds.empty() && m_footholds.back().valid) {
                // the edge is outside the whiskers (a long landing): look along the way from the last foothold
                const Vec3 from = Flat(m_footholds.back().point, up), to = Flat(f.point, up);
                const int n = std::clamp(int((to - from).Length() / spacing), 2, 16);
                float prev = ref;
                for (int q = 1; q <= n; ++q) {
                    ++m_rays;
                    const auto h = probe.Raycast(from + (to - from) * (float(q) / float(n)) + up * (std::max(ref, best->h) + maxStep), up * -1.0f, 2.0f * maxStep + std::fabs(dh));
                    if (!h) { continue; }
                    const float hq = Dot(h->point, up);
                    if (std::fabs(hq - prev) >= riserMin) { riser = hq - prev; break; }
                    prev = hq;
                }
            }
            if (std::fabs(dh) >= riserMin * 0.75f && std::fabs(riser) >= riserMin) {
                f.kind = dh > 0 ? Terrain::StairUp : Terrain::StairDown, f.riser = std::fabs(riser);
            } else if (std::fabs(dh) >= riserMin * 0.75f || Dot(f.normal, up) < s.slopeNormal) {
                f.kind = Terrain::Slope;
            } else {
                f.kind = Terrain::Flat;
            }
            ref = best->h;
            const float plannedAlong = Dot(Flat(f.point, up), fwd), nominalAlong = Dot(nominal, fwd);
            if (!haveFirst) { firstPlanned = plannedAlong, firstNominal = nominalAlong, firstFwd = fwd, haveFirst = true; }
            else if (Dot(fwd, firstFwd) > 0.7f) { plannedSpan = plannedAlong - firstPlanned, nominalSpan = nominalAlong - firstNominal; }
        }
        m_footholds.push_back(f);
        next.push_back({f, nominal, refBefore});
    }
    m_cache.swap(next);
    m_strideScale = nominalSpan > 1e-3f ? std::clamp(plannedSpan / nominalSpan, 0.5f, 1.5f) : 1.0f;
}

// ---- Inertializer ------------------------------------------------------------------------------------------------

void Inertializer::Transition(std::span<const Vec3> fromT, std::span<const Quat> fromR, std::span<const Vec3> toT, std::span<const Quat> toR,
                              std::span<const Vec3> fromTVel, std::span<const Vec3> fromRVel) {
    const std::size_t n = std::min(fromT.size(), toT.size()), m = std::min(fromR.size(), toR.size());
    // (pass as `from` what was shown, a still-decaying offset included: a switch mid-transition stays smooth)
    m_offT.assign(n, {}), m_velT.assign(n, {}), m_offR.assign(m, {}), m_velR.assign(m, {});
    for (std::size_t i = 0; i < n; ++i) {
        m_offT[i] = fromT[i] - toT[i];
        if (i < fromTVel.size()) { m_velT[i] = fromTVel[i]; }
    }
    for (std::size_t i = 0; i < m; ++i) {
        m_offR[i] = QuatLog(fromR[i] * toR[i].Conjugate());
        if (i < fromRVel.size()) { m_velR[i] = fromRVel[i]; }
    }
    m_active = true;
}

void Inertializer::Apply(std::span<Vec3> translation, std::span<Quat> rotation, float dt) {
    if (!m_active) { return; }
    float largest = 0;
    for (std::size_t i = 0; i < m_offT.size() && i < translation.size(); ++i) {
        DecaySpringExact(m_offT[i], m_velT[i], halflife, dt);
        translation[i] = translation[i] + m_offT[i];
        largest = std::max(largest, m_offT[i].Length());
    }
    for (std::size_t i = 0; i < m_offR.size() && i < rotation.size(); ++i) {
        DecaySpringExact(m_offR[i], m_velR[i], halflife, dt);
        rotation[i] = (QuatExp(m_offR[i]) * rotation[i]).Normalized();
        largest = std::max(largest, m_offR[i].Length());
    }
    if (largest < 1e-5f) { m_active = false; }
}

void Inertializer::Transition(const Pose& from, const Pose& to, const Pose* fromPrevious, float dt) {
    const std::size_t n = std::min(from.size(), to.size());
    const bool vel = fromPrevious && fromPrevious->size() >= n && dt > 0;
    m_offT.assign(n, {}), m_velT.assign(n, {}), m_offR.assign(n, {}), m_velR.assign(n, {});
    for (std::size_t i = 0; i < n; ++i) {
        m_offT[i] = from[i].translation - to[i].translation;
        m_offR[i] = QuatLog(from[i].rotation * to[i].rotation.Conjugate());
        if (vel) {
            m_velT[i] = (from[i].translation - (*fromPrevious)[i].translation) * (1.0f / dt);
            m_velR[i] = QuatLog(from[i].rotation * (*fromPrevious)[i].rotation.Conjugate()) * (1.0f / dt);
        }
    }
    m_active = true;
}

void Inertializer::Apply(Pose& pose, float dt) {
    if (!m_active) { return; }
    float largest = 0;
    for (std::size_t i = 0; i < m_offT.size() && i < pose.size(); ++i) {
        DecaySpringExact(m_offT[i], m_velT[i], halflife, dt);
        DecaySpringExact(m_offR[i], m_velR[i], halflife, dt);
        pose[i].translation = pose[i].translation + m_offT[i];
        pose[i].rotation = (QuatExp(m_offR[i]) * pose[i].rotation).Normalized();
        largest = std::max({largest, m_offT[i].Length(), m_offR[i].Length(), m_velT[i].Length() * 0.05f, m_velR[i].Length() * 0.05f});
    }
    if (largest < 1e-5f) { m_active = false; }
}

} // namespace macro::anim
