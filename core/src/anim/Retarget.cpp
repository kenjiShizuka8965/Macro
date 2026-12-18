#include "macro/core/anim/Retarget.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

#include "macro/core/vr/IVrSystem.hpp" // TwoBoneMiddle

namespace macro::anim {

namespace {

Quat RotationOf(const Mat4& m) {
    Vec3 c0{m.m[0][0], m.m[0][1], m.m[0][2]}, c1{m.m[1][0], m.m[1][1], m.m[1][2]}, c2{m.m[2][0], m.m[2][1], m.m[2][2]};
    c0 = c0.Normalized(), c1 = c1.Normalized(), c2 = c2.Normalized();
    const float tr = c0.x + c1.y + c2.z;
    Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q = {(c1.z - c2.y) / s, (c2.x - c0.z) / s, (c0.y - c1.x) / s, 0.25f * s};
    } else if (c0.x > c1.y && c0.x > c2.z) {
        const float s = std::sqrt(1.0f + c0.x - c1.y - c2.z) * 2;
        q = {0.25f * s, (c1.x + c0.y) / s, (c2.x + c0.z) / s, (c1.z - c2.y) / s};
    } else if (c1.y > c2.z) {
        const float s = std::sqrt(1.0f + c1.y - c0.x - c2.z) * 2;
        q = {(c1.x + c0.y) / s, 0.25f * s, (c2.y + c1.z) / s, (c2.x - c0.z) / s};
    } else {
        const float s = std::sqrt(1.0f + c2.z - c0.x - c1.y) * 2;
        q = {(c2.x + c0.z) / s, (c2.y + c1.z) / s, 0.25f * s, (c0.y - c1.x) / s};
    }
    return q.Normalized();
}
Vec3 PositionOf(const Mat4& m) { return {m.m[3][0], m.m[3][1], m.m[3][2]}; }

/// A bone name without rig prefixes and separators, lower case: "mixamorig:LeftHandIndex1" -> "lefthandindex1".
std::string Canonical(std::string_view name) {
    if (const auto colon = name.rfind(':'); colon != std::string_view::npos) { name = name.substr(colon + 1); }
    std::string out;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) { out += char(std::tolower(static_cast<unsigned char>(c))); }
    }
    for (const char* prefix : {"mixamorig", "bip01", "bip001", "jbipc", "jbipl", "jbipr", "def", "orgbone"}) {
        const std::string p(prefix);
        if (out.size() > p.size() && out.compare(0, p.size(), p) == 0) { out = out.substr(p.size()); }
    }
    return out;
}

} // namespace

bool Retargeter::Bind(const Skeleton& source, const Skeleton& target) {
    m_source = &source, m_target = &target;
    m_srcRig = HumanoidRig::Detect(source), m_dstRig = HumanoidRig::Detect(target);
    m_map.assign(target.Count(), -1);
    if (m_srcRig.hips < 0 || m_dstRig.hips < 0) { return false; }
    auto pair = [&](int d, int s) { if (d >= 0 && s >= 0) { m_map[std::size_t(d)] = s; } };
    const HumanoidRig &a = m_srcRig, &b = m_dstRig;
    pair(b.hips, a.hips), pair(b.spine, a.spine), pair(b.chest, a.chest), pair(b.neck, a.neck), pair(b.head, a.head);
    for (std::size_t i = 0; i < 2; ++i) {
        pair(b.eye[i], a.eye[i]), pair(b.upperLeg[i], a.upperLeg[i]), pair(b.lowerLeg[i], a.lowerLeg[i]), pair(b.foot[i], a.foot[i]);
        pair(b.toes[i], a.toes[i]), pair(b.shoulder[i], a.shoulder[i]), pair(b.upperArm[i], a.upperArm[i]);
        pair(b.lowerArm[i], a.lowerArm[i]), pair(b.hand[i], a.hand[i]);
    }
    std::vector<std::string> srcNames(source.Count());
    for (std::size_t i = 0; i < source.Count(); ++i) { srcNames[i] = Canonical(source.names[i]); }
    for (std::size_t d = 0; d < target.Count(); ++d) { // the rest by name (fingers and extras)
        if (m_map[d] >= 0) { continue; }
        const std::string n = Canonical(target.names[d]);
        if (n.empty()) { continue; }
        for (std::size_t s = 0; s < source.Count(); ++s) {
            if (srcNames[s] == n) { m_map[d] = int(s); break; }
        }
    }
    ModelSpace(source, source.rest, m_srcMats), ModelSpace(target, target.rest, m_dstMats);
    m_srcRest.resize(source.Count()), m_dstRest.resize(target.Count());
    for (std::size_t i = 0; i < source.Count(); ++i) { m_srcRest[i] = RotationOf(m_srcMats[i]); }
    for (std::size_t i = 0; i < target.Count(); ++i) { m_dstRest[i] = RotationOf(m_dstMats[i]); }
    m_srcHipsRest = PositionOf(m_srcMats[std::size_t(a.hips)]), m_dstHipsRest = PositionOf(m_dstMats[std::size_t(b.hips)]);
    const Vec3 up = settings.up;
    // hip heights above the feet (the lowest ankle), for the step scale
    auto hipHeight = [&](const std::vector<Mat4>& mats, const HumanoidRig& r, Vec3 hips) {
        if (!r.HasLegs()) { return Dot(hips, up); }
        const float ankle = std::min(Dot(PositionOf(mats[std::size_t(r.foot[0])]), up), Dot(PositionOf(mats[std::size_t(r.foot[1])]), up));
        return Dot(hips, up) - std::min(ankle, 0.0f); // feet below the model's origin: measure from them
    };
    const float hs = hipHeight(m_srcMats, a, m_srcHipsRest), hd = hipHeight(m_dstMats, b, m_dstHipsRest);
    m_scale = hs > 1e-4f ? hd / hs : 1.0f;
    if (a.HasLegs()) {
        for (std::size_t i = 0; i < 2; ++i) { m_srcAnkle[i] = Dot(PositionOf(m_srcMats[std::size_t(a.foot[i])]), up); }
    }
    m_foot = {};
    return true;
}

void Retargeter::Apply(const Pose& source, Pose& target, float dt) {
    if (!m_source || !m_target || m_srcRig.hips < 0 || source.size() != m_source->Count()) { return; }
    const Skeleton& dst = *m_target;
    target = dst.rest;
    ModelSpace(*m_source, source, m_srcMats);
    // rotations: the source's change from its rest, on the target's rest (model space), parents first
    std::vector<Quat>& posed = m_posed;
    posed.resize(dst.Count());
    for (int d : dst.order) {
        const std::size_t i = std::size_t(d);
        const int p = dst.parents[i];
        const Quat parent = p >= 0 ? posed[std::size_t(p)] : Quat{};
        if (const int s = m_map[i]; s >= 0) {
            posed[i] = (RotationOf(m_srcMats[std::size_t(s)]) * m_srcRest[std::size_t(s)].Conjugate() * m_dstRest[i]).Normalized();
            target[i].rotation = (parent.Conjugate() * posed[i]).Normalized();
        } else { // unmatched (an armature node, a prop): its own rest, carried by its parent
            posed[i] = (parent * target[i].rotation).Normalized();
        }
    }
    // the hips: the source's offset from its rest, scaled, in the target's model space
    ModelSpace(dst, target, m_dstMats);
    const std::size_t hips = std::size_t(m_dstRig.hips);
    const Vec3 srcHips = PositionOf(m_srcMats[std::size_t(m_srcRig.hips)]);
    const Vec3 want = m_dstHipsRest + (srcHips - m_srcHipsRest) * m_scale;
    const int hp = dst.parents[hips];
    const Mat4 parentWorld = hp >= 0 ? m_dstMats[std::size_t(hp)] : Mat4::Identity();
    const Vec4 local = parentWorld.Inverse() * Vec4{want.x, want.y, want.z, 1.0f};
    target[hips].translation = {local.x, local.y, local.z};
    if (!settings.fixFeet || !m_srcRig.HasLegs() || !m_dstRig.HasLegs()) { return; }
    // feet: lock planted feet where they landed and solve the legs to them
    ModelSpace(dst, target, m_dstMats);
    const Vec3 up = settings.up;
    for (std::size_t f = 0; f < 2; ++f) {
        Foot& foot = m_foot[f];
        const Vec3 s = PositionOf(m_srcMats[std::size_t(m_srcRig.foot[f])]);
        Vec3 v = foot.hasLast && dt > 0 ? (s - foot.lastSource) * (1.0f / dt) : Vec3{1e3f, 0, 0};
        v = v - up * Dot(v, up);
        foot.lastSource = s, foot.hasLast = dt > 0 || foot.hasLast;
        const bool planted = Dot(s, up) - m_srcAnkle[f] < settings.contactHeight && v.Length() < settings.contactSpeed;
        const Vec3 fk = PositionOf(m_dstMats[std::size_t(m_dstRig.foot[f])]);
        if (planted && !foot.contact) { foot.lock = fk; } // landed: lock where the target's foot is
        foot.contact = planted;
        foot.weight = planted ? 1.0f : std::max(0.0f, foot.weight - (dt > 0 ? dt / std::max(settings.releaseSeconds, 1e-4f) : 1.0f));
        if (foot.weight <= 0) { continue; }
        const Vec3 goal = fk + (foot.lock - fk) * foot.weight;
        // two-bone IK in model space: rotate the upper then the lower leg (world deltas -> local rotations)
        const int upper = m_dstRig.upperLeg[f], lower = m_dstRig.lowerLeg[f], end = m_dstRig.foot[f];
        auto pos = [&](int b) { return PositionOf(m_dstMats[std::size_t(b)]); };
        const Vec3 a = pos(upper), b = pos(lower), c = pos(end);
        const float la = (b - a).Length(), lb = (c - b).Length();
        if (la < 1e-5f || lb < 1e-5f) { continue; }
        const Vec3 pole = b + (b - (a + c) * 0.5f) * 4.0f; // keep the knee bending the way it does now
        const Vec3 mid = TwoBoneMiddle(a, goal, la, lb, pole);
        const Quat footWorld = RotationOf(m_dstMats[std::size_t(end)]);
        auto rotateWorld = [&](int bone, Quat delta) {
            const std::size_t i = std::size_t(bone);
            const int p = dst.parents[i];
            const Quat parent = p >= 0 ? RotationOf(m_dstMats[std::size_t(p)]) : Quat{};
            const Quat w = (delta * RotationOf(m_dstMats[i])).Normalized();
            target[i].rotation = (parent.Conjugate() * w).Normalized();
            ModelSpace(dst, target, m_dstMats);
        };
        rotateWorld(upper, FromTo(b - a, mid - a));
        rotateWorld(lower, FromTo(pos(end) - pos(lower), goal - pos(lower)));
        rotateWorld(end, footWorld * RotationOf(m_dstMats[std::size_t(end)]).Conjugate()); // the foot keeps its orientation
    }
}

} // namespace macro::anim
