#pragma once
// Secondary motion for glTF characters: skirts, hair, sleeves, ribbons, tails, ears - the bone chains anime-style
// rigs (VRoid / VRM-like, RaddollV3) use instead of cloth meshes. Each chain bone's tip is a particle (Verlet:
// inertia, drag, gravity, a spring back to the animated pose), kept at bone length and pushed out of collision
// capsules (legs, hips, body); the bones are then turned to point at their tips. Cheap: a few hundred bones per
// character, no meshes touched - skinning does the rest.
//
//     SpringBones springs;
//     springs.Setup(model.data);                 // chains by name pattern, colliders from the leg / spine bones
//     ... each fixed step, after gltf::Animate + gltf::UpdateWorld:
//     springs.Update(model.data, dt, characterWorld);
#include <string>
#include <vector>

#include "macro/core/Gltf.hpp"

namespace macro {

struct SpringBoneSettings {
    float stiffness = 0.35f;  ///< pull back to the animated pose (0 = hangs freely, 1 = rigid)
    float drag = 0.25f;       ///< velocity lost per step (0..1)
    float gravity = 4.0f;     ///< m/s^2 down (less than 9.81: fabric and hair are stiff)
    float radius = 0.02f;     ///< of each bone tip, metres (collisions)
};

class SpringBones {
public:
    /// Chains: bones whose name contains one of `patterns` (case-insensitive); the first such bone below a
    /// non-matching parent starts a chain. Colliders: capsules on bones whose names suggest legs / hips / spine
    /// (UpperLeg, LowerLeg, Thigh, Knee, Hips, Spine, Chest, Arm), radius from the bone length.
    void Setup(const gltf::Model& model, std::vector<std::string> patterns = {"skirt", "hair", "sleeve", "ribbon", "tail", "ear", "apron", "chest_chain", "cape", "coat"},
               const SpringBoneSettings& settings = {});
    /// After the model's pose and world matrices are up to date. `world` places the model (for gravity and inertia in
    /// world space). Updates the chain bones' rotations and every world matrix.
    void Update(gltf::Model& model, float dt, const Mat4& world = Mat4::Identity());
    void Reset() { m_started = false; } ///< after a teleport: the tips jump to the pose instead of swinging
    std::size_t BoneCount() const { return m_bones.size(); }
    std::size_t ColliderCount() const { return m_colliders.size(); }
    SpringBoneSettings settings;

private:
    std::vector<Quat> m_rotWorld;   // scratch reused every Update (no per-frame allocation)
    std::vector<char> m_knownWorld;
    struct Bone { int node, child; float length; Vec3 tip, previous, previousAnimated; };
    struct Collider { int node, child; float radius; };
    std::vector<Bone> m_bones;          ///< parents before children
    std::vector<Collider> m_colliders;
    bool m_started = false;
};

} // namespace macro
