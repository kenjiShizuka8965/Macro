#include "macro/core/anim/Procedural.hpp"
#include "macro/core/anim/Locomotion.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

#include "macro/core/vr/IVrSystem.hpp" // TwoBoneMiddle

namespace macro::anim {

namespace {

constexpr float kPi = 3.14159265f;

Quat QuatFromMatrix(const Mat4& m) {
    // Columns normalised (scale removed), then the standard trace method.
    Vec3 c0{m.m[0][0], m.m[0][1], m.m[0][2]}, c1{m.m[1][0], m.m[1][1], m.m[1][2]}, c2{m.m[2][0], m.m[2][1], m.m[2][2]};
    c0 = c0.Normalized(), c1 = c1.Normalized(), c2 = c2.Normalized();
    const float tr = c0.x + c1.y + c2.z;
    Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q = {(c1.z - c2.y) / s, (c2.x - c0.z) / s, (c0.y - c1.x) / s, 0.25f * s};
    } else if (c0.x > c1.y && c0.x > c2.z) {
        const float s = std::sqrt(1.0f + c0.x - c1.y - c2.z) * 2;
        q = {0.25f * s, (c1.x + c0.y) / s, (c2.x + c0.z) / s, (c1.z - c2.y) / s};
    } else if (c1.y > c2.z) {
        const float s = std::sqrt(1.0f + c1.y - c0.x - c2.z) * 2;
        q = {(c1.x + c0.y) / s, 0.25f * s, (c2.y + c1.z) / s, (c2.x - c0.z) / s};
    } else {
        const float s = std::sqrt(1.0f + c2.z - c0.x - c1.y) * 2;
        q = {(c2.x + c0.z) / s, (c2.y + c1.z) / s, 0.25f * s, (c0.y - c1.x) / s};
    }
    return q.Normalized();
}

Quat Scaled(Quat q, float w) { return Slerp(Quat{}, q, std::clamp(w, 0.0f, 1.0f)); }
float Smooth(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }
/// Moves `value` towards `target` at `rate` per second (weights fading in / out).
float Approach(float value, float target, float rate, float dt) { return value < target ? std::min(target, value + rate * dt) : std::max(target, value - rate * dt); }
/// Critically damped spring (no overshoot), time constant `tau` seconds.
void Spring(float& x, float& v, float target, float tau, float dt) {
    const float omega = 2.0f / std::max(tau, 1e-3f), e = std::exp(-omega * dt);
    const float d = x - target, temp = (v + omega * d) * dt;
    v = (v - omega * temp) * e;
    x = target + (d + temp) * e;
}
Vec3 OnPlane(Vec3 v, Vec3 n) { return v - n * Dot(v, n); }
/// Where an arm's elbow should point when the hand is placed by IK: down and out to the side of the body (the way
/// human elbows bend), not wherever the animated elbow happened to be (it can be behind the shoulder and fold the
/// arm backwards).
Vec3 ElbowPole(const PoseEditor& pose, const HumanoidRig& rig, int side, Vec3 up) {
    const Vec3 shoulder = pose.Position(rig.upperArm[std::size_t(side)]);
    Vec3 out = OnPlane(shoulder - pose.Position(rig.upperArm[std::size_t(1 - side)]), up);
    out = out.Length() > 1e-4f ? out.Normalized() : Vec3{};
    return shoulder - up * 0.5f + out * 0.35f;
}

std::string Lower(std::string_view s) {
    std::string o(s);
    for (char& c : o) { c = char(std::tolower(static_cast<unsigned char>(c))); }
    return o;
}
/// 0 = left, 1 = right, -1 = neither (left/right words, _l / .l / l_ suffixes and prefixes, CesiumMan's _L_).
int SideOf(const std::string& n) {
    auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
    if (has("left")) { return 0; }
    if (has("right")) { return 1; }
    auto ends = [&](const char* s) { const std::size_t k = std::strlen(s); return n.size() >= k && n.compare(n.size() - k, k, s) == 0; };
    if (has("_l_") || has(".l_") || ends("_l") || ends(".l") || n.rfind("l_", 0) == 0) { return 0; }
    if (has("_r_") || has(".r_") || ends("_r") || ends(".r") || n.rfind("r_", 0) == 0) { return 1; }
    return -1;
}

} // namespace

// ---- HumanoidRig -----------------------------------------------------------------------------------------------

HumanoidRig HumanoidRig::Detect(const Skeleton& s) {
    HumanoidRig r;
    std::vector<std::string> names(s.Count());
    for (std::size_t i = 0; i < s.Count(); ++i) { names[i] = Lower(s.names[i]); }
    auto has = [&](std::size_t i, const char* w) { return names[i].find(w) != std::string::npos; };
    auto depth = [&](int i) { int d = 0; while ((i = s.parents[std::size_t(i)]) >= 0) { ++d; } return d; };
    auto firstChild = [&](int i) { for (std::size_t c = 0; c < s.Count(); ++c) { if (s.parents[c] == i) { return int(c); } } return -1; };
    auto isFinger = [&](std::size_t i) { return has(i, "thumb") || has(i, "index") || has(i, "middle") || has(i, "ring") || has(i, "pinky") || has(i, "finger"); };
    // Shallowest bone whose name contains a word (optionally on a side, optionally excluding a word).
    auto find = [&](std::initializer_list<const char*> words, int side, const char* exclude = nullptr) {
        int best = -1;
        for (std::size_t i = 0; i < s.Count(); ++i) {
            bool match = false;
            for (const char* w : words) { match = match || has(i, w); }
            if (!match || (side >= 0 && SideOf(names[i]) != side) || (exclude && has(i, exclude)) || isFinger(i)) { continue; }
            if (has(i, "end") || has(i, "top")) { continue; } // leaf helpers: head_end, headtop
            if (best < 0 || depth(int(i)) < depth(best)) { best = int(i); }
        }
        return best;
    };
    r.hips = find({"hips", "pelvis", "hip"}, -1, "leg");
    if (r.hips < 0) { r.hips = find({"torso", "root"}, -1); }
    r.spine = find({"spine"}, -1);
    r.chest = find({"chest", "spine2", "spine02", "spine_02", "torso_joint_3"}, -1);
    r.neck = find({"neck"}, -1);
    r.head = find({"head"}, -1);
    if (r.head < 0 && r.neck >= 0) { // a neck chain without a "head" (CesiumMan: neck_joint_1 -> neck_joint_2)
        int last = r.neck;
        for (int c = firstChild(last); c >= 0; c = firstChild(c)) { last = c; }
        r.head = last;
        if (r.head == r.neck) { r.head = -1; }
    }
    if (r.spine < 0 && r.chest >= 0) { r.spine = s.parents[std::size_t(r.chest)]; }
    for (int side = 0; side < 2; ++side) {
        r.eye[std::size_t(side)] = find({"eye"}, side, "lid");
        // Legs: by foot name, else the top of the side's "leg" chain (CesiumMan: leg_joint_L_1 -> _2 -> _3 -> _5).
        int foot = find({"foot", "ankle"}, side);
        if (foot >= 0 && s.parents[std::size_t(foot)] >= 0) {
            r.foot[std::size_t(side)] = foot, r.lowerLeg[std::size_t(side)] = s.parents[std::size_t(foot)];
            r.upperLeg[std::size_t(side)] = s.parents[std::size_t(r.lowerLeg[std::size_t(side)])];
        } else if (const int top = find({"upleg", "thigh", "leg"}, side); top >= 0) {
            r.upperLeg[std::size_t(side)] = top, r.lowerLeg[std::size_t(side)] = firstChild(top);
            if (r.lowerLeg[std::size_t(side)] >= 0) { r.foot[std::size_t(side)] = firstChild(r.lowerLeg[std::size_t(side)]); }
        }
        if (r.foot[std::size_t(side)] >= 0) { r.toes[std::size_t(side)] = firstChild(r.foot[std::size_t(side)]); }
        int hand = find({"hand", "wrist"}, side);
        if (hand >= 0 && s.parents[std::size_t(hand)] >= 0) {
            r.hand[std::size_t(side)] = hand, r.lowerArm[std::size_t(side)] = s.parents[std::size_t(hand)];
            r.upperArm[std::size_t(side)] = s.parents[std::size_t(r.lowerArm[std::size_t(side)])];
        } else if (const int top = find({"upperarm", "arm"}, side, "fore"); top >= 0) {
            r.upperArm[std::size_t(side)] = top, r.lowerArm[std::size_t(side)] = firstChild(top);
            if (r.lowerArm[std::size_t(side)] >= 0) { r.hand[std::size_t(side)] = firstChild(r.lowerArm[std::size_t(side)]); }
        }
        if (r.upperArm[std::size_t(side)] >= 0) {
            const int p = s.parents[std::size_t(r.upperArm[std::size_t(side)])];
            if (p >= 0 && (has(std::size_t(p), "shoulder") || has(std::size_t(p), "clavicle") || has(std::size_t(p), "collar"))) { r.shoulder[std::size_t(side)] = p; }
        }
    }
    return r;
}

// ---- PoseEditor ------------------------------------------------------------------------------------------------

Quat PoseEditor::Rotation(int bone) const { return QuatFromMatrix(m_world * m_model.nodes[std::size_t(bone)].world); }

void PoseEditor::RotateWorld(int bone, Quat delta) {
    gltf::Node& n = m_model.nodes[std::size_t(bone)];
    const Quat parent = n.parent >= 0 ? Rotation(n.parent) : QuatFromMatrix(m_world);
    const Quat world = parent * n.rotation;
    n.rotation = (parent.Conjugate() * delta * world).Normalized();
    Refresh(bone);
}

void PoseEditor::TranslateWorld(int bone, Vec3 offset) {
    gltf::Node& n = m_model.nodes[std::size_t(bone)];
    const Mat4 parent = n.parent >= 0 ? m_world * m_model.nodes[std::size_t(n.parent)].world : m_world;
    const Vec4 local = parent.Inverse() * Vec4{offset.x, offset.y, offset.z, 0.0f};
    n.translation += Vec3{local.x, local.y, local.z};
    Refresh(bone);
}

void PoseEditor::TwoBoneIk(int root, int mid, int end, Vec3 target, Vec3 pole, float weight) {
    if (weight <= 0.001f || root < 0 || mid < 0 || end < 0) { return; }
    const Vec3 a = Position(root), b = Position(mid), c = Position(end);
    const float upper = (b - a).Length(), lower = (c - b).Length();
    if (upper < 1e-5f || lower < 1e-5f) { return; }
    const Vec3 newMid = TwoBoneMiddle(a, target, upper, lower, pole);
    RotateWorld(root, Scaled(FromTo(b - a, newMid - a), weight));
    const Vec3 b2 = Position(mid), c2 = Position(end);
    RotateWorld(mid, Scaled(FromTo(c2 - b2, target - b2), weight));
}

void PoseEditor::Aim(int bone, int child, Vec3 direction, float weight) {
    if (bone < 0 || child < 0 || weight <= 0.001f || direction.Length() < 1e-5f) { return; }
    const Vec3 now = Position(child) - Position(bone);
    if (now.Length() < 1e-6f) { return; }
    RotateWorld(bone, Scaled(FromTo(now, direction), weight));
}

// ---- FootPlacement ---------------------------------------------------------------------------------------------

void RelaxBindPose(PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up, float armDown, float elbow) {
    if (!rig.HasArms()) { return; }
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const Vec3 shoulder = pose.Position(rig.upperArm[i]), elbowAt = pose.Position(rig.lowerArm[i]);
        const Vec3 arm = (elbowAt - shoulder).Normalized();
        if (Dot(arm, up) < -0.5f) { continue; } // (hanging already)
        Vec3 out = OnPlane(arm, up);
        if (out.Length() < 1e-3f) { continue; }
        out = out.Normalized();
        const Vec3 upper = (out * std::cos(armDown) - up * std::sin(armDown) + forward * 0.08f).Normalized();
        pose.Aim(rig.upperArm[i], rig.lowerArm[i], upper, 1.0f);
        const Vec3 fore = (upper + forward * std::tan(elbow) + up * 0.05f).Normalized();
        pose.Aim(rig.lowerArm[i], rig.hand[i], fore, 1.0f);
    }
}

std::optional<ProbeHit> IAnimationProbe::SphereCast(Vec3 origin, Vec3 direction, float radius, float maxDistance) const {
    const Vec3 side = std::fabs(direction.y) < 0.9f ? Cross(direction, {0, 1, 0}).Normalized() : Cross(direction, {1, 0, 0}).Normalized();
    const Vec3 other = Cross(direction, side);
    const Vec3 offsets[5] = {{0, 0, 0}, side * radius, side * -radius, other * radius, other * -radius};
    std::optional<ProbeHit> best;
    for (const Vec3& o : offsets) {
        if (auto h = Raycast(origin + o, direction, maxDistance); h && (!best || h->distance < best->distance)) { best = h; }
    }
    return best;
}

void FootPlacement::Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 up, float dt) {
    const float maxStep = settings.maxStep * scale;
    if (!rig.HasLegs() || rig.hips < 0 || lockWeight <= 0) { return; }
    const float rootH = Dot(pose.World().TransformPoint({0, 0, 0}), up);
    std::array<float, 2> ground{0, 0}, lift{0, 0}, footTarget{0, 0};
    std::array<std::optional<ProbeHit>, 2> hits;
    auto groundAt = [&](Vec3 at, std::optional<ProbeHit>* hit) {
        std::optional<ProbeHit> h = probe.Raycast(at + up * maxStep, up * -1.0f, maxStep * 2.0f);
        if (hit) { *hit = h; }
        return h ? std::clamp(Dot(h->point, up) - rootH, -maxStep, maxStep) : 0.0f;
    };
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const Vec3 foot = pose.Position(rig.foot[i]);
        lift[i] = Dot(foot, up) - rootH; // how high the clip lifts this foot over flat ground
        const Vec3 ankleOnRoot = foot - up * lift[i];
        ground[i] = footTarget[i] = groundAt(ankleOnRoot, &hits[i]);
        // Stairs ahead: a swinging foot rises for the higher of here and where it is going.
        if (m_hasLastFoot && dt > 0 && settings.lookAhead > 0) {
            Vec3 velocity = (foot - m_lastFoot[i]) * (1.0f / dt);
            velocity = velocity - up * Dot(velocity, up);
            const float speed = velocity.Length();
            if (speed > 0.4f) {
                const float ahead = std::min(speed * settings.lookAhead, 0.35f * scale);
                footTarget[i] = std::max(footTarget[i], groundAt(ankleOnRoot + velocity * (ahead / speed), nullptr));
            }
        }
        m_lastFoot[i] = foot;
    }
    m_hasLastFoot = true;
    // Hips follow the lower foot (a leg can bend to reach up a step, not stretch down one) - with a plan, also a
    // foothold about to be stepped down onto, so the body is already lowering when the foot lands.
    float support = std::min(ground[0], ground[1]);
    if (plan) {
        for (const Foothold& f : plan->Footholds()) {
            if (!f.valid || f.time > planLead) { continue; }
            const float h = std::clamp(Dot(f.point, up) - rootH, -maxStep, maxStep);
            support = std::min(support, h);
            const std::size_t i = std::size_t(f.side & 1);
            if (lift[i] > 0.03f * scale) { footTarget[i] = std::max(footTarget[i], h); } // (swinging towards it: clear a step up early)
        }
    }
    Spring(m_pelvis, m_pelvisVelocity, support * lockWeight, 1.0f / settings.pelvisSpeed, dt);
    pose.TranslateWorld(rig.hips, up * m_pelvis);
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        m_footOffset[i] = Approach(m_footOffset[i], (footTarget[i] - m_pelvis) * lockWeight, 2.5f, dt); // no popping onto steps
        const Vec3 hip = pose.Position(rig.upperLeg[i]), knee = pose.Position(rig.lowerLeg[i]), foot = pose.Position(rig.foot[i]);
        const Vec3 bend = (knee - (hip + foot) * 0.5f);
        const Vec3 pole = knee + (bend.Length() > 1e-4f ? bend.Normalized() : Vec3{0, 0, -1}) * 0.5f; // keep the knee's way of bending
        // Horizontal: locked where it landed, or steered onto its planned foothold; the offset eases in and out.
        Vec3 shift{};
        m_ankleLift[i] = std::min(m_ankleLift[i] + 0.05f * scale * dt, lift[i]); // (drifts up slowly: a new clip / rig)
        const bool planted = lift[i] - m_ankleLift[i] < 0.02f * scale;
        if (footLock && planted) {
            if (!m_locked[i]) { m_locked[i] = true, m_lockPoint[i] = foot + m_shift[i]; }
            shift = OnPlane(m_lockPoint[i] - foot, up);
            if (shift.Length() > lockRelease * scale) { m_locked[i] = false, shift = {}; } // (stretched too far: let go)
        } else {
            m_locked[i] = false;
            if (plan && !planted) {
                for (const Foothold& f : plan->Footholds()) {
                    if (f.side != s || !f.valid) { continue; }
                    if (f.time < planLead) {
                        shift = OnPlane(f.point - foot, up) * (1.0f - std::max(f.time, 0.0f) / planLead);
                        const float len = shift.Length(), cap = planSteer * scale;
                        if (len > cap) { shift = shift * (cap / len); }
                    }
                    break;
                }
            }
        }
        if (m_locked[i]) { m_shift[i] = shift, m_shiftVelocity[i] = {}; } // (exact while locked)
        else { // ease towards the steer (or back to the clip) without a pop
            Vec3 off = m_shift[i] - shift;
            DecaySpringExact(off, m_shiftVelocity[i], lockHalflife, dt);
            m_shift[i] = shift + off;
        }
        pose.TwoBoneIk(rig.upperLeg[i], rig.lowerLeg[i], rig.foot[i], foot + up * m_footOffset[i] + m_shift[i] * lockWeight, pole, 1.0f);
        // Planted feet follow the slope (a lifted foot in mid-swing keeps the clip's angle).
        if (hits[i]) {
            const float planted = 1.0f - std::clamp(lift[i] / 0.15f, 0.0f, 1.0f);
            Quat tilt = FromTo(up, hits[i]->normal);
            const float angle = 2.0f * std::acos(std::clamp(tilt.w, -1.0f, 1.0f));
            if (angle > settings.maxTilt) { tilt = Scaled(tilt, settings.maxTilt / angle); }
            pose.RotateWorld(rig.foot[i], Scaled(tilt, settings.footTilt * planted * lockWeight));
        }
    }
}

// ---- HandOnWall --------------------------------------------------------------------------------------------------

void HandOnWall::Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 facing, Vec3 up, bool moving, float dt) {
    if (!rig.HasArms()) { return; }
    const Vec3 right = Cross(facing, up).Normalized();
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const Vec3 side = s == 1 ? right : right * -1.0f;
        const Vec3 shoulder = pose.Position(rig.upperArm[i]);
        const auto hit = probe.Raycast(shoulder, side, settings.reach * scale);
        const bool touch = moving && hit && hit->distance > settings.minDistance && Dot(hit->normal, side) < -0.5f; // a wall facing us
        if (touch) {
            const Vec3 want = hit->point + (hit->normal * 0.07f + facing * settings.forward - up * 0.08f) * scale;
            m_target[i] = m_weight[i] > 0 ? m_target[i] + (want - m_target[i]) * std::min(1.0f, dt * 12.0f) : want;
        }
        m_weight[i] = Approach(m_weight[i], touch ? 1.0f : 0.0f, 1.0f / settings.fadeSeconds, dt);
        if (m_weight[i] <= 0) { continue; }
        const Vec3 elbow = pose.Position(rig.lowerArm[i]);
        pose.TwoBoneIk(rig.upperArm[i], rig.lowerArm[i], rig.hand[i], m_target[i], elbow - up * 0.3f - facing * 0.15f, Smooth(m_weight[i]));
        // Hand flat on the wall: fingers along the wall, pointing forward and a little up.
        if (hit) {
            const auto& children = pose.Model().nodes[std::size_t(rig.hand[i])].children;
            if (!children.empty()) { pose.Aim(rig.hand[i], children.front(), OnPlane(facing + up * 0.3f, hit->normal), Smooth(m_weight[i]) * 0.8f); }
        }
    }
}

// ---- Reach -----------------------------------------------------------------------------------------------------------

void Reach::Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 up, float dt) {
    if (!rig.HasArms()) { return; }
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        m_weight[i] = Approach(m_weight[i], goal[i].active ? 1.0f : 0.0f, 1.0f / fadeSeconds, dt);
        if (m_weight[i] <= 0) { continue; }
        const Vec3 pole = ElbowPole(pose, rig, s, up);
        // The palm meets the handle from the front: the hand stops a few cm before the point along its normal.
        pose.TwoBoneIk(rig.upperArm[i], rig.lowerArm[i], rig.hand[i], goal[i].point + goal[i].normal * 0.04f, pole, Smooth(m_weight[i]));
    }
}

// ---- Sit -------------------------------------------------------------------------------------------------------------

void Sit::Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 up, float dt) {
    m_weight = Approach(m_weight, seated ? 1.0f : 0.0f, 1.0f / std::max(transitionSeconds, 0.05f), dt);
    m_cross = Approach(m_cross, seated && cross != Cross::None ? 1.0f : 0.0f, 1.0f / 0.8f, dt);
    if (m_weight <= 0 || rig.hips < 0) { return; }
    const float w = Smooth(m_weight);
    const Vec3 forward = OnPlane(seat.forward, up).Normalized(), right = macro::Cross(forward, up).Normalized();
    // Hips onto the seat along a slight arc (down and back first, as people lower themselves).
    const Vec3 hipsNow = pose.Position(rig.hips);
    const Vec3 hipsSeat = seat.point + up * (0.09f * scale);
    const Vec3 arc = forward * (-0.12f * scale * std::sin(w * kPi));
    pose.TranslateWorld(rig.hips, (hipsSeat - hipsNow) * w + arc * (1.0f - w));
    // Lean back a little when relaxed; forward when the hands go to the knees (people lean to reach them).
    if (rig.spine >= 0) { pose.RotateWorld(rig.spine, Quat::AxisAngle(right, (hands == Hands::Knees ? -0.22f : 0.06f) * w)); }
    if (!rig.HasLegs()) { return; }
    const float floorH = Dot(seat.floor, up);
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const Vec3 hip = pose.Position(rig.upperLeg[i]), knee = pose.Position(rig.lowerLeg[i]), foot = pose.Position(rig.foot[i]);
        const float thigh = (knee - hip).Length();
        const float ankle = std::max(0.06f * scale, Dot(foot, up) - Dot(pose.World().TransformPoint({0, 0, 0}), up)); // the clip's ankle height
        Vec3 target = hip + forward * (thigh * 0.95f);
        target = target + up * (floorH + ankle - Dot(target, up));
        pose.TwoBoneIk(rig.upperLeg[i], rig.lowerLeg[i], rig.foot[i], target, hip + (forward * 1.0f + up * 0.6f) * scale, w);
    }
    const std::size_t top = cross == Cross::RightOverLeft ? 1 : 0, other = 1 - top;
    if (m_cross > 0) { // figure-four: the top leg's ankle rests on the other knee, its knee falls open to the side
        const Vec3 otherKnee = pose.Position(rig.lowerLeg[other]);
        const Vec3 towards = OnPlane(pose.Position(rig.upperLeg[other]) - pose.Position(rig.upperLeg[top]), up).Normalized();
        const Vec3 target = otherKnee + (up * 0.09f + towards * 0.03f) * scale;
        const Vec3 hip = pose.Position(rig.upperLeg[top]);
        pose.TwoBoneIk(rig.upperLeg[top], rig.lowerLeg[top], rig.foot[top], target, hip + (towards * -0.7f + forward * 0.5f + up * 0.35f) * scale, Smooth(m_cross) * w);
    }
    if (hands == Hands::Free || !rig.HasArms()) { return; }
    for (int s = 0; s < 2; ++s) {
        const std::size_t i = std::size_t(s);
        const Vec3 side = s == 1 ? right : right * -1.0f;
        Vec3 target;
        if (hands == Hands::Armrests) { target = seat.armrest[i] + up * (0.04f * scale); }
        else if (hands == Hands::Knees) {
            target = pose.Position(rig.lowerLeg[i]) + (up * 0.07f - forward * 0.06f) * scale;
            if (m_cross > 0) { // legs crossed: one hand on the raised knee, the other on the ankle across the lap
                const Vec3 crossed = i == top ? pose.Position(rig.lowerLeg[top]) + up * (0.06f * scale) : pose.Position(rig.foot[top]) + up * (0.07f * scale);
                target = target + (crossed - target) * Smooth(m_cross);
            }
        }
        else { target = (pose.Position(rig.upperLeg[0]) + pose.Position(rig.upperLeg[1])) * 0.5f + (forward * 0.15f + up * 0.12f + side * 0.05f) * scale; }
        const Vec3 elbow = pose.Position(rig.lowerArm[i]);
        pose.TwoBoneIk(rig.upperArm[i], rig.lowerArm[i], rig.hand[i], target, elbow + (side * 0.2f - up * 0.3f - forward * 0.1f) * scale, w);
    }
}

// ---- Gaze ------------------------------------------------------------------------------------------------------------

float Gaze::Random01() {
    m_seed = m_seed * 1664525u + 1013904223u;
    return float(m_seed >> 8) / 16777216.0f;
}

float Gaze::SaccadeSeconds(float amplitude) { return (21.0f + 2.2f * amplitude * 180.0f / kPi) * 0.001f; }

void Gaze::StartSaccade(float yaw, float pitch) {
    m_fromYaw = m_eyeYaw + m_headYaw, m_fromPitch = m_eyePitch + m_headPitch; // gaze in body space
    m_toYaw = yaw, m_toPitch = pitch;
    const float amplitude = std::sqrt((yaw - m_fromYaw) * (yaw - m_fromYaw) + (pitch - m_fromPitch) * (pitch - m_fromPitch));
    m_saccadeDuration = SaccadeSeconds(amplitude), m_saccadeTime = 0;
    if (amplitude > 0.55f && m_blinkTime < 0) { m_blinkTime = 0; } // large gaze shifts come with a blink (gaze-evoked)
}

Gaze::FaceWeights Gaze::Face() const {
    FaceWeights f;
    f.blink = m_blink;
    f.lookUp = std::clamp(m_eyePitch / settings.eyeRangeUp, 0.0f, 1.0f);
    f.lookDown = std::clamp(-m_eyePitch / settings.eyeRangeDown, 0.0f, 1.0f);
    f.lookRight = std::clamp(m_eyeYaw / settings.eyeRangeYaw, 0.0f, 1.0f);
    f.lookLeft = std::clamp(-m_eyeYaw / settings.eyeRangeYaw, 0.0f, 1.0f);
    // The upper lids follow the eyes down (looking down half-closes them), as real lids do.
    f.blink = std::max(f.blink, 0.35f * f.lookDown);
    return f;
}

void Gaze::Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up, float dt) {
    if (rig.head < 0) { return; }
    forward = OnPlane(forward, up).Normalized();
    const Vec3 right = Cross(forward, up).Normalized();
    Vec3 eyes = rig.eye[0] >= 0 && rig.eye[1] >= 0 ? (pose.Position(rig.eye[0]) + pose.Position(rig.eye[1])) * 0.5f : pose.Position(rig.head) + up * 0.08f + forward * 0.08f;
    // Where to look: the target, else idle glances around the way ahead every couple of seconds.
    Vec3 look;
    bool pursuit = false;
    if (target) {
        look = *target;
        if (m_hadTarget && dt > 0) { // slow targets are followed smoothly (pursuit), fast ones by saccades
            const Vec3 a = (m_lastTarget - eyes).Normalized(), b = (look - eyes).Normalized();
            pursuit = std::acos(std::clamp(Dot(a, b), -1.0f, 1.0f)) / dt < settings.pursuitSpeed;
        }
        m_lastTarget = look, m_hadTarget = true, m_hasIdle = false;
    } else {
        m_hadTarget = false;
        if ((m_idleNext -= dt) <= 0 || !m_hasIdle) {
            const float yaw = (Random01() - 0.5f) * 0.7f, pitch = (Random01() - 0.6f) * 0.3f;
            m_idleTarget = eyes + (forward * std::cos(yaw) + right * std::sin(yaw) + up * pitch) * 4.0f;
            m_idleNext = 1.2f + Random01() * 3.0f, m_hasIdle = true;
        }
        look = m_idleTarget;
    }
    const Vec3 d = (look - eyes).Normalized();
    float wantYaw = std::atan2(Dot(d, right), Dot(d, forward));
    // A target almost straight behind flips between +180 and -180 degrees as it wobbles: stay on the side the head
    // already turned to instead of swinging the head across left / right.
    if (std::fabs(wantYaw) > 2.3f && std::fabs(m_headYaw) > 0.05f && (wantYaw > 0) != (m_headYaw > 0)) {
        wantYaw = m_headYaw > 0 ? wantYaw + 2.0f * kPi : wantYaw - 2.0f * kPi;
    }
    const float wantPitch = std::asin(std::clamp(Dot(d, up), -1.0f, 1.0f));

    // Fixation point F (body space). Saccades move it with a minimum-jerk profile; between them it holds still, so as
    // the head turns the eyes counter-rotate (vestibulo-ocular reflex) and the gaze stays on the target.
    float gazeYaw = m_eyeYaw + m_headYaw, gazePitch = m_eyePitch + m_headPitch;
    if (InSaccade()) {
        m_saccadeTime += dt;
        const float t = std::clamp(m_saccadeTime / std::max(m_saccadeDuration, 1e-3f), 0.0f, 1.0f);
        const float s = t * t * t * (10 - 15 * t + 6 * t * t); // minimum jerk
        gazeYaw = m_fromYaw + (m_toYaw - m_fromYaw) * s, gazePitch = m_fromPitch + (m_toPitch - m_fromPitch) * s;
    } else {
        const float error = std::sqrt((wantYaw - gazeYaw) * (wantYaw - gazeYaw) + (wantPitch - gazePitch) * (wantPitch - gazePitch));
        if (pursuit && error < 0.06f) { // smooth pursuit: velocity-limited tracking
            const float step = std::min(error, settings.pursuitSpeed * 1.5f * dt) / std::max(error, 1e-6f);
            gazeYaw += (wantYaw - gazeYaw) * step, gazePitch += (wantPitch - gazePitch) * step;
        } else if (error > 0.02f) { // ~1 degree off: jump there
            StartSaccade(wantYaw, wantPitch);
        } else if ((m_nextMicro -= dt) <= 0) { // fixation: tiny involuntary corrections (0.1 - 0.4 deg)
            const float a = Random01() * 2 * kPi, r = 0.002f + Random01() * 0.005f;
            StartSaccade(wantYaw + std::cos(a) * r, wantPitch + std::sin(a) * r);
            m_nextMicro = (0.5f + Random01()) / settings.microsaccadeRate;
        }
    }
    // Head: recruited when the target is far off-centre; moves smoothly towards it and keeps the eyes near centre.
    const float off = std::sqrt((wantYaw - m_headYaw) * (wantYaw - m_headYaw) + (wantPitch - m_headPitch) * (wantPitch - m_headPitch));
    // The head starts ~50 ms after the eyes (its onset lags the saccade) and then moves more slowly.
    if (off > settings.headRecruitAngle) {
        if (!m_headRecruited) { m_headRecruited = true, m_headLatency = 0.05f; }
        m_headGoalYaw = std::clamp(wantYaw, -settings.headYawLimit, settings.headYawLimit);
        m_headGoalPitch = std::clamp(wantPitch * 0.7f, -settings.headPitchLimit, settings.headPitchLimit);
    } else {
        m_headRecruited = false;
    }
    if (m_headLatency > 0) { m_headLatency -= dt; }
    else {
        Spring(m_headYaw, m_headYawVel, m_headGoalYaw, settings.headTimeConstant, dt);
        Spring(m_headPitch, m_headPitchVel, m_headGoalPitch, settings.headTimeConstant, dt);
    }
    m_eyeYaw = std::clamp(gazeYaw - m_headYaw, -settings.eyeRangeYaw, settings.eyeRangeYaw);
    m_eyePitch = std::clamp(gazePitch - m_headPitch, -settings.eyeRangeDown, settings.eyeRangeUp);
    // Landed: normalise to the idle sentinel (1, 1) once. The old condition (InSaccade() && time >= duration) was a
    // contradiction - InSaccade() is time < duration - so the branch never ran. Real saccades are < 1 s, so
    // duration > 0 && duration < 1 separates them from the sentinel (and from the 1, 0 construction state).
    if (!InSaccade() && m_saccadeTime >= m_saccadeDuration && m_saccadeDuration > 0 && m_saccadeDuration < 1) { m_saccadeTime = m_saccadeDuration = 1; }

    // Blinks: spontaneous at a natural rate (irregular intervals), fast close (~70 ms) and slower open (~150 ms).
    if (m_blinkTime < 0 && (m_nextBlink -= dt) <= 0) { m_blinkTime = 0; }
    if (m_blinkTime >= 0) {
        m_blinkTime += dt;
        m_blink = m_blinkTime < 0.07f ? m_blinkTime / 0.07f : std::max(0.0f, 1.0f - (m_blinkTime - 0.07f) / 0.15f);
        if (m_blinkTime > 0.22f) {
            m_blinkTime = -1, m_blink = 0;
            const float mean = 60.0f / std::max(settings.blinksPerMinute, 1.0f);
            m_nextBlink = std::max(0.8f, -std::log(std::max(Random01(), 1e-4f)) * mean); // exponential intervals
        }
    }

    // Apply: neck and head share the head turn (yaw about up, then pitch about the turned right axis).
    const float share = rig.neck >= 0 ? settings.neckShare : 0.0f;
    auto turn = [&](int bone, float part) {
        if (bone < 0 || part <= 0) { return; }
        const Quat yaw = Quat::AxisAngle(up, -m_headYaw * part);
        const Vec3 turnedRight = yaw.Rotate(right);
        pose.RotateWorld(bone, Quat::AxisAngle(turnedRight, m_headPitch * part) * yaw);
    };
    turn(rig.neck, share);
    turn(rig.head, 1.0f - share);
    // Eyes: each eye on the target (vergence) when there is one in reach of the eyes, else the gaze angles.
    const Quat headTurn = Quat::AxisAngle(Quat::AxisAngle(up, -m_headYaw).Rotate(right), m_headPitch) * Quat::AxisAngle(up, -m_headYaw);
    const Vec3 headForward = headTurn.Rotate(forward);
    const Quat eyeTurn = Quat::AxisAngle(headTurn.Rotate(right), m_eyePitch) * Quat::AxisAngle(headTurn.Rotate(up), -m_eyeYaw);
    const Vec3 gaze = eyeTurn.Rotate(headForward);
    for (int s = 0; s < 2; ++s) {
        const int eye = rig.eye[std::size_t(s)];
        if (eye < 0) { continue; }
        Vec3 dir = gaze;
        if (target && !InSaccade()) {
            const Vec3 own = (*target - pose.Position(eye)).Normalized();
            if (Dot(own, gaze) > 0.95f) { dir = own; } // converge on near targets
        }
        pose.RotateWorld(eye, FromTo(headForward, dir)); // eyes at rest look along the head
    }
}

// ---- DoorInteraction -------------------------------------------------------------------------------------------------

Vec3 DoorInteraction::Handle(Vec3 up) const {
    const Vec3 swung = Quat::AxisAngle(up, door.angle).Rotate(door.along.Normalized());
    const Vec3 normal = Cross(up, swung).Normalized();                  // the door's face
    return door.hinge + swung * (door.width - 0.07f) + up * door.handleHeight + normal * (0.06f * (m_side >= 0 ? 1.0f : -1.0f));
}

void DoorInteraction::Update(ProceduralRig& rig, Vec3 character, Vec3 forward, Vec3 up) {
    Reach::Goal& goal = rig.reach.goal[std::size_t(hand)];
    if (!active) {
        if (phase != Phase::Idle) { goal.active = false, phase = Phase::Idle; }
        return;
    }
    const Vec3 closedNormal = Cross(up, door.along.Normalized()).Normalized();
    const float side = Dot(character - door.hinge, closedNormal);
    if (phase == Phase::Idle) { m_side = side >= 0 ? 1.0f : -1.0f; }
    const Vec3 handle = Handle(up);
    const Vec3 flat = OnPlane(handle - character, up);
    const float distance = flat.Length();
    const bool passed = side * m_side < -0.2f;                     // through the doorway
    switch (phase) {
        case Phase::Idle:
        case Phase::Looking:
            phase = distance < lookDistance ? Phase::Looking : Phase::Idle;
            if (distance < (reachDistance * scale)) {
                // The hand on the handle's side of the body reaches.
                hand = Dot(handle - character, Cross(forward, up)) > 0 ? 1 : 0;
                phase = Phase::Reaching;
            }
            break;
        case Phase::Reaching:
            if (rig.reach.Weight(hand) > 0.95f) { phase = Phase::Holding; }
            if (distance > (reachDistance * scale) * 1.6f) { phase = Phase::Looking; } // walked away
            break;
        case Phase::Holding:
            if (std::fabs(door.angle) >= door.openAngle || passed || distance > (reachDistance * scale) * 1.4f) { phase = Phase::Released; }
            break;
        case Phase::Released: break;
    }
    Reach::Goal& g = rig.reach.goal[std::size_t(hand)];
    g.active = phase == Phase::Reaching || phase == Phase::Holding;
    g.point = handle;
    g.normal = Cross(up, Quat::AxisAngle(up, door.angle).Rotate(door.along.Normalized())).Normalized() * m_side;
    if (phase == Phase::Looking || phase == Phase::Reaching) { rig.gaze.target = handle; }       // eyes on the handle first
    else if (phase == Phase::Holding || phase == Phase::Released) { rig.gaze.target.reset(); } // then through the doorway
}

// ---- Breathing -------------------------------------------------------------------------------------------------------

void Breathing::Update(PoseEditor& pose, const HumanoidRig& rig, float dt) {
    const float speed = rate * (1.0f + exertion * 1.6f);
    m_phase = std::fmod(m_phase + dt * speed, 1.0f);
    // Inhale faster than exhale: a skewed sine.
    const float t = m_phase < 0.4f ? m_phase / 0.4f * 0.5f : 0.5f + (m_phase - 0.4f) / 0.6f * 0.5f;
    const float s = 0.5f - 0.5f * std::cos(t * 2 * kPi);
    const float amount = depth * (1.0f + exertion * 1.5f);
    const int chest = rig.chest >= 0 ? rig.chest : rig.spine;
    if (chest >= 0 && rig.hips >= 0) {
        const Vec3 up = (pose.Position(chest) - pose.Position(rig.hips)).Normalized();
        Vec3 side = rig.upperArm[1] >= 0 && rig.upperArm[0] >= 0 ? (pose.Position(rig.upperArm[1]) - pose.Position(rig.upperArm[0])).Normalized() : Vec3{1, 0, 0};
        if (side.Length() < 0.5f) { side = {1, 0, 0}; }
        // The chest lifts and opens; the neck takes the tilt back so the head stays put (otherwise the whole upper
        // body rocks like a swing), and the shoulders rise a little.
        const float tilt = -0.015f * amount * s;
        pose.RotateWorld(chest, Quat::AxisAngle(side, tilt));
        const int neck = rig.neck >= 0 ? rig.neck : rig.head;
        if (neck >= 0 && neck != chest) { pose.RotateWorld(neck, Quat::AxisAngle(side, -tilt)); }
        for (int i = 0; i < 2; ++i) {
            if (rig.shoulder[std::size_t(i)] >= 0) { pose.TranslateWorld(rig.shoulder[std::size_t(i)], up * (0.004f * amount * s)); }
        }
    }
}

// ---- ProceduralRig -----------------------------------------------------------------------------------------------

BodyMetrics BodyMetrics::Measure(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up) {
    BodyMetrics b;
    auto length = [&](int a, int c) { return a >= 0 && c >= 0 ? (pose.Position(c) - pose.Position(a)).Length() : 0.0f; };
    const float ground = Dot(pose.World().TransformPoint({0, 0, 0}), up);
    if (rig.HasLegs()) {
        b.thigh = 0.5f * (length(rig.upperLeg[0], rig.lowerLeg[0]) + length(rig.upperLeg[1], rig.lowerLeg[1]));
        b.shin = 0.5f * (length(rig.lowerLeg[0], rig.foot[0]) + length(rig.lowerLeg[1], rig.foot[1]));
        b.ankle = std::max(0.02f, 0.5f * (Dot(pose.Position(rig.foot[0]), up) + Dot(pose.Position(rig.foot[1]), up)) - ground);
        b.hipHeight = 0.5f * (Dot(pose.Position(rig.upperLeg[0]), up) + Dot(pose.Position(rig.upperLeg[1]), up)) - ground;
    } else if (rig.hips >= 0) {
        b.hipHeight = Dot(pose.Position(rig.hips), up) - ground;
    }
    if (rig.HasArms()) {
        b.upperArm = length(rig.upperArm[1], rig.lowerArm[1]), b.forearm = length(rig.lowerArm[1], rig.hand[1]);
        b.shoulderWidth = length(rig.upperArm[0], rig.upperArm[1]);
    }
    b.scale = std::clamp(b.hipHeight / 0.95f, 0.2f, 5.0f);
    return b;
}

void ProceduralRig::Update(gltf::Model& model, const Mat4& world, const IAnimationProbe* probe, Vec3 forward, bool moving, float dt, Vec3 up) {
    PoseEditor pose(model, world);
    if (!m_measured) { body = BodyMetrics::Measure(pose, rig, up), m_measured = true; }
    sit.scale = feet.scale = wallHands.scale = door.scale = body.scale;
    if (breathingOn) { breathing.Update(pose, rig, dt); }
    if (sitOn) { sit.Update(pose, rig, up, dt); }
    const float standing = 1.0f - sit.Weight();
    const IPoseLayer::Context context{probe, forward, up, moving, dt, standing, &body};
    auto runLayers = [&](IPoseLayer::Stage stage) {
        for (IPoseLayer* layer : layers) { if (layer && layer->When() == stage) { layer->Apply(pose, rig, context); } }
    };
    runLayers(IPoseLayer::Stage::BeforeFeet);
    if (feetOn && probe) {
        feet.lockWeight = standing;
        feet.Update(pose, rig, *probe, up, dt);
    }
    if (wallHandsOn && probe && standing > 0.99f) { wallHands.Update(pose, rig, *probe, forward, up, moving, dt); }
    if (door.active || door.phase != DoorInteraction::Phase::Idle) { door.Update(*this, world.TransformPoint({0, 0, 0}), forward, up); }
    runLayers(IPoseLayer::Stage::AfterFeet);
    if (reachOn) { reach.Update(pose, rig, up, dt); }
    if (gazeOn) { gaze.Update(pose, rig, forward, up, dt); }
}

} // namespace macro::anim
