#pragma once
// Leaning and two-avatar behaviours (report E items 9-10), on top of Procedural.hpp:
//
//   LeanOnWall    standing still with a wall close behind or beside: after a moment the body settles back against it
//                 (hips shift, spine tilts, shoulders touch), and comes off it when the character moves
//   BumpReaction  a push (a contact's relative velocity, an elbow in a crowd) turns the upper body away and lets it
//                 spring back - a decaying spring offset, so pushes add up and never pop
//   HandHold      two characters holding hands: the grip point between their hands, both reaching for it
//   Hug           arms around a partner's back at chest height, chest close, head turned aside (both characters
//                 run one, each with the other as partner)
//   SelectGrip    which of an object's grip points a hand takes: in reach, approached palm-first, on the hand's own
//                 side, not behind something, and sticking with the current one unless another is clearly better
//
// LeanOnWall, BumpReaction and Hug are IPoseLayers: add them to ProceduralRig::layers and its Update runs them.
//
// The world is read through IAnimationProbe; nothing here knows physics. Units: metres, seconds, radians.

#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

class LeanOnWall final : public IPoseLayer {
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
    Stage When() const override { return Stage::BeforeFeet; } // (moves the hips: the feet stay planted)
    void Apply(PoseEditor& pose, const HumanoidRig& rig, const Context& c) override {
        if (c.probe && c.standing > 0.99f) { scale = c.body ? c.body->scale : scale, Update(pose, rig, *c.probe, c.forward, c.up, c.moving, c.dt); }
    }

private:
    float m_still = 0, m_weight = 0;
    Vec3 m_normal{}, m_point{};
    bool m_have = false;
};

class BumpReaction final : public IPoseLayer {
public:
    float halflife = 0.18f;  ///< how fast the body recovers
    float strength = 0.35f;  ///< radians of upper-body turn per m/s of push
    float maxAngle = 0.6f;
    /// A push at `point` (world) moving `velocity` (m/s): the chest turns away from it.
    void Bump(const PoseEditor& pose, const HumanoidRig& rig, Vec3 point, Vec3 velocity, Vec3 up = {0, 1, 0});
    void Update(PoseEditor& pose, const HumanoidRig& rig, float dt);
    float Angle() const { return m_offset.Length(); }
    Stage When() const override { return Stage::AfterFeet; }
    void Apply(PoseEditor& pose, const HumanoidRig& rig, const Context& c) override { Update(pose, rig, c.dt); }

private:
    Vec3 m_offset{}, m_velocity{}; ///< scaled-axis rotation of the spine (world) and its rate
};

/// Where two hands meet when `a`'s hand `sideA` holds `b`'s hand `sideB`: between the two shoulders, at hip height
/// plus a little, pulled no further than both arms reach. Set each rig's Reach goal to it (normals face each other).
struct HandHoldGrip { Vec3 point, normalA, normalB; bool reachable = false; };
HandHoldGrip HandHold(const PoseEditor& a, const HumanoidRig& rigA, int sideA, const PoseEditor& b, const HumanoidRig& rigB, int sideB, Vec3 up = {0, 1, 0});
/// HandHold wired to two ProceduralRigs: sets (or, out of reach, clears) each rig's Reach goal for the hand. Call each
/// frame before both Updates; `holding` false lets go. Returns whether the hands meet.
bool HoldHands(gltf::Model& a, const Mat4& worldA, ProceduralRig& rigA, int sideA, gltf::Model& b, const Mat4& worldB, ProceduralRig& rigB, int sideB,
               bool holding = true, Vec3 up = {0, 1, 0});

/// Where a partner is, for Hug (take it from their posed model: HugPartner::From).
struct HugPartner {
    Vec3 chest{}, forward{0, 0, 1};
    float shoulderWidth = 0.38f, chestDepth = 0.22f; ///< their body (BodyMetrics) - arms wrap this
    bool valid = false;
    static HugPartner From(const PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up = {0, 1, 0});
};

/// Hugging: within reach of the partner (chests closer than `reach`), both arms wrap their back - one higher over
/// the shoulder blade, one lower round the waist, so two people's arms do not collide - the chest leans in and the
/// head turns to the side. The game brings the two bodies close (root motion); `active` false lets go.
class Hug final : public IPoseLayer {
public:
    struct Settings {
        float reach = 0.75f;       ///< chest to chest (m): closer than this, the arms go round
        float blendSeconds = 0.5f; ///< into / out of the hug
        float lean = 0.18f;        ///< radians the upper body tips towards the partner
        float headTurn = 0.6f;     ///< radians the head turns aside (to the right: people mirror each other)
        bool highRight = true;     ///< the right arm goes over the shoulder, the left round the waist (the partner: false)
    };
    Settings settings;
    HugPartner partner;
    bool active = false;
    Stage When() const override { return Stage::AfterFeet; }
    void Apply(PoseEditor& pose, const HumanoidRig& rig, const Context& c) override;
    float Weight() const { return m_weight; }
    bool Hugging() const { return m_weight > 0.99f; }

private:
    float m_weight = 0;
};

/// A place a hand can take hold of: a handle, a rung, a ledge, a partner's shoulder.
struct GripPoint {
    Vec3 point{}, normal{0, 0, 1}; ///< normal: out of the surface, towards where the palm comes from
    float preference = 0;          ///< subtracted from the cost (prefer a designer's favourite)
};
struct GripChoice {
    int index = -1;      ///< into the candidates; -1 = none reachable
    float cost = 0;
    Vec3 point{}, normal{};
};
/// Picks the grip for hand `side`: within 98% of the arm's length from the shoulder, line of sight from the shoulder
/// (when a probe is given), scored by distance from the hand now, how squarely the palm meets it (from the side its
/// normal faces), and crossing over to the other side of the body; `current` (the grip held) gets a hysteresis bonus
/// so the hand does not flick between two near-equal grips.
GripChoice SelectGrip(const PoseEditor& pose, const HumanoidRig& rig, int side, std::span<const GripPoint> candidates, const IAnimationProbe* probe = nullptr,
                      int current = -1, Vec3 up = {0, 1, 0});

} // namespace macro::anim
