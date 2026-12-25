#include "macro/core/CameraRigs.hpp"

#include <algorithm>
#include <cmath>

namespace macro::cam {
namespace {

constexpr float kPi = 3.14159265f;

float Noise1(float t, std::uint32_t seed) { // smooth value noise in -1..1
    auto h = [seed](std::int32_t i) {
        std::uint32_t x = std::uint32_t(i) * 0x9E3779B1u ^ seed * 0x85EBCA77u;
        x ^= x >> 15, x *= 0x2C1B3C6Du, x ^= x >> 12, x *= 0x297A2D39u, x ^= x >> 15;
        return float(x & 0xffffff) / float(0x7fffff) - 1.0f;
    };
    const float f = std::floor(t), u = t - f;
    const float s = u * u * (3.0f - 2.0f * u);
    const std::int32_t i = std::int32_t(f);
    return h(i) + (h(i + 1) - h(i)) * s;
}

} // namespace

Quat LookRotation(Vec3 d) {
    const float len = d.Length();
    if (len < 1e-6f) { return {}; }
    d = d / len;
    const float yaw = std::atan2(-d.x, -d.z), pitch = std::asin(std::clamp(d.y, -1.0f, 1.0f));
    return Quat::Euler(yaw, pitch);
}

float SmoothDamp(float current, float target, float& velocity, float smoothTime, float dt) {
    if (dt <= 0.0f) { return current; }
    smoothTime = std::max(smoothTime, 1e-4f);
    const float omega = 2.0f / smoothTime, x = omega * dt;
    const float e = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
    const float change = current - target;
    const float temp = (velocity + omega * change) * dt;
    velocity = (velocity - omega * temp) * e;
    float out = target + (change + temp) * e;
    if ((target - current > 0.0f) == (out > target)) { out = target, velocity = 0.0f; } // (never overshoot)
    return out;
}
Vec3 SmoothDamp(Vec3 c, Vec3 t, Vec3& v, float st, float dt) { return {SmoothDamp(c.x, t.x, v.x, st, dt), SmoothDamp(c.y, t.y, v.y, st, dt), SmoothDamp(c.z, t.z, v.z, st, dt)}; }
Vec2 SmoothDamp(Vec2 c, Vec2 t, Vec2& v, float st, float dt) { return {SmoothDamp(c.x, t.x, v.x, st, dt), SmoothDamp(c.y, t.y, v.y, st, dt)}; }
float SmoothDampAngle(float current, float target, float& velocity, float smoothTime, float dt) {
    float delta = std::remainder(target - current, 2.0f * kPi);
    return SmoothDamp(current, current + delta, velocity, smoothTime, dt);
}

// --- shake ------------------------------------------------------------------------------------------------------------
void Shake::Update(float dt) { m_trauma = std::max(0.0f, m_trauma - decay * dt), m_time += dt; }

Pose Shake::Apply(const Pose& pose, const Comfort& comfort) const {
    const float s = m_trauma * m_trauma * std::clamp(comfort.shake, 0.0f, 1.0f);
    if (s <= 0.0f) { return pose; }
    const float t = m_time * frequency;
    Pose out = pose;
    out.rotation = (pose.rotation * Quat::Euler(maxAngle * s * Noise1(t, 1), maxAngle * s * Noise1(t, 2), maxAngle * s * Noise1(t, 3))).Normalized();
    out.position = pose.position + pose.rotation.Rotate(Vec3{Noise1(t, 4), Noise1(t, 5), 0} * (maxOffset * s));
    return out;
}

// --- first person -----------------------------------------------------------------------------------------------------
void FirstPersonRig::Look(float dYaw, float dPitch) {
    yaw = std::remainder(yaw + dYaw, 2.0f * kPi);
    pitch = std::clamp(pitch + dPitch, -maxPitch, maxPitch);
}

Pose FirstPersonRig::Update(Vec3 body, float speed, bool grounded, float lean, float aim, float dt, const Comfort& comfort) {
    const float motion = std::clamp(comfort.motion, 0.0f, 1.0f);
    // head bob: a step cycle from distance travelled, faded in and out with movement
    m_phase = std::fmod(m_phase + (grounded ? speed * dt / std::max(bobStride, 0.1f) : 0.0f) * 2.0f * kPi, 4.0f * kPi);
    m_bobScale += ((grounded ? std::min(speed / 4.0f, 1.0f) : 0.0f) - m_bobScale) * std::min(1.0f, dt * 8.0f);
    const float bobY = std::fabs(std::sin(m_phase)) * bobAmount * m_bobScale * motion;
    const float bobX = std::sin(m_phase * 0.5f) * bobAmount * 0.6f * m_bobScale * motion;
    // landing dip: a quick spring down and back
    if (grounded && !m_wasGrounded) { m_dipVel -= 1.2f * motion; }
    m_wasGrounded = grounded;
    for (float left = dt; left > 0.0f; left -= 1.0f / 120.0f) { // (a stiff spring: small semi-implicit steps)
        const float h = std::min(left, 1.0f / 120.0f);
        m_dipVel += (-m_dip * 120.0f - m_dipVel * 18.0f) * h;
        m_dip += m_dipVel * h;
    }
    m_lean = SmoothDamp(m_lean, std::clamp(lean, -1.0f, 1.0f), m_leanVel, 0.12f, dt);
    m_aim = SmoothDamp(m_aim, std::clamp(aim, 0.0f, 1.0f), m_aimVel, 0.08f, dt);
    Pose p;
    const Quat look = Quat::Euler(yaw, pitch, m_lean * leanAngle * motion); // (roll about -Z: leaning right dips the right side)
    const Quat yawOnly = Quat::Euler(yaw, 0.0f);
    const float aimDamp = 1.0f - 0.8f * m_aim; // (aiming steadies the bob)
    p.position = body + Vec3{0, eyeHeight + (bobY + m_dip) * aimDamp, 0} + yawOnly.Rotate(Vec3{bobX * aimDamp + m_lean * leanOffset, 0, 0});
    p.rotation = look;
    p.fovY = fov + (aimFov - fov) * m_aim;
    return p;
}

// --- third person -----------------------------------------------------------------------------------------------------
void ThirdPersonRig::Look(float dYaw, float dPitch) {
    yaw = std::remainder(yaw + dYaw, 2.0f * kPi);
    pitch = std::clamp(pitch + dPitch, minPitch, maxPitch);
}

Pose ThirdPersonRig::Update(Vec3 target, float dt, const SphereCast& cast, const Vec3* lockOn) {
    const Vec3 pivotGoal = target + pivotOffset;
    if (!m_started) { m_pivot = pivotGoal, m_arm = distance, m_shoulder = shoulder, m_started = true; }
    m_pivot = SmoothDamp(m_pivot, pivotGoal, m_pivotVel, followTime, dt);
    m_shoulder = SmoothDamp(m_shoulder, shoulder, m_shoulderVel, 0.15f, dt);
    if (lockOn) { // turn to face the locked target from behind the character
        const Vec3 to = *lockOn - m_pivot;
        if (to.x * to.x + to.z * to.z > 1e-4f) { yaw = SmoothDampAngle(yaw, std::atan2(-to.x, -to.z), m_yawVel, 0.2f, dt); }
    }
    const Quat orient = Quat::Euler(yaw, pitch);
    const Vec3 back = orient.Rotate({0, 0, 1}), right = orient.Rotate({1, 0, 0});
    const Vec3 shoulderPoint = m_pivot + right * m_shoulder;
    // the arm: pulled in at once by a hit, eased back out
    float want = distance;
    if (cast) {
        const float side = cast(m_pivot, shoulderPoint, probeRadius); // (the shoulder offset can hit a wall too)
        const Vec3 start = m_pivot + right * (m_shoulder * side);
        want = std::max(minDistance, distance * cast(start, start + back * distance, probeRadius));
    }
    if (want < m_arm) { m_arm = want, m_armVel = 0.0f; } else { m_arm = SmoothDamp(m_arm, want, m_armVel, recoverTime, dt); }
    Pose p;
    p.position = shoulderPoint + back * m_arm;
    p.rotation = orient;
    if (lockOn) { p.rotation = Slerp(orient, LookRotation((*lockOn + m_pivot) * 0.5f - p.position), 0.5f); }
    p.fovY = fov;
    return p;
}

// --- top-down ---------------------------------------------------------------------------------------------------------
Pose TopDownRig::Update(Vec3 target, Vec3 velocity, float dt) {
    if (!m_started) { m_focus = target, m_started = true; }
    m_lead = SmoothDamp(m_lead, Vec3{velocity.x, 0, velocity.z} * lookAhead, m_leadVel, 0.4f, dt);
    const Vec3 goal = target + m_lead;
    // dead zone (in the ground plane): follow only the part of the offset outside it
    Vec3 off = goal - m_focus;
    const float d = std::sqrt(off.x * off.x + off.z * off.z);
    Vec3 want = m_focus;
    if (d > deadZone) { want = m_focus + Vec3{off.x, 0, off.z} * ((d - deadZone) / d); }
    want.y = goal.y;
    m_focus = SmoothDamp(m_focus, want, m_focusVel, followTime, dt);
    Pose p;
    p.rotation = Quat::Euler(yaw, pitch);
    const Vec3 fwd = p.rotation.Rotate({0, 0, -1});
    const float along = height / std::max(std::fabs(fwd.y), 0.05f); // keep `height` above the focus
    p.position = m_focus - fwd * along;
    p.fovY = fov;
    return p;
}

// --- side-scroller ----------------------------------------------------------------------------------------------------
Vec2 SideScrollerRig::Update(Vec2 player, int facing, bool grounded, float dt, Vec2 viewHalf) {
    if (!m_started) { m_target = m_centre = player, m_started = true; }
    m_ahead = SmoothDamp(m_ahead, float(facing > 0 ? 1 : facing < 0 ? -1 : 0) * lookAhead, m_aheadVel, lookAheadTime, dt);
    // the window moves only when the player pushes its edges
    const Vec2 rel = player - m_target; // (m_target: the dead-zone window's centre)
    if (rel.x > window.x) { m_target.x += rel.x - window.x; } else if (rel.x < -window.x) { m_target.x += rel.x + window.x; }
    const bool farOut = std::fabs(player.y - m_target.y) > window.y * 2.5f;
    if (!snapToPlatforms || grounded || farOut) {
        if (rel.y > window.y) { m_target.y += rel.y - window.y; } else if (rel.y < -window.y) { m_target.y += rel.y + window.y; }
        if (snapToPlatforms && grounded) { m_target.y += (player.y - m_target.y) * std::min(1.0f, dt * 4.0f); } // (settle on the platform)
    }
    Vec2 goal{m_target.x + m_ahead, m_target.y};
    // level bounds: the view never shows past them
    const float lo = bounds.min.x + viewHalf.x, hi = bounds.max.x - viewHalf.x;
    goal.x = lo <= hi ? std::clamp(goal.x, lo, hi) : (bounds.min.x + bounds.max.x) * 0.5f;
    const float blo = bounds.min.y + viewHalf.y, bhi = bounds.max.y - viewHalf.y;
    goal.y = blo <= bhi ? std::clamp(goal.y, blo, bhi) : (bounds.min.y + bounds.max.y) * 0.5f;
    m_centre = SmoothDamp(m_centre, goal, m_vel, followTime, dt);
    return m_centre;
}

// --- orbit ------------------------------------------------------------------------------------------------------------
void OrbitRig::Orbit(float dYaw, float dPitch) { yaw = std::remainder(yaw + dYaw, 2.0f * kPi), pitch = std::clamp(pitch + dPitch, -1.5f, 0.2f); }
void OrbitRig::Zoom(float notches) { distance = std::clamp(distance * std::pow(0.9f, notches), minDistance, maxDistance); }
void OrbitRig::Pan(Vec2 d) {
    const Vec3 right = Quat::Euler(yaw, 0).Rotate({1, 0, 0}), forward = Quat::Euler(yaw, 0).Rotate({0, 0, -1});
    target = target + right * d.x + forward * d.y;
}
Pose OrbitRig::Update(float dt) {
    if (m_distance < 0.0f) { m_distance = distance, m_target = target; }
    m_target = SmoothDamp(m_target, target, m_targetVel, smoothTime, dt);
    m_distance = SmoothDamp(m_distance, distance, m_distanceVel, smoothTime, dt);
    Pose p;
    p.rotation = Quat::Euler(yaw, pitch);
    p.position = m_target - p.rotation.Rotate({0, 0, -1}) * m_distance;
    p.fovY = fov;
    return p;
}

// --- rail -------------------------------------------------------------------------------------------------------------
Vec3 RailRig::PointAt(float t) const {
    if (points.empty()) { return {}; }
    if (points.size() == 1) { return points[0]; }
    const float f = std::clamp(t, 0.0f, 1.0f) * float(points.size() - 1);
    const std::size_t i = std::min(std::size_t(f), points.size() - 2);
    const float u = f - float(i);
    const Vec3 p0 = points[i == 0 ? 0 : i - 1], p1 = points[i], p2 = points[i + 1], p3 = points[std::min(i + 2, points.size() - 1)];
    const float u2 = u * u, u3 = u2 * u;
    return (p1 * 2.0f + (p2 - p0) * u + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * u2 + (p1 * 3.0f - p0 - p2 * 3.0f + p3) * u3) * 0.5f;
}

float RailRig::Closest(Vec3 p) const {
    if (points.size() < 2) { return 0.0f; }
    const int samples = int(points.size()) * 16;
    float best = 0.0f, bestD = 1e30f;
    for (int i = 0; i <= samples; ++i) {
        const float t = float(i) / float(samples);
        const float d = (PointAt(t) - p).LengthSquared();
        if (d < bestD) { bestD = d, best = t; }
    }
    // refine between the neighbours
    float lo = std::max(0.0f, best - 1.0f / float(samples)), hi = std::min(1.0f, best + 1.0f / float(samples));
    for (int k = 0; k < 20; ++k) {
        const float a = lo + (hi - lo) / 3.0f, b = hi - (hi - lo) / 3.0f;
        if ((PointAt(a) - p).LengthSquared() < (PointAt(b) - p).LengthSquared()) { hi = b; } else { lo = a; }
    }
    return (lo + hi) * 0.5f;
}

Pose RailRig::Update(Vec3 target, float dt) {
    const float want = Closest(target);
    if (m_t < 0.0f) { m_t = want; }
    m_t = SmoothDamp(m_t, want, m_tVel, followTime, dt);
    Pose p;
    p.position = PointAt(m_t);
    p.rotation = LookRotation(target - p.position);
    p.fovY = fov;
    return p;
}

// --- framing ----------------------------------------------------------------------------------------------------------
Framing FrameGroup(std::span<const Vec3> points, Vec3 direction, float fovY, float aspect, float margin) {
    Framing f;
    if (points.empty()) { return f; }
    const Quat rot = LookRotation(direction);
    const Vec3 right = rot.Rotate({1, 0, 0}), up = rot.Rotate({0, 1, 0}), fwd = rot.Rotate({0, 0, -1});
    float minR = 1e30f, maxR = -1e30f, minU = 1e30f, maxU = -1e30f, minF = 1e30f, maxF = -1e30f;
    for (const Vec3& p : points) {
        const float r = Dot(p, right), u = Dot(p, up), d = Dot(p, fwd);
        minR = std::min(minR, r), maxR = std::max(maxR, r), minU = std::min(minU, u), maxU = std::max(maxU, u), minF = std::min(minF, d), maxF = std::max(maxF, d);
    }
    f.centre = right * ((minR + maxR) * 0.5f) + up * ((minU + maxU) * 0.5f) + fwd * ((minF + maxF) * 0.5f);
    const float halfW = (maxR - minR) * 0.5f + margin, halfH = (maxU - minU) * 0.5f + margin;
    const float tanV = std::tan(fovY * 0.5f), tanH = tanV * std::max(aspect, 1e-3f);
    // distance to the group's front plane so both extents fit, plus half its depth
    f.distance = std::max(halfH / tanV, halfW / tanH) + (maxF - minF) * 0.5f;
    return f;
}

} // namespace macro::cam
