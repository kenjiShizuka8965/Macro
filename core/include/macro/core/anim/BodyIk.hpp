#pragma once
// Full-body IK for an avatar driven by a headset and two controllers: relaxed (the way people stand) but exact where
// the user is tracked. Runs on a posed glTF model through PoseEditor, after the animation graph (or on the rest pose).
//
//   hips    follow the head's yaw only past a dead zone, catching up slowly: looking around does not twist the hips
//   spine   the head's rotation is shared over spine / chest / neck / head, so no single joint bends sharply
//   legs    feet stay planted and step when the hips have moved too far from them; crouching bends the knees
//   arms    two-bone IK, elbows towards a comfort pole (down and out, rising as the hand rises); the shoulder lifts and
//           reaches forward on long reaches; reach is softened over its last few percent (no pop at full extension);
//           the hand's twist is shared with the forearm (no candy-wrapped wrists); the pole is smoothed (no flips)
//   lost    a controller that loses tracking (inside-out cameras cannot see behind the back or at the hip) keeps
//           moving with its last velocity for a moment, then holds where it went if that was behind the back or at
//           the hip (backpack, holster), else hangs at the side; it blends back when tracking returns
//   collide hand targets are pushed out of the body (capsules from the rig's proportions) and out of the world
//           (IAnimationProbe) before the IK, so the solve stays consistent
//
// Coordinates: world space (the PoseEditor's), `up` given; the rest pose may face any way (RestFacing finds it).

#include <array>
#include <vector>

#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

struct IkPose {
    Vec3 position{};
    Quat orientation{};
};

/// A capsule around a bone: a and b are offsets from the bone in its world rotation's frame (world units).
struct BodyCapsule {
    int bone = -1;
    Vec3 a, b;
    float radius = 0;
};

class BodyIk {
public:
    enum class HandState : std::uint8_t { Tracked, Predicted, Held, Rest };
    struct Input {
        IkPose head;                       ///< the headset (the point between the eyes, -z forward)
        std::array<IkPose, 2> hands{};     ///< controller grip poses, [0] left
        std::array<bool, 2> tracked{};     ///< false: the controller lost tracking (or is absent)
        float dt = 1.0f / 90.0f;
    };
    struct Settings {
        float hipDeadZone = 0.44f;         ///< radians (25 deg) of head yaw before the hips turn
        float hipTurnRate = 2.5f;          ///< radians per second the hips catch up at
        std::array<float, 3> spineShare{0.2f, 0.3f, 0.3f}; ///< spine, chest, neck (the head takes the rest)
        float reachSoftness = 0.04f;       ///< the last 4% of an arm's reach is eased
        float shoulderLift = 0.26f;        ///< radians the clavicle may lift / protract on long or high reaches
        float poleSmoothing = 12.0f;       ///< 1/s
        Vec3 gripToWrist{0, 0.01f, 0.075f};///< controller grip -> wrist, in the grip's frame (the wrist is behind it)
        float stepDistance = 0.28f;        ///< feet step when the hips are this far (x scale) from their midpoint
        float stepSeconds = 0.25f;
        float predictSeconds = 0.25f;      ///< lost tracking: coast on the last velocity this long
        float settleSeconds = 0.6f;        ///< then blend to the held / resting pose over this long
        float returnSeconds = 0.15f;       ///< tracking back: blend to the controller over this long
        float gripPitch = -0.7f;           ///< radians the hand is tipped about the controller's x from a pure handshake (-40 deg:
                                           ///< runtimes' grip -z runs up the fist, steeper than the forearm)
        float handRadius = 0.045f;         ///< x scale: kept this far out of the body and the world
    };
    Settings settings;

    /// Measures the rig (proportions, rest orientations, capsules) from the model's current pose, which must be its
    /// rest pose (facing any way: RestFacing). Call once after loading.
    void Bind(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up = {0, 1, 0});
    bool Bound() const noexcept { return m_bound; }
    /// One frame. The model should be in its rest (or animated) pose first: everything is relative to it.
    void Update(PoseEditor& pose, const HumanoidRig& rig, const Input& in, const IAnimationProbe* probe = nullptr);

    HandState State(int side) const { return m_hand[std::size_t(side)].state; }
    /// A lost hand that went behind the shoulder: the game may treat it as reaching into a backpack.
    bool BehindBack(int side) const { return m_hand[std::size_t(side)].behind; }
    /// A lost hand that went down to the hip: a holster.
    bool AtHip(int side) const { return m_hand[std::size_t(side)].hip; }
    const std::vector<BodyCapsule>& Capsules() const noexcept { return m_capsules; }
    std::vector<BodyCapsule>& Capsules() noexcept { return m_capsules; } ///< replace with ones fitted to the skin
    const BodyMetrics& Metrics() const noexcept { return m_metrics; }
    /// Where the IK put each hand's target this frame (after prediction and collision), for debugging.
    Vec3 HandTarget(int side) const { return m_hand[std::size_t(side)].target; }
    void Reset() { m_started = false; }
    /// Which way the rig faces in its rest pose (world, horizontal): toes ahead of the feet, else the eyes ahead of the
    /// head, else +z (the glTF convention; VRM 0.x models face -z). Turn the model so this becomes -z before Bind.
    static Vec3 RestFacing(const PoseEditor& pose, const HumanoidRig& rig, Vec3 up = {0, 1, 0});

private:
    struct Hand {
        HandState state = HandState::Rest;
        Vec3 localPos{}, localVel{};      ///< in the chest frame (last tracked)
        Quat localRot{};
        Vec3 output{};                    ///< last frame's target (world): blends start from here
        Quat outputRot{};
        Vec3 target{};
        Vec3 pole{};
        float lostFor = 0, foundFor = 1;
        bool behind = false, hip = false, hadPose = false;
    };
    void SolveArm(PoseEditor& pose, const HumanoidRig& rig, int side, Vec3 target, Quat rotation, Vec3 up, Vec3 forward, float dt);
    Vec3 Collide(const PoseEditor& pose, Vec3 from, Vec3 target, const IAnimationProbe* probe) const;

    BodyMetrics m_metrics;
    std::vector<BodyCapsule> m_capsules;
    Quat m_headRest, m_chestRestInv;      ///< rest world rotations (model facing -z)
    std::array<Quat, 2> m_handRest{}, m_footRest{}; ///< rest world rotations (model facing -z)
    std::array<Quat, 2> m_gripRest{};     ///< a controller held in each rest hand like a handshake: -z along the forearm, +y the thumb side
    std::array<float, 2> m_footSide{}, m_ankle{};   ///< rest: sideways offset from the hips, ankle height
    Vec3 m_eyeOffset{0, 0.07f, -0.09f};   ///< head bone -> between the eyes, head-local (rest)
    float m_restHeadHeight = 1.6f;        ///< above the feet
    float m_yaw = 0;                      ///< the hips' yaw (radians, 0 = facing -z)
    std::array<Vec3, 2> m_feet{}, m_footFrom{}, m_footTo{};
    std::array<float, 2> m_footT{1, 1};
    std::array<Hand, 2> m_hand{};
    Vec3 m_up{0, 1, 0};
    bool m_bound = false, m_started = false, m_turning = false;
};

} // namespace macro::anim
