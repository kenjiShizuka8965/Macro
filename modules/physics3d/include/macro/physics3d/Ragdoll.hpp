#pragma once
// Ragdolls over IPhysicsWorld3D (any backend with joints): one capsule body per bone, ball joints (cone-limited) at
// hips, spine, neck, shoulders and hips, hinges at elbows and knees. Built from a skeleton and the pose it is in at
// that moment (with the velocity it had), so a running character falls on from where it was.
//
//   RagdollDesc desc = RagdollDesc::Humanoid(skeleton);   // finds Hips / Spine / LeftArm ... (Mixamo, UE, Blender names)
//   Ragdoll doll;
//   doll.Create(physics, skeleton, desc, modelSpace, modelToWorld, velocity);
//   ... each frame: doll.ReadPose(skeleton, modelToWorld, pose); ApplyToModel(pose, model)
//
// Hit reactions: ApplyImpulse on a bone, and Drive() pulls the bodies towards an animated pose with a strength
// (1 = follow the animation, 0 = limp): an "active ragdoll" that staggers and recovers. Velocity-based, so it needs
// no motors on ball joints and behaves the same on every backend.
#include <span>
#include <vector>

#include "macro/core/anim/Pose.hpp"
#include "macro/physics3d/IPhysicsWorld3D.hpp"

namespace macro {

struct RagdollBone {
    int joint = -1;          ///< skeleton node the body starts at
    int child = -1;          ///< node it ends at (-1: `length` along the parent bone's direction)
    float length = 0.0f;     ///< m, when child < 0
    float radius = 0.08f;    ///< m
    float massShare = 0.1f;  ///< of RagdollDesc::mass (normalised over the bones)
    bool hinge = false;      ///< elbow / knee: one axis (the model's sideways X), else a ball joint
    float limit = 0.8f;      ///< ball: swing cone (radians); hinge: bend range (radians)
    float hingeSign = 1.0f;  ///< which way a hinge bends (+ knees, - elbows, for a model facing +Z)
};

struct RagdollDesc {
    std::vector<RagdollBone> bones; ///< parents before children
    float mass = 70.0f;             ///< kg in total
    float friction = 0.7f;
    int collisionGroup = -7;        ///< negative: the doll's own bodies never collide with each other
    /// A humanoid from common bone names; bones it cannot find are left out (empty `bones`: no humanoid found).
    static RagdollDesc Humanoid(const anim::Skeleton& skeleton);
};

/// A T-posed humanoid skeleton with Mixamo bone names, feet at 0 (tests, demos, a stand-in before a model loads).
anim::Skeleton DummyHumanoidSkeleton(float height = 1.75f);

class Ragdoll {
public:
    ~Ragdoll() { Destroy(); }
    /// modelSpace: the pose's model-space matrices (anim::ModelSpace); velocity: the character's when it fell.
    bool Create(IPhysicsWorld3D& physics, const anim::Skeleton& skeleton, const RagdollDesc& desc, const std::vector<Mat4>& modelSpace,
                const Mat4& modelToWorld, Vec3 velocity = {}, Entity owner = {});
    void Destroy();
    bool Active() const { return m_physics != nullptr; }

    /// Writes the simulated bones into `pose` (local transforms); the others keep theirs and ride along.
    void ReadPose(const anim::Skeleton& skeleton, const Mat4& modelToWorld, anim::Pose& pose) const;
    /// Pulls every body towards where the animation has its bone: strength 0..1 of the gap closed per second-ish.
    void Drive(const std::vector<Mat4>& targetModelSpace, const Mat4& modelToWorld, float strength, float dt);
    /// An impulse (N s) on the body of `joint` (or its nearest simulated ancestor).
    void ApplyImpulse(int joint, Vec3 impulse);

    BodyId Body(int joint) const;   ///< the body of a skeleton node (invalid if not simulated)
    Vec3 RootPosition() const;      ///< the first bone's joint (the hips), world
    std::size_t BodyCount() const { return m_parts.size(); }

    struct Part {
        int joint = -1;
        BodyId body{};
        Vec3 jointLocal{};          ///< the skeleton joint in the body's frame
        Quat rotationOffset{};
        Vec3 capsuleA{}, capsuleB{}; ///< the capsule's centres in the body's frame (drawing)
        float radius = 0.0f;
    };
    std::span<const Part> Parts() const { return m_parts; }

private:
    IPhysicsWorld3D* m_physics = nullptr;
    std::vector<Part> m_parts;
    std::vector<JointId> m_joints;
    std::vector<int> m_partOf;      ///< skeleton node -> part index (-1)
};

} // namespace macro
