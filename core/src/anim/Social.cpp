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

bool HoldHands(gltf::Model& a, const Mat4& worldA, ProceduralRig& rigA, int sideA, gltf::Model& b, const Mat4& worldB, ProceduralRig& rigB, int sideB,
               bool holding, Vec3 up) {
    const PoseEditor pa(a, worldA), pb(b, worldB);
    const HandHoldGrip g = HandHold(pa, rigA.rig, sideA, pb, rigB.rig, sideB, up);
    const bool on = holding && g.reachable;
    rigA.reach.goal[std::size_t(sideA)] = {g.point, g.normalA, on};
    rigB.reach.goal[std::size_t(sideB)] = {g.point, g.normalB, on};
    return on;
}

// ---- Hug -----------------------------------------------------------------------------------------------------------

HugPartner HugPartner::From(const PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up) {
    HugPartner p;
    const int chest = rig.chest >= 0 ? rig.chest : rig.spine;
    if (chest < 0) { return p; }
    p.chest = pose.Position(chest), p.forward = Flat(forward, up).Normalized(), p.valid = p.forward.Length() > 0.5f;
    if (rig.upperArm[0] >= 0 && rig.upperArm[1] >= 0) { p.shoulderWidth = (pose.Position(rig.upperArm[0]) - pose.Position(rig.upperArm[1])).Length(); }
    p.chestDepth = 0.55f * p.shoulderWidth; // (a torso is about half as deep as it is wide)
    return p;
}

void Hug::Apply(PoseEditor& pose, const HumanoidRig& rig, const Context& c) {
    const int chestBone = rig.chest >= 0 ? rig.chest : rig.spine;
    const int spine = rig.spine >= 0 ? rig.spine : rig.chest;
    if (chestBone < 0 || !rig.HasArms()) { return; }
    const Vec3 up = c.up, chest = pose.Position(chestBone);
    const bool close = partner.valid && (partner.chest - chest).Length() < settings.reach;
    const float rate = c.dt / std::max(settings.blendSeconds, 1e-3f);
    const float target = active && close ? 1.0f : 0.0f;
    m_weight = target > m_weight ? std::min(target, m_weight + rate) : std::max(target, m_weight - rate);
    if (m_weight <= 0.0f || !partner.valid) { return; }
    const float w = m_weight * m_weight * (3.0f - 2.0f * m_weight);
    Vec3 toPartner = Flat(partner.chest - chest, up);
    if (toPartner.Length() < 1e-4f) { return; }
    toPartner = toPartner.Normalized();
    const Vec3 right = Cross(toPartner, up).Normalized(); // (this character's right, facing the partner)
    // lean in
    if (spine >= 0) { pose.RotateWorld(spine, Quat::AxisAngle(Cross(up, toPartner).Normalized(), settings.lean * w)); }
    // arms round the partner's back: one over the shoulder blade, one round the waist; hands just past their spine
    const Vec3 back = partner.chest - partner.forward * (partner.chestDepth * 0.5f + 0.04f);
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const float outward = s == 1 ? 1.0f : -1.0f;                   // this side, along `right`
        const bool high = (s == 1) == settings.highRight;
        const Vec3 handAt = back + up * (high ? 0.10f : -0.22f) - right * (outward * 0.06f);
        // the arm comes round the partner's side: the target first pulled out to their flank, then in as it closes
        const Vec3 flank = partner.chest + right * (outward * (partner.shoulderWidth * 0.5f + 0.08f)) + up * (high ? 0.05f : -0.2f);
        const Vec3 goal = flank + (handAt - flank) * w;
        const Vec3 pole = pose.Position(rig.upperArm[i]) + right * (outward * 0.5f) - up * 0.25f - toPartner * 0.2f; // elbows out and down
        pose.TwoBoneIk(rig.upperArm[i], rig.lowerArm[i], rig.hand[i], goal, pole, w);
    }
    // head aside (each to their right: the two heads pass each other)
    const int head = rig.neck >= 0 ? rig.neck : rig.head;
    if (head >= 0) { pose.RotateWorld(head, Quat::AxisAngle(up, (settings.highRight ? -1.0f : 1.0f) * settings.headTurn * w)); }
}

// ---- Grip selection --------------------------------------------------------------------------------------------------

GripChoice SelectGrip(const PoseEditor& pose, const HumanoidRig& rig, int side, std::span<const GripPoint> candidates, const IAnimationProbe* probe, int current, Vec3 up) {
    GripChoice best;
    if (!rig.HasArms() || candidates.empty()) { return best; }
    const std::size_t si = std::size_t(side);
    const Vec3 shoulder = pose.Position(rig.upperArm[si]), hand = pose.Position(rig.hand[si]);
    const Vec3 other = pose.Position(rig.upperArm[1 - si]);
    const Vec3 outward = Flat(shoulder - other, up).Normalized();
    const Vec3 centre = (shoulder + other) * 0.5f;
    const float arm = ArmLength(pose, rig, side);
    best.cost = 1e30f;
    for (std::size_t c = 0; c < candidates.size(); ++c) {
        const GripPoint& g = candidates[c];
        const Vec3 d = g.point - shoulder;
        const float dist = d.Length();
        if (dist > arm * 0.98f || dist < 1e-4f) { continue; } // out of reach
        const Vec3 dir = d * (1.0f / dist);
        if (probe) { // something between the shoulder and the grip (a little short of it: the grip's own surface)
            if (const auto hit = probe->Raycast(shoulder, dir, std::max(dist - 0.05f, 0.0f)); hit) { continue; }
        }
        const Vec3 n = g.normal.Length() > 1e-6f ? g.normal.Normalized() : dir * -1.0f;
        const float square = Dot(dir, n * -1.0f);                         // 1: the palm meets it head on
        const float across = std::max(0.0f, -Dot(Flat(g.point - centre, up), outward)); // over to the other side of the body
        float cost = (g.point - hand).Length() + (1.0f - square) * 0.25f + across * 1.0f - g.preference;
        if (int(c) == current) { cost -= 0.08f; } // hysteresis
        if (cost < best.cost) { best = {int(c), cost, g.point, n}; }
    }
    if (best.index < 0) { best.cost = 0; }
    return best;
}

} // namespace macro::anim
