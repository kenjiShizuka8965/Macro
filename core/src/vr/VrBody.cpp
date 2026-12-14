#include <algorithm>
#include <cmath>

#include "macro/core/vr/IVrSystem.hpp"

namespace macro {

Vec3 TwoBoneMiddle(Vec3 root, Vec3 target, float a, float b, Vec3 pole) {
    Vec3 toTarget = target - root;
    float d = toTarget.Length();
    if (d < 1e-5f) { return root + (pole - root).Normalized() * a; }
    const Vec3 dir = toTarget * (1.0f / d);
    d = std::clamp(d, std::fabs(a - b) + 1e-4f, a + b - 1e-4f);
    // Law of cosines: distance along root->target to the foot of the middle joint, and the height above it.
    const float along = (a * a - b * b + d * d) / (2.0f * d);
    const float up = std::sqrt(std::max(a * a - along * along, 0.0f));
    Vec3 bend = (pole - root) - dir * Dot(pole - root, dir); // the pole's direction, perpendicular to the chain
    bend = bend.Length() > 1e-5f ? bend.Normalized() : Vec3{0, 0, -1};
    return root + dir * along + bend * up;
}

VrBody SolveBody(const VrPose& head, const VrPose* leftHand, const VrPose* rightHand, std::span<const VrTracker> trackers, float height) {
    VrBody body;
    body.height = height;
    body.source = VrBodySource::Inferred;
    const VrTracker* role[16] = {};
    for (const VrTracker& t : trackers) {
        if (t.active && IsBodyRole(t.role)) { role[std::size_t(t.role)] = &t, body.source = VrBodySource::Trackers; }
    }
    auto tracker = [&](VrTrackerRole r) { return role[std::size_t(r)]; };
    auto set = [&](VrBodyJoint j, Vec3 p, Quat q, bool tracked) { body.joints[std::size_t(j)] = {p, q}, body.tracked[std::size_t(j)] = tracked; };

    // The body faces where the head faces, flattened (yaw only), unless a waist tracker says otherwise.
    Vec3 forward = head.orientation.Rotate({0, 0, -1});
    forward.y = 0;
    forward = forward.Length() > 1e-4f ? forward.Normalized() : Vec3{0, 0, -1};
    Quat yaw = Quat::AxisAngle({0, 1, 0}, std::atan2(-forward.x, -forward.z));
    const float h = height;
    // Standard proportions (fractions of height; Drillis & Contini).
    const float neckToHead = 0.06f * h, hipsY = 0.53f * h, shoulderY = 0.82f * h;
    const float shoulderHalf = 0.13f * h, hipHalf = 0.09f * h, upperArm = 0.186f * h, foreArm = 0.146f * h;
    const float thigh = 0.245f * h, shin = 0.246f * h, footLength = 0.15f * h;
    const Vec3 right = yaw.Rotate({1, 0, 0}), fwd = yaw.Rotate({0, 0, -1}), upV{0, 1, 0};

    set(VrBodyJoint::Head, head.position, head.orientation, true);
    const Vec3 neck = head.position - upV * neckToHead - fwd * 0.03f * h; // the head pivots behind the eyes
    set(VrBodyJoint::Neck, neck, yaw, false);
    // Hips: the waist tracker, else under the neck at standing height (crouching lowers the head, so drop with it).
    const float standingDrop = std::max(0.0f, (0.94f * h) - head.position.y);
    Vec3 hips = neck - upV * (shoulderY - hipsY + 0.04f * h);
    Quat hipsQ = yaw;
    if (const VrTracker* w = tracker(VrTrackerRole::Waist)) {
        hips = w->pose.position, hipsQ = w->pose.orientation;
    } else {
        hips.y = std::max(hipsY - standingDrop, 0.25f * h);
    }
    set(VrBodyJoint::Hips, hips, hipsQ, tracker(VrTrackerRole::Waist) != nullptr);
    Vec3 chest = hips + (neck - hips) * 0.55f;
    Quat chestQ = yaw;
    if (const VrTracker* c = tracker(VrTrackerRole::Chest)) { chest = c->pose.position, chestQ = c->pose.orientation; }
    set(VrBodyJoint::Spine, hips + (chest - hips) * 0.5f, yaw, false);
    set(VrBodyJoint::Chest, chest, chestQ, tracker(VrTrackerRole::Chest) != nullptr);
    set(VrBodyJoint::UpperChest, chest + (neck - chest) * 0.5f, chestQ, false);

    // Arms: shoulders either side of the neck, hands from the controllers (or hanging), elbows from IK.
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        const VrPose* hand = side == 0 ? leftHand : rightHand;
        const auto J = [&](VrBodyJoint left, VrBodyJoint rightJ) { return side == 0 ? left : rightJ; };
        const Vec3 shoulder = neck - upV * 0.03f * h + right * (s * shoulderHalf);
        set(J(VrBodyJoint::LeftShoulder, VrBodyJoint::RightShoulder), neck + right * (s * shoulderHalf * 0.4f), yaw, false);
        set(J(VrBodyJoint::LeftUpperArm, VrBodyJoint::RightUpperArm), shoulder, yaw, false);
        const Vec3 handPos = hand ? hand->position : shoulder - upV * (upperArm + foreArm) * 0.98f;
        const VrTracker* elbowT = tracker(side == 0 ? VrTrackerRole::LeftElbow : VrTrackerRole::RightElbow);
        const Vec3 elbow = elbowT ? elbowT->pose.position : TwoBoneMiddle(shoulder, handPos, upperArm, foreArm, shoulder + right * (s * 0.3f) - upV * 0.5f - fwd * 0.1f);
        set(J(VrBodyJoint::LeftLowerArm, VrBodyJoint::RightLowerArm), elbow, yaw, elbowT != nullptr);
        const VrTracker* wrist = tracker(side == 0 ? VrTrackerRole::LeftWrist : VrTrackerRole::RightWrist);
        set(J(VrBodyJoint::LeftHand, VrBodyJoint::RightHand), wrist ? wrist->pose.position : handPos,
            wrist ? wrist->pose.orientation : hand ? hand->orientation : yaw, hand != nullptr || wrist != nullptr);
    }

    // Legs: feet from trackers (or under the hips on the floor), knees from trackers or IK bending forward.
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        const auto J = [&](VrBodyJoint left, VrBodyJoint rightJ) { return side == 0 ? left : rightJ; };
        const Vec3 hip = hips + hipsQ.Rotate({s * hipHalf, -0.03f * h, 0});
        set(J(VrBodyJoint::LeftUpperLeg, VrBodyJoint::RightUpperLeg), hip, hipsQ, false);
        const VrTracker* footT = tracker(side == 0 ? VrTrackerRole::LeftFoot : VrTrackerRole::RightFoot);
        Vec3 foot = footT ? footT->pose.position : Vec3{hip.x, 0.04f * h, hip.z};
        const Quat footQ = footT ? footT->pose.orientation : yaw;
        const VrTracker* kneeT = tracker(side == 0 ? VrTrackerRole::LeftKnee : VrTrackerRole::RightKnee);
        const Vec3 knee = kneeT ? kneeT->pose.position : TwoBoneMiddle(hip, foot, thigh, shin, (hip + foot) * 0.5f + fwd * 0.5f);
        set(J(VrBodyJoint::LeftLowerLeg, VrBodyJoint::RightLowerLeg), knee, hipsQ, kneeT != nullptr);
        set(J(VrBodyJoint::LeftFoot, VrBodyJoint::RightFoot), foot, footQ, footT != nullptr);
        set(J(VrBodyJoint::LeftToes, VrBodyJoint::RightToes), foot + footQ.Rotate({0, 0, -footLength * 0.7f}), footQ, false);
    }
    return body;
}

} // namespace macro

namespace macro {

std::string_view FaceShapeName(VrFaceShape shape) {
    static constexpr std::string_view kNames[kVrFaceShapes] = {
        "eyeBlinkLeft", "eyeLookDownLeft", "eyeLookInLeft", "eyeLookOutLeft", "eyeLookUpLeft", "eyeSquintLeft", "eyeWideLeft",
        "eyeBlinkRight", "eyeLookDownRight", "eyeLookInRight", "eyeLookOutRight", "eyeLookUpRight", "eyeSquintRight", "eyeWideRight",
        "jawForward", "jawLeft", "jawRight", "jawOpen",
        "mouthClose", "mouthFunnel", "mouthPucker", "mouthLeft", "mouthRight", "mouthSmileLeft", "mouthSmileRight", "mouthFrownLeft",
        "mouthFrownRight", "mouthDimpleLeft", "mouthDimpleRight", "mouthStretchLeft", "mouthStretchRight", "mouthRollLower",
        "mouthRollUpper", "mouthShrugLower", "mouthShrugUpper", "mouthPressLeft", "mouthPressRight", "mouthLowerDownLeft",
        "mouthLowerDownRight", "mouthUpperUpLeft", "mouthUpperUpRight",
        "browDownLeft", "browDownRight", "browInnerUp", "browOuterUpLeft", "browOuterUpRight",
        "cheekPuff", "cheekSquintLeft", "cheekSquintRight", "noseSneerLeft", "noseSneerRight", "tongueOut",
    };
    return std::size_t(shape) < kVrFaceShapes ? kNames[std::size_t(shape)] : std::string_view{};
}

} // namespace macro
