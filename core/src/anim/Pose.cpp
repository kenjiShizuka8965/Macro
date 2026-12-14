#include "macro/core/anim/Pose.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace macro::anim {

Skeleton Skeleton::FromModel(const gltf::Model& model) {
    Skeleton s;
    const std::size_t n = model.nodes.size();
    s.parents.resize(n), s.names.resize(n), s.rest.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const gltf::Node& node = model.nodes[i];
        s.parents[i] = node.parent, s.names[i] = node.name;
        s.rest[i] = {node.translation, node.rotation, node.scale};
    }
    // Parents first: depth-first from the roots (glTF does not order nodes).
    std::vector<int> stack;
    for (std::size_t i = 0; i < n; ++i) {
        if (s.parents[i] < 0) { stack.push_back(int(i)); }
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        s.order.push_back(i);
        for (int c : model.nodes[std::size_t(i)].children) { stack.push_back(c); }
    }
    return s;
}

int Skeleton::Find(std::string_view name) const {
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (names[i] == name) { return int(i); }
    }
    auto lower = [](std::string_view v) { std::string o(v); for (char& c : o) { c = char(std::tolower(static_cast<unsigned char>(c))); } return o; };
    const std::string want = lower(name);
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (lower(names[i]).find(want) != std::string::npos) { return int(i); }
    }
    return -1;
}

BoneMask BoneMask::Subtree(const Skeleton& skeleton, int bone, float weight) {
    BoneMask m;
    m.weights.assign(skeleton.Count(), 0.0f);
    for (std::size_t i = 0; i < skeleton.Count(); ++i) {
        for (int p = int(i); p >= 0; p = skeleton.parents[std::size_t(p)]) {
            if (p == bone) { m.weights[i] = weight; break; }
        }
    }
    return m;
}

void SampleClip(const gltf::Animation& animation, float time, bool loop, Pose& out) {
    // Reuse the glTF sampler (all interpolation modes) on a scratch model of bare nodes.
    static thread_local gltf::Model scratch;
    scratch.nodes.resize(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        scratch.nodes[i].translation = out[i].translation, scratch.nodes[i].rotation = out[i].rotation, scratch.nodes[i].scale = out[i].scale;
    }
    gltf::Animate(scratch, animation, time, loop);
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = {scratch.nodes[i].translation, scratch.nodes[i].rotation, scratch.nodes[i].scale};
    }
}

namespace {

Quat Nlerp(Quat a, Quat b, float t) {
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0) { b = {-b.x, -b.y, -b.z, -b.w}; } // shortest path
    return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t}.Normalized();
}

} // namespace

void Blend(const Pose& a, const Pose& b, float t, Pose& out, const BoneMask* mask) {
    out.resize(a.size());
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        const float w = std::clamp(t * (mask ? mask->At(i) : 1.0f), 0.0f, 1.0f);
        out[i].translation = a[i].translation + (b[i].translation - a[i].translation) * w;
        out[i].rotation = Nlerp(a[i].rotation, b[i].rotation, w);
        out[i].scale = a[i].scale + (b[i].scale - a[i].scale) * w;
    }
}

void ApplyAdditive(Pose& base, const Pose& additive, const Pose& reference, float weight, const BoneMask* mask) {
    for (std::size_t i = 0; i < base.size() && i < additive.size() && i < reference.size(); ++i) {
        const float w = weight * (mask ? mask->At(i) : 1.0f);
        if (w <= 0) { continue; }
        const Quat delta = additive[i].rotation * reference[i].rotation.Conjugate();
        base[i].rotation = (Nlerp(Quat{}, delta, w) * base[i].rotation).Normalized();
        base[i].translation += (additive[i].translation - reference[i].translation) * w;
    }
}

void ApplyToModel(const Pose& pose, gltf::Model& model) {
    for (std::size_t i = 0; i < pose.size() && i < model.nodes.size(); ++i) {
        model.nodes[i].translation = pose[i].translation, model.nodes[i].rotation = pose[i].rotation, model.nodes[i].scale = pose[i].scale;
    }
    gltf::UpdateWorld(model);
}

float FootContactPhase(const gltf::Animation& clip, const Skeleton& skeleton, int foot, Vec3 up) {
    if (foot < 0 || clip.duration <= 0) { return 0.0f; }
    constexpr int kSamples = 64;
    Pose pose;
    std::vector<Mat4> world;
    float best = 1e30f, at = 0.0f;
    for (int i = 0; i < kSamples; ++i) {
        const float t = float(i) / kSamples;
        pose = skeleton.rest;
        SampleClip(clip, t * clip.duration, true, pose);
        ModelSpace(skeleton, pose, world);
        const float h = Dot(world[std::size_t(foot)].TransformPoint({0, 0, 0}), up);
        if (h < best) { best = h, at = t; }
    }
    return at;
}

void ModelSpace(const Skeleton& skeleton, const Pose& pose, std::vector<Mat4>& out) {
    out.assign(pose.size(), Mat4::Identity());
    for (int i : skeleton.order) {
        const BoneTransform& b = pose[std::size_t(i)];
        const Mat4 local = Mat4::Trs(b.translation, b.rotation, b.scale);
        const int p = skeleton.parents[std::size_t(i)];
        out[std::size_t(i)] = p >= 0 ? out[std::size_t(p)] * local : local;
    }
}

Quat FromTo(Vec3 from, Vec3 to) {
    const Vec3 a = from.Normalized(), b = to.Normalized();
    const float d = Dot(a, b);
    if (d > 0.999999f) { return Quat{}; }
    if (d < -0.999999f) { // opposite: any perpendicular axis
        Vec3 axis = Cross(Vec3{1, 0, 0}, a);
        if (axis.Length() < 1e-4f) { axis = Cross(Vec3{0, 1, 0}, a); }
        return Quat::AxisAngle(axis.Normalized(), 3.14159265f);
    }
    const Vec3 c = Cross(a, b);
    return Quat{c.x, c.y, c.z, 1.0f + d}.Normalized();
}

} // namespace macro::anim
