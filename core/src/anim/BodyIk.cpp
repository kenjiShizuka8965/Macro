#include "macro/core/anim/BodyIk.hpp"

#include <algorithm>
#include <cmath>

namespace macro::anim {

namespace {

constexpr float kPi = 3.14159265f;

Quat Scaled(Quat q, float w) { return Slerp(Quat{}, q, std::clamp(w, 0.0f, 1.0f)); }
float Smooth(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }
float Wrap(float a) { while (a > kPi) { a -= 2 * kPi; } while (a < -kPi) { a += 2 * kPi; } return a; }
float YawOf(Vec3 forward) { return std::atan2(-forward.x, -forward.z); } // 0 = facing -z (y up)
float AngleOf(Quat q) { return 2.0f * std::acos(std::clamp(std::fabs(q.w), 0.0f, 1.0f)); }
Vec3 Lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
Vec3 ClosestOnSegment(Vec3 a, Vec3 b, Vec3 p) {
    const Vec3 ab = b - a;
    const float l2 = Dot(ab, ab);
    return l2 < 1e-10f ? a : a + ab * std::clamp(Dot(p - a, ab) / l2, 0.0f, 1.0f);
}

} // namespace

void BodyIk::Bind(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up) {
    m_bound = false;
    if (rig.hips < 0 || rig.head < 0 || !rig.HasArms()) { return; }
    m_up = up.Normalized();
    m_metrics = BodyMetrics::Measure(pose, rig, m_up);
    const float s = m_metrics.scale;
    // Which way the rest pose faces in the world, from the rig itself (toes, eyes, shoulders): not from the world
    // matrix, which only says where model -z goes (glTF characters face +z, VRM 0.x ones -z).
    const Quat unturn = Quat::AxisAngle(m_up, -YawOf(RestFacing(pose, rig, m_up)));
    const int chest = rig.chest >= 0 ? rig.chest : rig.spine >= 0 ? rig.spine : rig.hips;
    m_headRest = unturn * pose.Rotation(rig.head);
    m_chestRestInv = (unturn * pose.Rotation(chest)).Conjugate();
    const Vec3 head = pose.Position(rig.head);
    if (rig.eye[0] >= 0 && rig.eye[1] >= 0) {
        m_eyeOffset = pose.Rotation(rig.head).Conjugate().Rotate((pose.Position(rig.eye[0]) + pose.Position(rig.eye[1])) * 0.5f - head);
    } else {
        m_eyeOffset = m_headRest.Conjugate().Rotate(Vec3{0, 0.07f, -0.09f} * s);
    }
    const Vec3 hips = pose.Position(rig.hips), origin = pose.World().TransformPoint({0, 0, 0});
    for (int side = 0; side < 2; ++side) {
        const std::size_t i = std::size_t(side);
        m_handRest[i] = unturn * pose.Rotation(rig.hand[i]);
        { // the grip a controller has in this rest hand, held like a handshake: -z along the forearm and +y out of
          // the thumb side of the fist. In a rest pose (T or A, palms down) the thumbs point forward (-z), so the
          // controller's top faces forward there.
            Vec3 arm = unturn.Rotate(pose.Position(rig.hand[i]) - pose.Position(rig.lowerArm[i]));
            arm = arm.LengthSquared() > 1e-10f ? arm.Normalized() : Vec3{side == 0 ? -1.0f : 1.0f, 0, 0};
            const Vec3 thumb{0, 0, -1};
            Vec3 upish = thumb - arm * Dot(thumb, arm);
            if (upish.LengthSquared() < 1e-6f) { upish = m_up - arm * Dot(m_up, arm); }
            const Quat along = FromTo({0, 0, -1}, arm);
            m_gripRest[i] = (FromTo(along.Rotate({0, 1, 0}), upish.Normalized()) * along).Normalized();
        }
        if (rig.HasLegs()) {
            m_footRest[i] = unturn * pose.Rotation(rig.foot[i]);
            const Vec3 foot = unturn.Rotate(pose.Position(rig.foot[i]) - hips);
            m_footSide[i] = foot.x, m_ankle[i] = Dot(pose.Position(rig.foot[i]) - origin, m_up);
        }
    }
    m_restHeadHeight = Dot(head - origin, m_up);
    // Capsules from the proportions (Capsules() can be replaced by ones fitted to the skin).
    m_capsules.clear();
    auto capsule = [&](int bone, int to, float radius) {
        if (bone < 0 || to < 0) { return; }
        const Quat inv = pose.Rotation(bone).Conjugate();
        m_capsules.push_back({bone, {}, inv.Rotate(pose.Position(to) - pose.Position(bone)), radius * s});
    };
    capsule(rig.hips, chest, 0.13f);
    capsule(chest, rig.neck >= 0 ? rig.neck : rig.head, 0.12f);
    if (rig.HasLegs()) { capsule(rig.upperLeg[0], rig.lowerLeg[0], 0.075f), capsule(rig.upperLeg[1], rig.lowerLeg[1], 0.075f); }
    {   // the head: a sphere just above and behind the eyes
        const Vec3 c = m_eyeOffset + pose.Rotation(rig.head).Conjugate().Rotate(m_up * 0.02f * s);
        m_capsules.push_back({rig.head, c * 0.6f, c * 0.6f, 0.1f * s});
    }
    m_started = false;
    m_bound = true;
}

Vec3 BodyIk::RestFacing(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up) {
    up = up.Normalized();
    auto flat = [&](Vec3 v) { return v - up * Dot(v, up); };
    Vec3 f{};
    if (rig.HasLegs() && rig.toes[0] >= 0 && rig.toes[1] >= 0) {
        f = flat(pose.Position(rig.toes[0]) - pose.Position(rig.foot[0]) + pose.Position(rig.toes[1]) - pose.Position(rig.foot[1]));
    }
    if (f.LengthSquared() < 1e-8f && rig.head >= 0 && rig.eye[0] >= 0 && rig.eye[1] >= 0) {
        f = flat((pose.Position(rig.eye[0]) + pose.Position(rig.eye[1])) * 0.5f - pose.Position(rig.head));
    }
    if (f.LengthSquared() < 1e-8f && rig.HasArms()) { // facing = up x (right shoulder - left shoulder)
        f = flat(Cross(up, pose.Position(rig.upperArm[1]) - pose.Position(rig.upperArm[0])));
    }
    return f.LengthSquared() > 1e-8f ? f.Normalized() : Vec3{0, 0, 1};
}

Vec3 BodyIk::Collide(const PoseEditor& pose, Vec3 from, Vec3 target, const IAnimationProbe* probe) const {
    const float hand = settings.handRadius * m_metrics.scale;
    for (int pass = 0; pass < 2; ++pass) {
        for (const BodyCapsule& c : m_capsules) {
            const Vec3 p = pose.Position(c.bone);
            const Quat r = pose.Rotation(c.bone);
            const Vec3 near = ClosestOnSegment(p + r.Rotate(c.a), p + r.Rotate(c.b), target);
            const Vec3 out = target - near;
            const float d = out.Length(), need = c.radius + hand;
            if (d >= need) { continue; }
            Vec3 n = d > 1e-5f ? out * (1.0f / d) : from - near;
            n = n.Length() > 1e-5f ? n.Normalized() : m_up;
            target = near + n * need;
        }
    }
    if (probe) { // the world: stop the hand on the first surface between the shoulder and the target
        const Vec3 d = target - from;
        const float len = d.Length();
        if (len > 1e-4f) {
            if (const auto hit = probe->Raycast(from, d * (1.0f / len), len + hand)) { target = hit->point + hit->normal * hand; }
        }
    }
    return target;
}

void BodyIk::SolveArm(PoseEditor& pose, const HumanoidRig& rig, int side, Vec3 target, Quat rotation, Vec3 up, Vec3 forward, float dt) {
    const std::size_t i = std::size_t(side);
    const int upper = rig.upperArm[i], lower = rig.lowerArm[i], hand = rig.hand[i];
    const float a = (pose.Position(lower) - pose.Position(upper)).Length(), b = (pose.Position(hand) - pose.Position(lower)).Length();
    const float reach = a + b;
    if (reach < 1e-4f) { return; }
    // the clavicle: lifts / reaches forward on long or high reaches
    if (rig.shoulder[i] >= 0) {
        const Vec3 d = target - pose.Position(upper);
        const float far = std::clamp((d.Length() / reach - 0.75f) / 0.35f, 0.0f, 1.0f);
        const float high = std::clamp(Dot(d.Normalized(), up) - 0.2f, 0.0f, 1.0f);
        const float angle = settings.shoulderLift * std::min(1.0f, far + high * 0.6f);
        if (angle > 1e-3f) {
            const Vec3 base = pose.Position(rig.shoulder[i]);
            const Quat q = FromTo(pose.Position(upper) - base, target - base);
            const float full = AngleOf(q);
            if (full > 1e-4f) { pose.RotateWorld(rig.shoulder[i], Scaled(q, std::min(1.0f, angle / full))); }
        }
    }
    const Vec3 shoulder = pose.Position(upper);
    // soft reach: the last few percent of the arm's length eases in (no snap to straight)
    Vec3 d = target - shoulder;
    const float len = d.Length(), soft = settings.reachSoftness * reach, knee = reach - soft;
    if (len > knee && soft > 1e-5f) { target = shoulder + d * ((knee + soft * (1.0f - std::exp(-(len - knee) / soft))) / len); }
    // the comfort pole: elbows down, out and back; rising out as the hand goes above the shoulder
    const Vec3 out = Cross(forward, up).Normalized() * (side == 0 ? -1.0f : 1.0f);
    const float h = std::clamp(Dot(target - shoulder, up) / reach, -1.0f, 1.0f);
    const Vec3 want = (out * (0.55f + 0.4f * std::max(h, 0.0f)) - forward * 0.3f - up * (1.0f - std::clamp(h + 0.4f, 0.0f, 1.0f))).Normalized();
    Vec3& pole = m_hand[i].pole;
    pole = pole.LengthSquared() < 0.5f ? want : Lerp(pole, want, 1.0f - std::exp(-settings.poleSmoothing * dt)).Normalized();
    pose.TwoBoneIk(upper, lower, hand, target, shoulder + pole * reach, 1.0f);
    // the hand's twist about the forearm: half on the forearm, then the hand exactly
    const Quat delta = rotation * pose.Rotation(hand).Conjugate();
    const Vec3 axis = (pose.Position(hand) - pose.Position(lower)).Normalized();
    const Vec3 v{delta.x, delta.y, delta.z};
    const Vec3 along = axis * Dot(v, axis);
    Quat twist{along.x, along.y, along.z, delta.w};
    if (twist.x * twist.x + twist.y * twist.y + twist.z * twist.z + twist.w * twist.w > 1e-8f) {
        pose.RotateWorld(lower, Scaled(twist.Normalized(), 0.5f));
    }
    pose.RotateWorld(hand, (rotation * pose.Rotation(hand).Conjugate()).Normalized());
}

void BodyIk::Update(PoseEditor& pose, const HumanoidRig& rig, const Input& in, const IAnimationProbe* probe) {
    if (!m_bound) { return; }
    const Vec3 up = m_up;
    const float s = m_metrics.scale, dt = std::max(in.dt, 1e-4f);
    // ---- hips yaw: follow the head past the dead zone, then catch up to it
    Vec3 look = in.head.orientation.Rotate({0, 0, -1});
    look = look - up * Dot(look, up);
    if (look.LengthSquared() < 1e-6f) { look = in.head.orientation.Rotate({0, 1, 0}); } // looking straight down: the top of the head
    const float headYaw = YawOf(look);
    if (!m_started) { m_yaw = headYaw; }
    const float diff = Wrap(headYaw - m_yaw), mag = std::fabs(diff);
    if (mag > settings.hipDeadZone) { m_turning = true; }
    if (m_turning) {
        const float step = std::max(mag - settings.hipDeadZone, std::min(mag, settings.hipTurnRate * dt));
        m_yaw = Wrap(m_yaw + (diff > 0 ? step : -step));
        if (mag - step < 0.05f) { m_turning = false; }
    }
    const Quat yaw = Quat::AxisAngle(up, m_yaw);
    const Vec3 forward = yaw.Rotate({0, 0, -1});
    pose.RotateWorld(rig.hips, Quat::AxisAngle(up, Wrap(m_yaw - YawOf(RestFacing(pose, rig, up))))); // (the pose is still the rest / animated one here)
    // ---- spine: the head's rotation shared down the spine; the head takes the rest exactly
    const Quat headTarget = (in.head.orientation * m_headRest).Normalized();
    float done = 0;
    const int spine[3] = {rig.spine, rig.chest, rig.neck};
    for (int k = 0; k < 3; ++k) {
        const float share = settings.spineShare[std::size_t(k)];
        if (spine[k] < 0 || spine[k] == rig.hips || done >= 0.999f) { continue; }
        const Quat d = headTarget * pose.Rotation(rig.head).Conjugate();
        pose.RotateWorld(spine[k], Scaled(d.Normalized(), share / (1.0f - done)));
        done += share;
    }
    pose.RotateWorld(rig.head, (headTarget * pose.Rotation(rig.head).Conjugate()).Normalized());
    // ---- hips: the body moves so the eyes are where the headset is
    const Vec3 eyes = pose.Position(rig.head) + pose.Rotation(rig.head).Rotate(m_eyeOffset);
    pose.TranslateWorld(rig.hips, in.head.position - eyes);
    // ---- legs: planted feet that step when the hips leave them behind; crouching bends the knees
    if (rig.HasLegs()) {
        const Vec3 origin = pose.World().TransformPoint({0, 0, 0});
        const Vec3 hips = pose.Position(rig.hips);
        const Vec3 ground = hips - up * Dot(hips - origin, up);
        std::array<Vec3, 2> desired;
        for (int f = 0; f < 2; ++f) { desired[std::size_t(f)] = ground + yaw.Rotate({m_footSide[std::size_t(f)], 0, 0}) + up * m_ankle[std::size_t(f)]; }
        if (!m_started) { m_feet = desired, m_footT = {1, 1}; }
        const bool stepping = m_footT[0] < 1 || m_footT[1] < 1;
        const Vec3 mid = (m_feet[0] + m_feet[1]) * 0.5f;
        Vec3 drift = mid - (desired[0] + desired[1]) * 0.5f;
        drift = drift - up * Dot(drift, up);
        const Vec3 feetAcross = m_feet[1] - m_feet[0];
        const float feetYaw = YawOf(Cross(up, feetAcross)), turned = std::fabs(Wrap(feetYaw - m_yaw));
        if (!stepping && (drift.Length() > settings.stepDistance * s || turned > 0.6f)) { // step the foot farther from its spot first
            const int f = (m_feet[0] - desired[0]).Length() > (m_feet[1] - desired[1]).Length() ? 0 : 1;
            m_footFrom[std::size_t(f)] = m_feet[std::size_t(f)], m_footTo[std::size_t(f)] = desired[std::size_t(f)], m_footT[std::size_t(f)] = 0;
        }
        for (int f = 0; f < 2; ++f) {
            const std::size_t i = std::size_t(f);
            if (m_footT[i] < 1) {
                m_footT[i] = std::min(1.0f, m_footT[i] + dt / settings.stepSeconds);
                const float t = Smooth(m_footT[i]);
                m_feet[i] = Lerp(m_footFrom[i], m_footTo[i], t) + up * (std::sin(m_footT[i] * kPi) * 0.07f * s);
                if (m_footT[i] >= 1) { // the other foot follows if it is still out of place
                    const std::size_t o = 1 - i;
                    if ((m_feet[o] - desired[o]).Length() > settings.stepDistance * s * 0.5f && m_footT[o] >= 1) {
                        m_footFrom[o] = m_feet[o], m_footTo[o] = desired[o], m_footT[o] = 0;
                    }
                }
            }
            const Vec3 knee = pose.Position(rig.lowerLeg[i]);
            pose.TwoBoneIk(rig.upperLeg[i], rig.lowerLeg[i], rig.foot[i], m_feet[i], knee + forward * 0.5f + up * 0.1f, 1.0f);
            pose.RotateWorld(rig.foot[i], (yaw * m_footRest[i] * pose.Rotation(rig.foot[i]).Conjugate()).Normalized());
        }
    }
    // ---- hands
    const int chestBone = rig.chest >= 0 ? rig.chest : rig.spine >= 0 ? rig.spine : rig.hips;
    const Vec3 chest = pose.Position(chestBone);
    const Quat unyaw = yaw.Conjugate();
    for (int side = 0; side < 2; ++side) {
        const std::size_t i = std::size_t(side);
        Hand& h = m_hand[i];
        const Quat canonical = m_gripRest[i]; // a controller held in the rest pose (T or A)
        const Vec3 shoulder = pose.Position(rig.upperArm[i]);
        const Vec3 out = Cross(forward, up).Normalized() * (side == 0 ? -1.0f : 1.0f);
        const float arm = m_metrics.upperArm + m_metrics.forearm;
        const Vec3 restPos = shoulder - up * (arm * 0.96f) + forward * (0.06f * s) + out * (0.03f * s);
        const Quat restRot = (FromTo(out, -up) * yaw * m_handRest[i]).Normalized();
        Vec3 goal;
        Quat goalRot;
        if (in.tracked[i]) {
            const IkPose& g = in.hands[i];
            goal = g.position + g.orientation.Rotate(settings.gripToWrist);
            goalRot = (g.orientation * Quat::AxisAngle({1, 0, 0}, settings.gripPitch) * canonical.Conjugate() * m_handRest[i]).Normalized();
            const Vec3 local = unyaw.Rotate(goal - chest);
            if (h.state == HandState::Tracked && h.hadPose) {
                h.localVel = Lerp(h.localVel, (local - h.localPos) * (1.0f / dt), 0.5f);
            } else {
                h.localVel = {}, h.foundFor = h.hadPose ? 0.0f : settings.returnSeconds;
            }
            h.localPos = local, h.localRot = unyaw * goalRot;
            h.foundFor += dt;
            const float b = Smooth(h.foundFor / std::max(settings.returnSeconds, 1e-4f));
            if (b < 1 && h.hadPose) { goal = Lerp(h.output, goal, b), goalRot = Slerp(h.outputRot, goalRot, b); }
            h.state = HandState::Tracked, h.lostFor = 0, h.behind = h.hip = false, h.hadPose = true;
        } else if (!h.hadPose) {
            goal = restPos, goalRot = restRot, h.state = HandState::Rest;
        } else {
            h.lostFor += dt;
            const float tau = std::max(settings.predictSeconds * 0.3f, 1e-3f);
            Vec3 vel = h.localVel;
            if (vel.Length() > 3.0f) { vel = vel.Normalized() * 3.0f; }
            const float e = std::min(h.lostFor, settings.predictSeconds);
            const Vec3 coast = h.localPos + vel * (tau * (1.0f - std::exp(-e / tau)));
            h.behind = coast.z > 0.0f && coast.y > -0.05f * s;                  // behind the chest, shoulder height or above
            h.hip = coast.y < -0.3f * s && std::fabs(coast.x) > 0.1f * s;       // down at the side
            const Vec3 held = chest + yaw.Rotate(coast);
            const Quat heldRot = (yaw * h.localRot).Normalized();
            const float k = Smooth((h.lostFor - settings.predictSeconds) / std::max(settings.settleSeconds, 1e-4f));
            if (h.behind || h.hip) {
                goal = held, goalRot = heldRot;
                h.state = h.lostFor < settings.predictSeconds ? HandState::Predicted : HandState::Held;
            } else {
                goal = Lerp(held, restPos, k), goalRot = Slerp(heldRot, restRot, k);
                h.state = k >= 1 ? HandState::Rest : HandState::Predicted;
            }
        }
        goal = Collide(pose, shoulder, goal, probe);
        h.target = goal, h.output = goal, h.outputRot = goalRot;
        SolveArm(pose, rig, side, goal, goalRot, up, forward, dt);
    }
    m_started = true;
}

} // namespace macro::anim
