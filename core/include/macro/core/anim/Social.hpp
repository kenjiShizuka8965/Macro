#pragma once
// Leaning and two-avatar behaviours (report E items 9-10), on top of Procedural.hpp:
//
//   LeanOnWall    standing still with a wall close behind or beside: after a moment the body settles back against it
//                 (hips shift, spine tilts, shoulders touch), and comes off it when the character moves
//   BumpReaction  a push (a contact's relative velocity, an elbow in a crowd) turns the upper body away and lets it
//                 spring back - a decaying spring offset, so pushes add up and never pop
//   HandHold      two characters holding hands: the grip point between their hands, both reaching for it
//
// The world is read through IAnimationProbe; nothing here knows physics. Units: metres, seconds, radians.

#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

class LeanOnWall {
public:
    struct Settings {
        float reach = 0.45f;        ///< a wall this close to the back (or side) of the chest can be leant on
        float backThickness = 0.12f;///< chest centre to the back's surface
        float settleSeconds = 1.2f; ///< still this long before leaning
        float blendSeconds = 0.6f;  ///< into / out of the lean
        float maxTilt = 0.35f;      ///< radians the spine tips towards the wall at most
    };
    Settings settings;
    float scale = 1.0f; ///< body size (BodyMetrics::scale)
    /// `moving`: walking (no leaning); `facing`: the character's forward.
    void Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 facing, Vec3 up, bool moving, float dt);
    float Weight() const { return m_weight; }
    bool Leaning() const { return m_weight > 0.99f; }

private:
    float m_still = 0, m_weight = 0;
    Vec3 m_normal{}, m_point{};
    bool m_have = false;
};

class BumpReaction {
public:
    float halflife = 0.18f;  ///< how fast the body recovers
    float strength = 0.35f;  ///< radians of upper-body turn per m/s of push
    float maxAngle = 0.6f;
    /// A push at `point` (world) moving `velocity` (m/s): the chest turns away from it.
    void Bump(const PoseEditor& pose, const HumanoidRig& rig, Vec3 point, Vec3 velocity, Vec3 up = {0, 1, 0});
    void Update(PoseEditor& pose, const HumanoidRig& rig, float dt);
    float Angle() const { return m_offset.Length(); }

private:
    Vec3 m_offset{}, m_velocity{}; ///< scaled-axis rotation of the spine (world) and its rate
};

/// Where two hands meet when `a`'s hand `sideA` holds `b`'s hand `sideB`: between the two shoulders, at hip height
/// plus a little, pulled no further than both arms reach. Set each rig's Reach goal to it (normals face each other).
struct HandHoldGrip { Vec3 point, normalA, normalB; bool reachable = false; };
HandHoldGrip HandHold(const PoseEditor& a, const HumanoidRig& rigA, int sideA, const PoseEditor& b, const HumanoidRig& rigB, int sideB, Vec3 up = {0, 1, 0});

} // namespace macro::anim
