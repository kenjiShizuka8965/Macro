#pragma once
// Procedural animation for humanoids: runs after the animation graph every frame and adapts the pose to the world
// and to what the character is doing. Default behaviours for a person in a town or at home:
//
//   FootPlacement  feet planted on stairs, slopes, kerbs and terrain (probe down per foot, pelvis drops to the lower
//                  foot, two-bone leg IK, feet tilted to the ground normal) - the walk cycle fits the surface
//   HandOnWall     the hand nearest a wall reaches out and rests on it while walking along it
//   Reach          a hand goes to a point the game gives: door handles, light switches, railings, a cup
//   Sit            pelvis onto a seat, feet to the floor, hands on knees / armrests / lap, optional crossed legs,
//                  sitting down and standing up blended in
//   Gaze           head + eyes look at a target the way people do: saccades with the main-sequence timing, eyes lead
//                  and the head follows for larger shifts (eyes recentre as it does), smooth pursuit of slow targets,
//                  vergence, fixation micro-movements, blinks (spontaneous and gaze-evoked), lids following the eyes
//   Breathing      a slow chest / shoulder rise, faster after running
//
// The world is reached only through IAnimationProbe (ray casts the game answers with its physics or level data), so
// the animation code depends on nothing else. Works on a posed glTF model in place; units: metres, radians.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "macro/core/anim/Pose.hpp"

namespace macro::anim {

struct ProbeHit {
    Vec3 point, normal;
    float distance = 0;
    std::uint32_t feature = 0; ///< optional: the game's id of what was hit (collider / surface), 0 = unknown
};
struct ProbeRay { Vec3 origin, direction; float maxDistance = 0; };

/// The world as procedural animation sees it (implemented by the game over its physics / level).
class IAnimationProbe {
public:
    virtual ~IAnimationProbe() = default;
    /// Nearest hit along origin + t * direction (direction normalised), 0 <= t <= maxDistance; nullopt = nothing
    /// within maxDistance (a gap, not "the floor").
    virtual std::optional<ProbeHit> Raycast(Vec3 origin, Vec3 direction, float maxDistance) const = 0;
    /// Many rays in one call (footstep whiskers): override to batch them in the physics engine. out.size() = rays.size().
    virtual void RaycastBatch(std::span<const ProbeRay> rays, std::span<std::optional<ProbeHit>> out) const {
        for (std::size_t i = 0; i < rays.size() && i < out.size(); ++i) { out[i] = Raycast(rays[i].origin, rays[i].direction, rays[i].maxDistance); }
    }
    /// A swept sphere (a foot's width on a stair edge). The default approximates it with five parallel rays.
    virtual std::optional<ProbeHit> SphereCast(Vec3 origin, Vec3 direction, float radius, float maxDistance) const;
};

/// Humanoid bones by role, found from common naming schemes (Mixamo, VRM / Unity humanoid, Unreal, Blender rigify,
/// CesiumMan-style). -1 = absent; behaviours skip what a rig does not have.
struct HumanoidRig {
    int hips = -1, spine = -1, chest = -1, neck = -1, head = -1;
    std::array<int, 2> eye{-1, -1};                      ///< [0] left, [1] right
    std::array<int, 2> upperLeg{-1, -1}, lowerLeg{-1, -1}, foot{-1, -1}, toes{-1, -1};
    std::array<int, 2> shoulder{-1, -1}, upperArm{-1, -1}, lowerArm{-1, -1}, hand{-1, -1};
    static HumanoidRig Detect(const Skeleton& skeleton);
    bool HasLegs() const { return upperLeg[0] >= 0 && lowerLeg[0] >= 0 && foot[0] >= 0 && upperLeg[1] >= 0 && lowerLeg[1] >= 0 && foot[1] >= 0; }
    bool HasArms() const { return upperArm[0] >= 0 && lowerArm[0] >= 0 && hand[0] >= 0 && upperArm[1] >= 0 && lowerArm[1] >= 0 && hand[1] >= 0; }
};

/// Pose editing in world space on a posed model (`world` places the model). After any change world matrices are
/// current again.
class PoseEditor {
public:
    PoseEditor(gltf::Model& model, const Mat4& world) : m_model(model), m_world(world), m_inverse(world.Inverse()) {}
    Vec3 Position(int bone) const { return m_world.TransformPoint(m_model.nodes[std::size_t(bone)].world.TransformPoint({0, 0, 0})); }
    Quat Rotation(int bone) const;
    /// Rotates `bone` (and so its children) by `delta`, a world-space rotation about the bone's position.
    void RotateWorld(int bone, Quat delta);
    /// Moves `bone` (and children) by a world-space offset.
    void TranslateWorld(int bone, Vec3 offset);
    /// Two-bone IK: `root` -> `mid` -> `end` reaches `target` (clamped to the chain's length), bending towards `pole`.
    /// weight 0..1 blends from the current pose.
    void TwoBoneIk(int root, int mid, int end, Vec3 target, Vec3 pole, float weight);
    /// Turns `bone` so the direction from it to `child` points along `direction` (weight 0..1).
    void Aim(int bone, int child, Vec3 direction, float weight);
    gltf::Model& Model() { return m_model; }
    const Mat4& World() const { return m_world; }

private:
    /// World matrices of `bone` and its subtree again (the rest of the model is unchanged by an edit to `bone`).
    void Refresh(int bone) {
        gltf::Node& n = m_model.nodes[std::size_t(bone)];
        m_stack.clear();
        m_stack.push_back({bone, n.parent >= 0 ? m_model.nodes[std::size_t(n.parent)].world : Mat4{}});
        while (!m_stack.empty()) {
            const auto [index, parentWorld] = m_stack.back();
            m_stack.pop_back();
            gltf::Node& c = m_model.nodes[std::size_t(index)];
            c.world = parentWorld * Mat4::Trs(c.translation, c.rotation, c.scale);
            for (int child : c.children) { m_stack.push_back({child, c.world}); }
        }
    }
    std::vector<std::pair<int, Mat4>> m_stack;
    gltf::Model& m_model;
    Mat4 m_world, m_inverse;
};

class FootstepPlanner; // Locomotion.hpp

/// A model with no clips stands in its bind pose, often a T-pose (arms out through walls and doorways). This lowers
/// arms that are near horizontal to `armDown` radians below it, elbows bent `elbow` radians forward: a relaxed
/// stand. Arms already hanging are left alone. Call after the pose is reset, before the behaviours.
void RelaxBindPose(PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up = {0, 1, 0}, float armDown = 1.25f, float elbow = 0.3f);

// ---- behaviours ----------------------------------------------------------------------------------------------------

class FootPlacement {
public:
    struct Settings {
        float maxStep = 0.45f;      ///< highest step / lowest drop handled (metres)
        float pelvisSpeed = 10.0f;  ///< 1/s: how fast the hips follow (critically damped)
        float footTilt = 0.6f;      ///< 0..1 how much the feet follow the ground's slope
        float maxTilt = 0.6f;       ///< radians
        /// Stairs: a foot moving faster than 0.4 m/s also probes where it will be this many seconds ahead and rises
        /// early for a step there, so toes clear the step's nose instead of clipping through it (0 = off).
        float lookAhead = 0.18f;
    };
    Settings settings;
    float scale = 1.0f; ///< body size (BodyMetrics::scale): distances in settings are for an adult
    void Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 up, float dt);
    float PelvisOffset() const { return m_pelvis; }
    float lockWeight = 1.0f; ///< 0 = off (jumping, swimming, ragdoll)
    /// Predictive feet (Locomotion.hpp): a swinging foot lifts for its planned foothold, and the hips start down
    /// for a planned step down `planLead` seconds before it lands. Re-plan each frame (or each footfall); null = off.
    const FootstepPlanner* plan = nullptr;
    float planLead = 0.3f;
    /// A swinging foot is steered (horizontally, up to this far) onto its planned foothold over the last planLead.
    float planSteer = 0.15f;
    /// Foot locking: a planted foot (clip lift under 2 cm) stays where it landed until it lifts again or would
    /// stretch more than lockRelease from where the clip has it; the lock blends out over lockHalflife. No sliding.
    bool footLock = false;
    float lockRelease = 0.25f, lockHalflife = 0.06f;

private:
    float m_pelvis = 0, m_pelvisVelocity = 0;
    std::array<float, 2> m_footOffset{0, 0};
    std::array<Vec3, 2> m_lastFoot{};
    bool m_hasLastFoot = false;
    std::array<bool, 2> m_locked{false, false};
    std::array<float, 2> m_ankleLift{1e9f, 1e9f}; ///< the clip's lowest lift lately (ankle height): planted = near it
    std::array<Vec3, 2> m_lockPoint{}, m_shift{}, m_shiftVelocity{};
};

class HandOnWall {
public:
    struct Settings {
        float reach = 0.75f;        ///< max distance from the shoulder to the wall
        float minDistance = 0.18f;  ///< closer than this the arm would fold: no touch
        float forward = 0.25f;      ///< hand placed this far ahead of the shoulder
        float fadeSeconds = 0.35f;
    };
    Settings settings;
    float scale = 1.0f; ///< body size (BodyMetrics::scale): distances in settings are for an adult
    /// `facing`: the character's forward direction; `moving` lets the hand trail along the wall (idle: no touch).
    void Update(PoseEditor& pose, const HumanoidRig& rig, const IAnimationProbe& probe, Vec3 facing, Vec3 up, bool moving, float dt);
    float Weight(int side) const { return m_weight[std::size_t(side)]; }

private:
    std::array<float, 2> m_weight{0, 0};
    std::array<Vec3, 2> m_target{};
};

/// A hand to a game-given point (door handle, switch, railing). The point may move (a door swinging open).
class Reach {
public:
    struct Goal { Vec3 point; Vec3 normal{0, 0, 1}; bool active = false; };
    std::array<Goal, 2> goal{};       ///< [0] left hand, [1] right hand
    float fadeSeconds = 0.4f;
    void Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 up, float dt);
    float Weight(int side) const { return m_weight[std::size_t(side)]; }

private:
    std::array<float, 2> m_weight{0, 0};
};

class Sit {
public:
    enum class Hands : std::uint8_t { Knees, Lap, Armrests, Free };
    enum class Cross : std::uint8_t { None, LeftOverRight, RightOverLeft };
    struct Seat {
        Vec3 point;                 ///< top of the seat where the hips go
        Vec3 forward{0, 0, -1};     ///< which way the person faces
        Vec3 floor;                 ///< a point on the floor in front (feet height)
        std::array<Vec3, 2> armrest{}; ///< for Hands::Armrests
    };
    Seat seat{};
    float scale = 1.0f; ///< body size (BodyMetrics::scale; ProceduralRig sets it)
    Hands hands = Hands::Knees;
    Cross cross = Cross::None;
    bool seated = false;            ///< set true to sit down, false to stand up (blended over transitionSeconds)
    float transitionSeconds = 0.9f;
    void Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 up, float dt);
    float Weight() const { return m_weight; }

private:
    float m_weight = 0, m_cross = 0;
};

/// Head and eye gaze with human timing. Gaze::Update also produces eyelid / look shapes (ARKit names, see
/// core/vr/IVrSystem.hpp FaceShapeName) in `face` for avatars that animate the face with morph targets.
class Gaze {
public:
    struct Settings {
        float eyeRangeYaw = 0.6f, eyeRangeUp = 0.45f, eyeRangeDown = 0.55f; ///< radians the eyes turn in the head
        float headRecruitAngle = 0.26f;  ///< ~15 deg: larger gaze shifts turn the head too
        float headTimeConstant = 0.18f;  ///< seconds (head follows smoothly, eyes recentre)
        float headYawLimit = 1.2f, headPitchLimit = 0.6f;
        float neckShare = 0.4f;          ///< of the head turn done by the neck
        float pursuitSpeed = 0.5f;       ///< rad/s: slower targets are followed smoothly, faster with saccades
        float blinksPerMinute = 17.0f;
        float microsaccadeRate = 1.5f;   ///< per second during fixation
    };
    Settings settings;
    std::optional<Vec3> target;      ///< world point to look at; none = look ahead with idle glances
    void Update(PoseEditor& pose, const HumanoidRig& rig, Vec3 forward, Vec3 up, float dt);

    /// 0 open .. 1 closed (both eyes blink together).
    float Blink() const { return m_blink; }
    /// Eye direction in head space (yaw, pitch), for rigs that drive eyes with shapes instead of bones.
    float EyeYaw() const { return m_eyeYaw; }
    float EyePitch() const { return m_eyePitch; }
    float HeadYaw() const { return m_headYaw; }
    bool InSaccade() const { return m_saccadeTime < m_saccadeDuration; }
    /// Saccade duration for an amplitude (main sequence: ~2.2 ms per degree + 21 ms; Bahill et al. 1975, Baloh 1975).
    static float SaccadeSeconds(float amplitudeRadians);
    /// ARKit-named face weights: eyeBlink*, eyeLookUp/Down/In/Out* (lids follow the eyes).
    struct FaceWeights { float blink = 0, lookUp = 0, lookDown = 0, lookLeft = 0, lookRight = 0; };
    FaceWeights Face() const;

private:
    float Random01();
    void StartSaccade(float yaw, float pitch);
    float m_eyeYaw = 0, m_eyePitch = 0;           // gaze in head space (where the eyes point)
    float m_fromYaw = 0, m_fromPitch = 0, m_toYaw = 0, m_toPitch = 0;
    float m_saccadeTime = 1, m_saccadeDuration = 0;
    float m_headYaw = 0, m_headPitch = 0;         // head turn relative to the body
    float m_headYawVel = 0, m_headPitchVel = 0, m_headGoalYaw = 0, m_headGoalPitch = 0, m_headLatency = 0;
    bool m_headRecruited = false;
    float m_blink = 0, m_blinkTime = -1, m_nextBlink = 3.0f;
    float m_nextMicro = 0.6f, m_idleNext = 2.0f;
    Vec3 m_idleTarget{};
    bool m_hasIdle = false;
    Vec3 m_lastTarget{};
    bool m_hadTarget = false;
    std::uint32_t m_seed = 0x9e3779b9u;
};

/// Going through a door by hand, on top of Reach and Gaze: look at the handle while approaching, reach for it when in
/// range, keep the hand on it while the door swings (the game opens the door: set door.angle each frame), let go when
/// it is open or the character has passed. Works for push and pull doors (the side is taken from where the character is).
class DoorInteraction {
public:
    enum class Phase : std::uint8_t { Idle, Looking, Reaching, Holding, Released };
    struct Door {
        Vec3 hinge;                 ///< bottom of the hinge edge
        Vec3 along{1, 0, 0};        ///< closed door: from the hinge towards the handle edge (horizontal)
        float width = 0.9f, handleHeight = 1.0f;
        float angle = 0;            ///< radians the door has swung (about up; the game animates it)
        float openAngle = 1.1f;     ///< open enough to let go
    };
    Door door{};
    bool active = false;            ///< the character means to go through
    float lookDistance = 2.5f, reachDistance = 0.95f;
    float scale = 1.0f; ///< body size (BodyMetrics::scale): reachDistance is for an adult
    /// Updates `rig.reach` / `rig.gaze` from the character's position (feet, world) and facing.
    void Update(class ProceduralRig& rig, Vec3 characterPosition, Vec3 forward, Vec3 up = {0, 1, 0});
    Vec3 Handle(Vec3 up = {0, 1, 0}) const;
    Phase phase = Phase::Idle;
    int hand = 1;                   ///< the hand used (0 left, 1 right): the one on the handle's side

private:
    float m_side = 0;               ///< which side of the door the character started on
};

class Breathing {
public:
    float rate = 0.25f;      ///< breaths per second at rest (15 / min)
    float depth = 1.0f;      ///< 0..2
    float exertion = 0.0f;   ///< 0..1 (after running: faster, deeper)
    void Update(PoseEditor& pose, const HumanoidRig& rig, float dt);

private:
    float m_phase = 0;
};

/// The default set in one place: call Update after the animation graph each frame.
/// The character's own proportions, measured from its rest pose in world units (scaled models included), so the
/// procedural set fits a child, an adult or a chibi avatar alike. `scale` = hip height / 0.95 m (an adult's): the
/// fixed distances in the solvers (hip lift on a seat, hand offsets, step limits) are multiplied by it.
struct BodyMetrics {
    float hipHeight = 0.95f, thigh = 0.45f, shin = 0.45f, ankle = 0.08f, upperArm = 0.3f, forearm = 0.27f, shoulderWidth = 0.38f;
    float scale = 1.0f;
    float KneeHeight() const { return shin + ankle; } ///< a chair this high fits: thighs level, shins upright
    static BodyMetrics Measure(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up = {0, 1, 0});
};

/// A behaviour plugged into ProceduralRig::Update without ProceduralRig knowing it (Social.hpp's lean, bump, hug):
/// BeforeFeet layers may move the hips (foot placement then keeps the feet where they stand), AfterFeet layers work
/// on the upper body after the feet and wall hands, before reach and gaze.
class IPoseLayer {
public:
    enum class Stage : std::uint8_t { BeforeFeet, AfterFeet };
    struct Context {
        const IAnimationProbe* probe = nullptr;
        Vec3 forward{0, 0, 1}, up{0, 1, 0};
        bool moving = false;
        float dt = 0;
        float standing = 1;          ///< 1 - Sit::Weight()
        const BodyMetrics* body = nullptr;
    };
    virtual ~IPoseLayer() = default;
    virtual Stage When() const = 0;
    virtual void Apply(PoseEditor& pose, const HumanoidRig& rig, const Context& context) = 0;
};

class ProceduralRig {
public:
    explicit ProceduralRig(const Skeleton& skeleton) : rig(HumanoidRig::Detect(skeleton)) {}
    HumanoidRig rig;
    FootPlacement feet;
    HandOnWall wallHands;
    Reach reach;
    Sit sit;
    Gaze gaze;
    Breathing breathing;
    DoorInteraction door;
    bool feetOn = true, wallHandsOn = true, reachOn = true, sitOn = true, gazeOn = true, breathingOn = true;
    /// Extra behaviours, run in this order within their stage (not owned: the caller keeps them alive).
    std::vector<IPoseLayer*> layers;
    /// Measured on the first Update (before any solver moves the pose); call Remeasure() after changing the model.
    BodyMetrics body;
    void Remeasure() { m_measured = false; }
    /// `world`: where the model is; `forward`: the character's facing; `moving`: walking (hands may trail walls).
    void Update(gltf::Model& model, const Mat4& world, const IAnimationProbe* probe, Vec3 forward, bool moving, float dt, Vec3 up = {0, 1, 0});

private:
    bool m_measured = false;
};

} // namespace macro::anim
