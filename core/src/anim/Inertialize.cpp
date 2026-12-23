#include "macro/core/anim/Inertialize.hpp"

#include <algorithm>
#include <cmath>

namespace macro::anim {
namespace {

constexpr float kLn2x4 = 2.7725887f; // 4 ln 2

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
