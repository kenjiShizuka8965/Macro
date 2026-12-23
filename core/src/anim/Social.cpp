#include "macro/core/anim/Social.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/anim/Inertialize.hpp"

namespace macro::anim {
namespace {
Vec3 Flat(Vec3 v, Vec3 up) { return v - up * Dot(v, up); }
float ArmLength(const PoseEditor& p, const HumanoidRig& rig, int side) {
    const std::size_t i = std::size_t(side);
    return (p.Position(rig.lowerArm[i]) - p.Position(rig.upperArm[i])).Length() + (p.Position(rig.hand[i]) - p.Position(rig.lowerArm[i])).Length();
}
} // namespace

// ---- LeanOnWall --------------------------------------------------------------------------------------------------

void LeanOnWall::Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 facing, Vec3 up, bool moving, float dt) {
    const int spine = rig.spine >= 0 ? rig.spine : rig.chest;
    if (rig.hips < 0 || spine < 0) { return; }
    const int chestBone = rig.chest >= 0 ? rig.chest : spine;
    const Vec3 chest = pose.Position(chestBone);
    const Vec3 fwd = Flat(facing, up).Normalized(), right = Cross(fwd, up).Normalized();
    // the nearest wall behind or beside the chest (only near-vertical surfaces)
    if (m_weight <= 0.0f || !m_have) {
        m_have = false;
        float best = settings.reach * scale;
        for (const Vec3 dir : {fwd * -1.0f, right, right * -1.0f}) {
            const auto h = probe.Raycast(chest, dir, settings.reach * scale);
            if (h && std::fabs(Dot(h->normal, up)) < 0.3f && h->distance < best) { best = h->distance, m_point = h->point, m_normal = Flat(h->normal, up).Normalized(), m_have = true; }
        }
    }
    m_still = moving ? 0.0f : m_still + dt;
    const float target = m_have && m_still >= settings.settleSeconds ? 1.0f : 0.0f;
    const float rate = dt / std::max(settings.blendSeconds, 1e-3f);
    m_weight = target > m_weight ? std::min(target, m_weight + rate) : std::max(target, m_weight - rate);
    if (m_weight <= 0.0f || !m_have) { return; }
    const float w = m_weight * m_weight * (3.0f - 2.0f * m_weight); // (eased)
    const Vec3 toWall = m_normal * -1.0f;
    const float gap = std::max(0.0f, Dot(m_point - chest, toWall) - settings.backThickness * scale); // back surface -> wall
    // the spine tips up to half the gap (as far as maxTilt allows), the hips carry the rest (weight onto the wall)
    const float height = std::max(0.05f * scale, Dot(chest - pose.Position(spine), up)); // (the spine turns about its own joint)
    const float tilt = std::min(settings.maxTilt, std::atan2(gap * 0.5f, height));
    pose.TranslateWorld(rig.hips, toWall * ((gap - height * std::sin(tilt)) * w));
    pose.RotateWorld(spine, Quat::AxisAngle(Cross(up, toWall).Normalized(), tilt * w));
}

// ---- BumpReaction ------------------------------------------------------------------------------------------------

void BumpReaction::Bump(const PoseEditor& pose, const HumanoidRig& rig, Vec3 point, Vec3 velocity, Vec3 up) {
    if (rig.hips < 0) { return; }
    Vec3 push = Flat(velocity, up);
    const float speed = push.Length();
    if (speed < 1e-3f) { return; }
    push = push * (1.0f / speed);
    // the upper body tips along the push; a push off to one side also twists it a little
    const Vec3 lever = Flat(point - pose.Position(rig.hips), up);
    Vec3 axis = Cross(up, push) + up * (Dot(Cross(lever, push), up) * 0.5f);
    if (axis.Length() < 1e-4f) { return; }
    axis = axis.Normalized();
    const float peak = std::min(strength * speed, maxAngle);
    const float y = HalflifeToDamping(halflife) * 0.5f;
    m_velocity = m_velocity + axis * (peak * 2.7182818f * y); // (a critically damped spring kicked this hard peaks at `peak`)
}

void BumpReaction::Update(PoseEditor& pose, const HumanoidRig& rig, float dt) {
    DecaySpringExact(m_offset, m_velocity, halflife, dt);
    if (m_offset.Length() > maxAngle) { m_offset = m_offset * (maxAngle / m_offset.Length()); }
    const int spine = rig.spine >= 0 ? rig.spine : rig.chest;
    if (spine < 0 || m_offset.Length() < 1e-5f) { return; }
    pose.RotateWorld(spine, ScaledAxisToQuat(m_offset));
}

// ---- HandHold ----------------------------------------------------------------------------------------------------

HandHoldGrip HandHold(const PoseEditor& a, const HumanoidRig& rigA, int sideA, const PoseEditor& b, const HumanoidRig& rigB, int sideB, Vec3 up) {
    HandHoldGrip g;
    if (!rigA.HasArms() || !rigB.HasArms()) { return g; }
    const Vec3 sa = a.Position(rigA.upperArm[std::size_t(sideA)]), sb = b.Position(rigB.upperArm[std::size_t(sideB)]);
    const float la = ArmLength(a, rigA, sideA), lb = ArmLength(b, rigB, sideB);
    Vec3 p = (sa + sb) * 0.5f;
    // hands held low and relaxed: a bit more than half an arm below the shoulders
    const float drop = 0.6f * std::min(la, lb);
    p = p - up * (Dot(p, up) - (std::min(Dot(sa, up), Dot(sb, up)) - drop));
    g.point = p;
    g.normalA = Flat(sa - p, up).Normalized(), g.normalB = Flat(sb - p, up).Normalized();
    g.reachable = (p - sa).Length() <= la * 0.98f && (p - sb).Length() <= lb * 0.98f;
    return g;
}

} // namespace macro::anim
