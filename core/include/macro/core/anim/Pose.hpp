#pragma once
// Skeletal animation basics: a Skeleton (a model's node hierarchy), a Pose (one local transform per node), sampling a
// glTF clip into a pose, blending poses (with bone masks), additive poses, and writing a pose back to the model.
// Everything an animation graph (AnimGraph.hpp) and the procedural layer (Procedural.hpp) build on. Plain core code.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Gltf.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::anim {

struct BoneTransform {
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};

/// The node hierarchy of a model: parents, the rest pose and names (bones are the model's nodes, so non-joint nodes
/// such as a mesh's parent animate too).
struct Skeleton {
    std::vector<int> parents;           ///< -1 = root
    std::vector<std::string> names;
    std::vector<BoneTransform> rest;    ///< the model's nodes as loaded
    std::vector<int> order;             ///< parents before children (for world matrices)

    static Skeleton FromModel(const gltf::Model& model);
    int Find(std::string_view name) const; ///< exact name, else case-insensitive substring; -1 when absent
    std::size_t Count() const { return parents.size(); }
};

using Pose = std::vector<BoneTransform>;

/// Per-bone weights 0..1 (layers that only drive part of the body: upper body aiming while the legs run).
struct BoneMask {
    std::vector<float> weights;
    /// `bone` and everything below it at `weight`, the rest 0.
    static BoneMask Subtree(const Skeleton& skeleton, int bone, float weight = 1.0f);
    float At(std::size_t i) const { return i < weights.size() ? weights[i] : 1.0f; }
};

/// The rest pose.
inline Pose RestPose(const Skeleton& s) { return s.rest; }
/// Clip `animation` at `time` seconds over `out` (bones the clip does not animate keep their values).
void SampleClip(const gltf::Animation& animation, float time, bool loop, Pose& out);
/// out = a..b by `t` (0 = a, 1 = b), per bone scaled by the mask when given. Rotations: shortest-path nlerp.
void Blend(const Pose& a, const Pose& b, float t, Pose& out, const BoneMask* mask = nullptr);
/// base += (additive - reference) * weight: a clip made as a difference (breathing, recoil, leaning) on any base.
void ApplyAdditive(Pose& base, const Pose& additive, const Pose& reference, float weight, const BoneMask* mask = nullptr);
/// Writes the pose into the model's nodes and updates their world matrices.
void ApplyToModel(const Pose& pose, gltf::Model& model);
/// Normalized time (0-1) at which bone `foot` is lowest along `up` in a looping clip: its ground contact. Used to
/// line up locomotion cycles (ClipNode::SetPhaseOffset).
float FootContactPhase(const gltf::Animation& clip, const Skeleton& skeleton, int foot, Vec3 up = {0, 1, 0});
/// Model-space matrices of a pose (no model needed): parents before children via skeleton.order.
void ModelSpace(const Skeleton& skeleton, const Pose& pose, std::vector<Mat4>& out);

/// Rotation turning direction `from` into `to` (both non-zero; shortest arc).
Quat FromTo(Vec3 from, Vec3 to);

} // namespace macro::anim
