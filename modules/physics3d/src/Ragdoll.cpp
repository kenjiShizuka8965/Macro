#include "macro/physics3d/Ragdoll.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace macro {

namespace {
int FindAny(const anim::Skeleton& s, std::initializer_list<const char*> names) {
    for (const char* n : names) { if (const int i = s.Find(n); i >= 0) { return i; } }
    return -1;
}
Vec3 PositionOf(const Mat4& m) { return {m.m[3][0], m.m[3][1], m.m[3][2]}; }
} // namespace

RagdollDesc RagdollDesc::Humanoid(const anim::Skeleton& s) {
    RagdollDesc d;
    const int hips = FindAny(s, {"Hips", "pelvis", "Pelvis"});
    const int spine = FindAny(s, {"Spine", "spine_01", "spine"});
    const int chest = FindAny(s, {"Spine2", "spine_03", "Spine1", "spine_02", "chest", "Chest"});
    const int neck = FindAny(s, {"Neck", "neck_01", "neck"});
    const int head = FindAny(s, {"Head", "head"});
    if (hips < 0 || head < 0) { return d; }
    auto bone = [&](int joint, int child, float radius, float share, bool hinge, float limit, float sign = 1.0f, float length = 0.0f) {
        if (joint < 0 || (child < 0 && length <= 0.0f)) { return; }
        d.bones.push_back({joint, child, length, radius, share, hinge, limit, sign});
    };
    const int torsoEnd = chest >= 0 ? chest : (neck >= 0 ? neck : head);
    bone(hips, spine >= 0 && spine != torsoEnd ? spine : torsoEnd, 0.13f, 0.15f, false, 0.4f);
    if (spine >= 0 && spine != torsoEnd) { bone(spine, torsoEnd, 0.12f, 0.12f, false, 0.4f); }
    if (chest >= 0) { bone(chest, neck >= 0 ? neck : head, 0.14f, 0.16f, false, 0.4f); }
    bone(head, -1, 0.11f, 0.08f, false, 0.7f, 1.0f, 0.24f);
    for (const bool left : {true, false}) {
        const auto side = [&](const char* mixamo, const char* ue, const char* blender, const char* vrm) { // (VRM: VRoid's J_Bip names)
            return FindAny(s, {mixamo, ue, blender, vrm});
        };
        const int upperArm = left ? side("LeftArm", "upperarm_l", "upper_arm.L", "J_Bip_L_UpperArm") : side("RightArm", "upperarm_r", "upper_arm.R", "J_Bip_R_UpperArm");
        const int foreArm = left ? side("LeftForeArm", "lowerarm_l", "forearm.L", "J_Bip_L_LowerArm") : side("RightForeArm", "lowerarm_r", "forearm.R", "J_Bip_R_LowerArm");
        const int hand = left ? side("LeftHand", "hand_l", "hand.L", "J_Bip_L_Hand") : side("RightHand", "hand_r", "hand.R", "J_Bip_R_Hand");
        const int thigh = left ? side("LeftUpLeg", "thigh_l", "thigh.L", "J_Bip_L_UpperLeg") : side("RightUpLeg", "thigh_r", "thigh.R", "J_Bip_R_UpperLeg");
        const int shin = left ? side("LeftLeg", "calf_l", "shin.L", "J_Bip_L_LowerLeg") : side("RightLeg", "calf_r", "shin.R", "J_Bip_R_LowerLeg");
        const int foot = left ? side("LeftFoot", "foot_l", "foot.L", "J_Bip_L_Foot") : side("RightFoot", "foot_r", "foot.R", "J_Bip_R_Foot");
        bone(upperArm, foreArm, 0.05f, 0.03f, false, 1.3f);
        bone(foreArm, hand, 0.045f, 0.02f, true, 2.5f, -1.0f);
        bone(thigh, shin, 0.08f, 0.10f, false, 1.1f);
        bone(shin, foot, 0.06f, 0.05f, true, 2.4f, 1.0f);
    }
    return d;
}

anim::Skeleton DummyHumanoidSkeleton(float height) {
    const float k = height / 1.75f;
    const struct { const char* name; int parent; Vec3 at; } nodes[] = {
        {"Armature", -1, {0, 0, 0}}, {"mixamorig:Hips", 0, {0, 0.95f, 0}}, {"mixamorig:Spine", 1, {0, 0.12f, 0}}, {"mixamorig:Spine2", 2, {0, 0.25f, 0}},
        {"mixamorig:Neck", 3, {0, 0.2f, 0}}, {"mixamorig:Head", 4, {0, 0.08f, 0}},
        {"mixamorig:LeftArm", 3, {0.19f, 0.15f, 0}}, {"mixamorig:LeftForeArm", 6, {0.28f, 0, 0}}, {"mixamorig:LeftHand", 7, {0.25f, 0, 0}},
        {"mixamorig:RightArm", 3, {-0.19f, 0.15f, 0}}, {"mixamorig:RightForeArm", 9, {-0.28f, 0, 0}}, {"mixamorig:RightHand", 10, {-0.25f, 0, 0}},
        {"mixamorig:LeftUpLeg", 1, {0.1f, -0.04f, 0}}, {"mixamorig:LeftLeg", 12, {0, -0.43f, 0}}, {"mixamorig:LeftFoot", 13, {0, -0.42f, 0}},
        {"mixamorig:RightUpLeg", 1, {-0.1f, -0.04f, 0}}, {"mixamorig:RightLeg", 15, {0, -0.43f, 0}}, {"mixamorig:RightFoot", 16, {0, -0.42f, 0}},
    };
    anim::Skeleton s;
    for (const auto& n : nodes) {
        s.order.push_back(int(s.parents.size()));
        s.parents.push_back(n.parent), s.names.push_back(n.name), s.rest.push_back({n.at * k, {}, {1, 1, 1}});
    }
    return s;
}

bool Ragdoll::Create(IPhysicsWorld3D& physics, const anim::Skeleton& skeleton, const RagdollDesc& desc, const std::vector<Mat4>& modelSpace,
                     const Mat4& modelToWorld, Vec3 velocity, Entity owner) {
    Destroy();
    if (desc.bones.empty() || modelSpace.size() < skeleton.Count()) { return false; }
    m_physics = &physics;
    m_partOf.assign(skeleton.Count(), -1);
    float shares = 0.0f;
    for (const RagdollBone& b : desc.bones) { shares += std::max(b.massShare, 1e-3f); }
    const Vec3 side = modelToWorld.TransformDirection({1, 0, 0}).Normalized();
    auto worldOf = [&](int node) { return modelToWorld * modelSpace[std::size_t(node)]; };
    std::vector<Vec3> starts, dirs; // per part: world joint position and bone direction
    for (const RagdollBone& b : desc.bones) {
        if (b.joint < 0 || std::size_t(b.joint) >= skeleton.Count()) { continue; }
        const Mat4 w = worldOf(b.joint);
        const Vec3 p0 = PositionOf(w);
        Vec3 p1;
        if (b.child >= 0 && std::size_t(b.child) < skeleton.Count()) {
            p1 = PositionOf(worldOf(b.child));
        } else { // along the parent part's direction (a head above the neck)
            const Vec3 dir = dirs.empty() ? Vec3{0, 1, 0} : dirs.back();
            p1 = p0 + dir * b.length;
        }
        Vec3 axis = p1 - p0;
        float len = axis.Length();
        if (len < 1e-3f) { axis = {0, 1, 0}, len = 0.05f, p1 = p0 + axis * len; }
        axis = axis * (1.0f / len);
        const Quat rot = RotationOf(w);
        const Vec3 mid = (p0 + p1) * 0.5f;
        BodyDesc3D bd;
        bd.position = mid, bd.rotation = rot, bd.linearVelocity = velocity, bd.entity = owner;
        bd.linearDamping = 0.05f, bd.angularDamping = 0.6f;
        const BodyId body = physics.CreateBody(bd);
        const float radius = std::min(b.radius, len * 0.45f);
        const float half = std::max(len * 0.5f - radius, 0.01f);
        const Vec3 localAxis = rot.Conjugate().Rotate(axis);
        ShapeDesc3D shape;
        shape.kind = ShapeKind3D::Capsule, shape.radius = radius;
        shape.offset = localAxis * -half, shape.capsuleEnd = localAxis * half;
        const float volume = 3.14159265f * radius * radius * (2.0f * half) + 4.18879f * radius * radius * radius;
        shape.density = desc.mass * std::max(b.massShare, 1e-3f) / shares / std::max(volume, 1e-6f);
        shape.friction = desc.friction;
        shape.filter.group = desc.collisionGroup;
        physics.AddShape(body, shape);
        Part part;
        part.joint = b.joint, part.body = body, part.jointLocal = rot.Conjugate().Rotate(p0 - mid);
        part.rotationOffset = Quat{}; // the body takes the joint's rotation
        part.capsuleA = shape.offset, part.capsuleB = shape.capsuleEnd, part.radius = radius;
        // connect to the nearest simulated ancestor
        int parentPart = -1;
        for (int a = skeleton.parents[std::size_t(b.joint)]; a >= 0 && parentPart < 0; a = skeleton.parents[std::size_t(a)]) { parentPart = m_partOf[std::size_t(a)]; }
        if (parentPart >= 0) {
            JointDesc3D j;
            j.a = m_parts[std::size_t(parentPart)].body, j.b = body, j.anchor = p0;
            if (b.hinge) {
                j.kind = JointKind3D::Hinge, j.axis = side, j.enableLimit = true;
                j.lower = b.hingeSign > 0 ? -0.05f : -b.limit, j.upper = b.hingeSign > 0 ? b.limit : 0.05f;
            } else {
                j.kind = JointKind3D::Ball, j.axis = axis, j.coneAngle = b.limit;
            }
            if (const JointId id = physics.CreateJoint(j); id.IsValid()) { m_joints.push_back(id); }
        }
        m_partOf[std::size_t(b.joint)] = int(m_parts.size());
        m_parts.push_back(part);
        starts.push_back(p0), dirs.push_back(axis);
    }
    return !m_parts.empty();
}

void Ragdoll::Destroy() {
    if (!m_physics) { return; }
    for (JointId j : m_joints) { if (m_physics->IsValid(j)) { m_physics->DestroyJoint(j); } }
    for (const Part& p : m_parts) { if (m_physics->IsValid(p.body)) { m_physics->DestroyBody(p.body); } }
    m_joints.clear(), m_parts.clear(), m_partOf.clear();
    m_physics = nullptr;
}

void Ragdoll::ReadPose(const anim::Skeleton& skeleton, const Mat4& modelToWorld, anim::Pose& pose) const {
    if (!m_physics || pose.size() < skeleton.Count()) { return; }
    const Mat4 toModel = modelToWorld.Inverse();
    const Quat modelRot = RotationOf(modelToWorld).Conjugate();
    std::vector<Mat4> model(skeleton.Count());
    for (const int j : skeleton.order) {
        const std::size_t i = std::size_t(j);
        const int parent = skeleton.parents[i];
        const Mat4 parentModel = parent >= 0 ? model[std::size_t(parent)] : Mat4{};
        const int part = i < m_partOf.size() ? m_partOf[i] : -1;
        anim::BoneTransform& local = pose[i];
        if (part >= 0) {
            const Part& p = m_parts[std::size_t(part)];
            const Quat rot = m_physics->GetRotation(p.body);
            const Vec3 worldJoint = m_physics->GetPosition(p.body) + rot.Rotate(p.jointLocal);
            const Vec3 modelJoint = toModel.TransformPoint(worldJoint);
            const Quat modelRotJ = (modelRot * rot * p.rotationOffset).Normalized();
            const Mat4 parentInv = parentModel.Inverse();
            local.translation = parentInv.TransformPoint(modelJoint);
            local.rotation = (RotationOf(parentModel).Conjugate() * modelRotJ).Normalized();
        }
        model[i] = parentModel * Mat4::Trs(local.translation, local.rotation, local.scale);
    }
}

void Ragdoll::Drive(const std::vector<Mat4>& targetModelSpace, const Mat4& modelToWorld, float strength, float dt) {
    if (!m_physics || dt <= 0.0f || strength <= 0.0f) { return; }
    const float k = std::clamp(strength, 0.0f, 1.0f);
    for (const Part& p : m_parts) {
        if (std::size_t(p.joint) >= targetModelSpace.size()) { continue; }
        const Mat4 w = modelToWorld * targetModelSpace[std::size_t(p.joint)];
        const Quat targetRot = RotationOf(w);
        const Vec3 targetCentre = PositionOf(w) - targetRot.Rotate(p.jointLocal);
        const Vec3 pos = m_physics->GetPosition(p.body);
        const Quat rot = m_physics->GetRotation(p.body);
        const Vec3 v = m_physics->GetLinearVelocity(p.body), wv = m_physics->GetAngularVelocity(p.body);
        const Vec3 wantV = (targetCentre - pos) * (1.0f / dt);
        Quat dq = (targetRot * rot.Conjugate()).Normalized();
        if (dq.w < 0) { dq = {-dq.x, -dq.y, -dq.z, -dq.w}; }
        const float s = std::sqrt(std::max(0.0f, 1.0f - dq.w * dq.w));
        const float angle = 2.0f * std::atan2(s, dq.w);
        const Vec3 wantW = s > 1e-6f ? Vec3{dq.x, dq.y, dq.z} * (angle / s / dt) : Vec3{};
        m_physics->SetLinearVelocity(p.body, v + (wantV - v) * k);
        m_physics->SetAngularVelocity(p.body, wv + (wantW - wv) * k);
    }
}

void Ragdoll::ApplyImpulse(int joint, Vec3 impulse) {
    if (!m_physics) { return; }
    if (const BodyId b = Body(joint); b.IsValid()) { m_physics->ApplyLinearImpulseToCenter(b, impulse); }
}

BodyId Ragdoll::Body(int joint) const {
    if (joint < 0 || std::size_t(joint) >= m_partOf.size() || m_partOf[std::size_t(joint)] < 0) { return {}; }
    return m_parts[std::size_t(m_partOf[std::size_t(joint)])].body;
}

Vec3 Ragdoll::RootPosition() const {
    if (!m_physics || m_parts.empty()) { return {}; }
    const Part& p = m_parts.front();
    return m_physics->GetPosition(p.body) + m_physics->GetRotation(p.body).Rotate(p.jointLocal);
}

} // namespace macro
