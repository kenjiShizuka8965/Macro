// Box3D backend for IPhysicsWorld3D (Erin Catto's 3D engine, the sibling of Box2D v3). All b3* types stay in this
// translation unit; engine ids are the Box3D ids bit-copied into opaque 64-bit handles, as in the Box2D backend.
#include <cfloat> // first: see Box2DPhysicsWorld.cpp
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "box3d/box3d.h"
#include "box3d/collision.h"
#include "macro/physics3d/IPhysicsWorld3D.hpp"

namespace macro {
namespace {

static_assert(sizeof(b3BodyId) == sizeof(std::uint64_t) && sizeof(b3ShapeId) == sizeof(std::uint64_t));

template <typename To, typename From>
To BitCast(const From& from) {
    To to{};
    std::memcpy(&to, &from, sizeof(To));
    return to;
}
b3BodyId ToB3(BodyId id) { return BitCast<b3BodyId>(id.value); }
BodyId FromB3(b3BodyId id) { return BodyId{BitCast<std::uint64_t>(id)}; }
ShapeId FromB3(b3ShapeId id) { return ShapeId{BitCast<std::uint64_t>(id)}; }
b3Vec3 ToB3(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 FromB3(b3Vec3 v) { return {v.x, v.y, v.z}; }
b3Quat ToB3(Quat q) { return {{q.x, q.y, q.z}, q.w}; }
Quat FromB3(b3Quat q) { return {q.v.x, q.v.y, q.v.z, q.s}; }
#if defined(BOX3D_DOUBLE_PRECISION)
b3Pos ToPos(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 FromPos(b3Pos p) { return {float(p.x), float(p.y), float(p.z)}; }
#else
b3Pos ToPos(Vec3 v) { return ToB3(v); }
Vec3 FromPos(b3Pos p) { return FromB3(p); }
#endif
b3JointId ToB3(JointId id) { return BitCast<b3JointId>(id.value); }
JointId FromB3(b3JointId id) { return JointId{BitCast<std::uint64_t>(id)}; }
/// The rotation that turns unit vector `from` into unit vector `to` (shortest arc).
Quat FromTo(Vec3 from, Vec3 to) {
    const float d = Dot(from, to);
    if (d < -0.99999f) { // opposite: half a turn about any perpendicular axis
        Vec3 axis = Cross({1, 0, 0}, from);
        if (Dot(axis, axis) < 1e-6f) { axis = Cross({0, 1, 0}, from); }
        return Quat::AxisAngle(axis.Normalized(), 3.14159265f);
    }
    const Vec3 c = Cross(from, to);
    return Quat{c.x, c.y, c.z, 1.0f + d}.Normalized();
}
b3Filter ToB3(const CollisionFilter& f) {
    b3Filter out = b3DefaultFilter();
    out.categoryBits = f.category, out.maskBits = f.mask, out.groupIndex = f.group;
    return out;
}

class Box3DPhysicsWorld final : public IPhysicsWorld3D {
public:
    ~Box3DPhysicsWorld() override { Shutdown(); }

    bool Initialize(const PhysicsWorldDesc3D& desc) override {
        b3WorldDef def = b3DefaultWorldDef();
        def.gravity = ToB3(desc.gravity);
        m_world = b3CreateWorld(&def);
        m_subSteps = std::max(desc.subSteps, 1);
        return b3World_IsValid(m_world);
    }
    void Shutdown() override {
        if (b3World_IsValid(m_world)) { b3DestroyWorld(m_world); }
        m_world = b3WorldId{};
        for (auto& [body, meshes] : m_meshes) {
            for (b3MeshData* m : meshes) { b3DestroyMesh(m); }
        }
        m_meshes.clear();
        for (auto& [body, fields] : m_heightFields) {
            for (b3HeightFieldData* h : fields) { b3DestroyHeightField(h); }
        }
        m_heightFields.clear();
        m_entities.clear(), m_joints.clear(), m_broken.clear(), m_ground = {};
    }
    void Step(float dt) override {
        b3World_Step(m_world, dt, m_subSteps);
        BreakJoints();
        GatherEvents();
    }
    void SetGravity(Vec3 g) override { b3World_SetGravity(m_world, ToB3(g)); }

    BodyId CreateBody(const BodyDesc3D& d) override {
        b3BodyDef def = b3DefaultBodyDef();
        def.type = d.type == BodyType::Static ? b3_staticBody : d.type == BodyType::Kinematic ? b3_kinematicBody : b3_dynamicBody;
        def.position = ToPos(d.position);
        def.rotation = ToB3(d.rotation.Normalized());
        def.linearVelocity = ToB3(d.linearVelocity);
        def.angularVelocity = ToB3(d.angularVelocity);
        def.linearDamping = d.linearDamping;
        def.angularDamping = d.angularDamping;
        def.gravityScale = d.gravityScale;
        def.fixedRotation = d.fixedRotation;
        def.isBullet = d.bullet;
        def.userData = reinterpret_cast<void*>(static_cast<std::uintptr_t>(d.entity.Packed()));
        const BodyId id = FromB3(b3CreateBody(m_world, &def));
        m_entities[id.value] = d.entity;
        return id;
    }
    void DestroyBody(BodyId body) override {
        if (IsValid(body)) { b3DestroyBody(ToB3(body)); }
        m_entities.erase(body.value);
        if (const auto it = m_meshes.find(body.value); it != m_meshes.end()) { // mesh data outlives its shapes only
            for (b3MeshData* m : it->second) { b3DestroyMesh(m); }
            m_meshes.erase(it);
        }
        if (const auto it = m_heightFields.find(body.value); it != m_heightFields.end()) {
            for (b3HeightFieldData* h : it->second) { b3DestroyHeightField(h); }
            m_heightFields.erase(it);
        }
    }
    bool IsValid(BodyId body) const override { return body.IsValid() && b3Body_IsValid(ToB3(body)); }
    // ---- joints ----
    /// A world frame (point + rotation) expressed in a body's frame.
    b3Transform LocalFrame(b3BodyId body, Vec3 point, Quat rotation) const {
        const b3WorldTransform t = b3Body_GetTransform(body);
        const Quat bq = FromB3(t.q), inv = bq.Conjugate();
        return {ToB3(inv.Rotate(point - FromPos(t.p))), ToB3((inv * rotation).Normalized())};
    }
    b3BodyId Ground() {
        if (!b3Body_IsValid(m_ground)) {
            b3BodyDef def = b3DefaultBodyDef();
            def.type = b3_staticBody;
            m_ground = b3CreateBody(m_world, &def);
        }
        return m_ground;
    }
    JointId CreateJoint(const JointDesc3D& d) override {
        if (!IsValid(d.a)) { return {}; }
        const b3BodyId a = ToB3(d.a), b = IsValid(d.b) ? ToB3(d.b) : Ground();
        const Vec3 axis = Dot(d.axis, d.axis) > 1e-12f ? d.axis.Normalized() : Vec3{0, 1, 0};
        auto base = [&](b3JointDef& j, Quat frame, Vec3 pointB) {
            j.bodyIdA = a, j.bodyIdB = b, j.collideConnected = d.collideConnected;
            j.localFrameA = LocalFrame(a, d.anchor, frame), j.localFrameB = LocalFrame(b, pointB, frame);
        };
        b3JointId id{};
        switch (d.kind) {
        case JointKind3D::Hinge: { // Box3D: rotation about the frames' z axis
            b3RevoluteJointDef j = b3DefaultRevoluteJointDef();
            base(j.base, FromTo({0, 0, 1}, axis), d.anchor);
            j.enableLimit = d.enableLimit, j.lowerAngle = d.lower, j.upperAngle = d.upper;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorTorque = d.maxMotorForce;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            id = b3CreateRevoluteJoint(m_world, &j);
            break;
        }
        case JointKind3D::Slider: { // along frame A's x axis
            b3PrismaticJointDef j = b3DefaultPrismaticJointDef();
            base(j.base, FromTo({1, 0, 0}, axis), d.anchor);
            j.enableLimit = d.enableLimit, j.lowerTranslation = d.lower, j.upperTranslation = d.upper;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorForce = d.maxMotorForce;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            id = b3CreatePrismaticJoint(m_world, &j);
            break;
        }
        case JointKind3D::Ball: { // cone about frame A's z axis
            b3SphericalJointDef j = b3DefaultSphericalJointDef();
            base(j.base, FromTo({0, 0, 1}, axis), d.anchor);
            j.enableConeLimit = d.coneAngle > 0, j.coneAngle = d.coneAngle;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            id = b3CreateSphericalJoint(m_world, &j);
            break;
        }
        case JointKind3D::Distance: {
            b3DistanceJointDef j = b3DefaultDistanceJointDef();
            base(j.base, Quat{}, d.anchorB);
            const float now = (d.anchorB - d.anchor).Length();
            j.length = d.length > 0 ? d.length : now;
            j.enableLimit = d.enableLimit, j.minLength = d.lower, j.maxLength = d.upper > 0 ? d.upper : j.length;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorForce = d.maxMotorForce;
            id = b3CreateDistanceJoint(m_world, &j);
            break;
        }
        case JointKind3D::Weld: {
            b3WeldJointDef j = b3DefaultWeldJointDef();
            base(j.base, Quat{}, d.anchor);
            if (d.enableSpring) { j.linearHertz = j.angularHertz = d.hertz, j.linearDampingRatio = j.angularDampingRatio = d.dampingRatio; }
            id = b3CreateWeldJoint(m_world, &j);
            break;
        }
        case JointKind3D::Wheel: { // frame A: x = suspension; frame B: z = spin axis
            b3WheelJointDef j = b3DefaultWheelJointDef();
            const Vec3 up = Dot(d.suspensionAxis, d.suspensionAxis) > 1e-12f ? d.suspensionAxis.Normalized() : Vec3{0, 1, 0};
            j.base.bodyIdA = a, j.base.bodyIdB = b, j.base.collideConnected = d.collideConnected;
            j.base.localFrameA = LocalFrame(a, d.anchor, FromTo({1, 0, 0}, up));
            j.base.localFrameB = LocalFrame(b, d.anchor, FromTo({0, 0, 1}, axis));
            j.enableSuspensionSpring = true, j.suspensionHertz = d.hertz > 0 ? d.hertz : 4.0f, j.suspensionDampingRatio = d.dampingRatio;
            j.enableSuspensionLimit = d.enableLimit, j.lowerSuspensionLimit = d.lower, j.upperSuspensionLimit = d.upper;
            j.enableSpinMotor = d.enableMotor, j.spinSpeed = d.motorSpeed, j.maxSpinTorque = d.maxMotorForce;
            id = b3CreateWheelJoint(m_world, &j);
            break;
        }
        }
        if (!b3Joint_IsValid(id)) { return {}; }
        const JointId out = FromB3(id);
        m_joints[out.value] = {d.kind, d.breakForce};
        return out;
    }
    void DestroyJoint(JointId joint) override {
        if (IsValid(joint)) { b3DestroyJoint(ToB3(joint), true); }
        m_joints.erase(joint.value);
    }
    bool IsValid(JointId joint) const override { return joint.IsValid() && b3Joint_IsValid(ToB3(joint)); }
    float GetJointValue(JointId joint) const override {
        const auto it = m_joints.find(joint.value);
        if (it == m_joints.end() || !IsValid(joint)) { return 0; }
        switch (it->second.kind) {
        case JointKind3D::Hinge: return b3RevoluteJoint_GetAngle(ToB3(joint));
        case JointKind3D::Slider: return b3PrismaticJoint_GetTranslation(ToB3(joint));
        case JointKind3D::Distance: return b3DistanceJoint_GetCurrentLength(ToB3(joint));
        default: return 0;
        }
    }
    Vec3 GetJointForce(JointId joint) const override { return IsValid(joint) ? FromB3(b3Joint_GetConstraintForce(ToB3(joint))) : Vec3{}; }
    void SetJointMotor(JointId joint, bool enable, float speed, float maxForce) override {
        const auto it = m_joints.find(joint.value);
        if (it == m_joints.end() || !IsValid(joint)) { return; }
        const b3JointId j = ToB3(joint);
        switch (it->second.kind) {
        case JointKind3D::Hinge: b3RevoluteJoint_EnableMotor(j, enable), b3RevoluteJoint_SetMotorSpeed(j, speed), b3RevoluteJoint_SetMaxMotorTorque(j, maxForce); break;
        case JointKind3D::Slider: b3PrismaticJoint_EnableMotor(j, enable), b3PrismaticJoint_SetMotorSpeed(j, speed), b3PrismaticJoint_SetMaxMotorForce(j, maxForce); break;
        case JointKind3D::Wheel: b3WheelJoint_EnableSpinMotor(j, enable), b3WheelJoint_SetSpinMotorSpeed(j, speed), b3WheelJoint_SetMaxSpinTorque(j, maxForce); break;
        default: break;
        }
        b3Joint_WakeBodies(j);
    }
    void SetWheelSteering(JointId joint, float angle) override {
        const auto it = m_joints.find(joint.value);
        if (it == m_joints.end() || it->second.kind != JointKind3D::Wheel || !IsValid(joint)) { return; }
        b3WheelJoint_EnableSteering(ToB3(joint), true), b3WheelJoint_SetTargetSteeringAngle(ToB3(joint), angle);
        b3Joint_WakeBodies(ToB3(joint));
    }
    std::span<const JointId> BrokenJoints() const override { return m_broken; }
    std::size_t JointCount() const override { return m_joints.size(); }
    void BreakJoints() {
        m_broken.clear();
        for (auto it = m_joints.begin(); it != m_joints.end();) {
            const JointId id{it->first};
            if (!IsValid(id)) { it = m_joints.erase(it); continue; } // (went with a destroyed body)
            if (it->second.breakForce > 0 && GetJointForce(id).Length() > it->second.breakForce) {
                b3DestroyJoint(ToB3(id), true), m_broken.push_back(id), it = m_joints.erase(it);
                continue;
            }
            ++it;
        }
    }

    std::size_t BodyCount() const override { return m_entities.size(); }

    ShapeId AddShape(BodyId body, const ShapeDesc3D& s) override {
        if (!IsValid(body)) { return {}; }
        b3ShapeDef def = b3DefaultShapeDef();
        def.density = s.density;
        def.baseMaterial.friction = s.friction;
        def.baseMaterial.restitution = s.restitution;
        def.isSensor = s.isSensor;
        def.enableSensorEvents = true;
        def.enableContactEvents = !s.isSensor;
        def.enableHitEvents = !s.isSensor;
        def.filter = ToB3(s.filter);
        const b3BodyId b = ToB3(body);
        switch (s.kind) {
        case ShapeKind3D::Sphere: {
            const b3Sphere sphere{ToB3(s.offset), s.radius};
            return FromB3(b3CreateSphereShape(b, &def, &sphere));
        }
        case ShapeKind3D::Capsule: {
            const b3Capsule capsule{ToB3(s.offset), ToB3(s.capsuleEnd), s.radius};
            return FromB3(b3CreateCapsuleShape(b, &def, &capsule));
        }
        case ShapeKind3D::Box: {
            const b3Transform local{ToB3(s.offset), ToB3(s.rotation.Normalized())};
            const b3BoxHull box = b3MakeTransformedBoxHull(s.halfExtents.x, s.halfExtents.y, s.halfExtents.z, local);
            return FromB3(b3CreateHullShape(b, &def, &box.base));
        }
        case ShapeKind3D::Hull: {
            if (s.points.size() < 4) { return {}; }
            std::vector<b3Vec3> points;
            points.reserve(s.points.size());
            for (const Vec3& p : s.points) { points.push_back(ToB3(p)); }
            b3HullData* hull = b3CreateHull(points.data(), int(points.size()), 64);
            if (!hull) { return {}; } // degenerate (flat / too few distinct points)
            const ShapeId id = FromB3(b3CreateHullShape(b, &def, hull)); // the shape clones the hull
            b3DestroyHull(hull);
            return id;
        }
        case ShapeKind3D::Mesh: {
            if (s.points.empty() || s.indices.size() < 3) { return {}; }
            std::vector<b3Vec3> vertices;
            vertices.reserve(s.points.size());
            for (const Vec3& p : s.points) { vertices.push_back(ToB3(p)); }
            std::vector<std::int32_t> indices(s.indices.begin(), s.indices.end() - std::ptrdiff_t(s.indices.size() % 3));
            b3MeshDef mesh{};
            mesh.vertices = vertices.data();
            mesh.stride = sizeof(b3Vec3);
            mesh.indices = indices.data();
            mesh.vertexCount = int(vertices.size());
            mesh.triangleCount = int(indices.size() / 3);
            mesh.weldVertices = true;
            mesh.weldTolerance = 1e-4f;
            b3MeshData* data = b3CreateMesh(&mesh, nullptr, 0); // copies what it needs
            if (!data) { return {}; }
            m_meshes[body.value].push_back(data); // the shape refers to it: freed with the body
            return FromB3(b3CreateMeshShape(b, &def, data, b3Vec3{1, 1, 1}));
        }
        case ShapeKind3D::HeightField: {
            if (s.countX < 2 || s.countZ < 2 || s.heights.size() < std::size_t(s.countX) * std::size_t(s.countZ) || s.cellSize <= 0) { return {}; }
            std::vector<float> heights(s.heights.begin(), s.heights.begin() + std::ptrdiff_t(s.countX) * s.countZ);
            const auto [lo, hi] = std::minmax_element(heights.begin(), heights.end());
            b3HeightFieldDef hf{};
            hf.heights = heights.data();
            hf.scale = {s.cellSize, 1.0f, s.cellSize};
            hf.countX = s.countX, hf.countZ = s.countZ;
            hf.globalMinimumHeight = *lo, hf.globalMaximumHeight = *hi > *lo ? *hi : *lo + 1.0f;
            b3HeightFieldData* data = b3CreateHeightField(&hf); // (quantised copy: no pointer to `heights` kept)
            if (!data) { return {}; }
            m_heightFields[body.value].push_back(data);
            return FromB3(b3CreateHeightFieldShape(b, &def, data));
        }
        }
        return {};
    }

    Vec3 GetPosition(BodyId body) const override { return IsValid(body) ? FromPos(b3Body_GetPosition(ToB3(body))) : Vec3{}; }
    Quat GetRotation(BodyId body) const override { return IsValid(body) ? FromB3(b3Body_GetRotation(ToB3(body))) : Quat{}; }
    void SetTransform(BodyId body, Vec3 position, Quat rotation) override {
        if (IsValid(body)) { b3Body_SetTransform(ToB3(body), ToPos(position), ToB3(rotation.Normalized())); }
    }
    Vec3 GetLinearVelocity(BodyId body) const override { return IsValid(body) ? FromB3(b3Body_GetLinearVelocity(ToB3(body))) : Vec3{}; }
    void SetLinearVelocity(BodyId body, Vec3 v) override { if (IsValid(body)) { b3Body_SetLinearVelocity(ToB3(body), ToB3(v)); } }
    Vec3 GetAngularVelocity(BodyId body) const override { return IsValid(body) ? FromB3(b3Body_GetAngularVelocity(ToB3(body))) : Vec3{}; }
    void SetAngularVelocity(BodyId body, Vec3 v) override { if (IsValid(body)) { b3Body_SetAngularVelocity(ToB3(body), ToB3(v)); } }
    float GetMass(BodyId body) const override { return IsValid(body) ? b3Body_GetMass(ToB3(body)) : 0.0f; }
    bool IsAwake(BodyId body) const override { return IsValid(body) && b3Body_IsAwake(ToB3(body)); }

    void ApplyForceToCenter(BodyId body, Vec3 f) override { if (IsValid(body)) { b3Body_ApplyForceToCenter(ToB3(body), ToB3(f), true); } }
    void ApplyTorque(BodyId body, Vec3 t) override { if (IsValid(body)) { b3Body_ApplyTorque(ToB3(body), ToB3(t), true); } }
    void ApplyLinearImpulseToCenter(BodyId body, Vec3 i) override { if (IsValid(body)) { b3Body_ApplyLinearImpulseToCenter(ToB3(body), ToB3(i), true); } }

    std::optional<RayHit3D> RayCast(Vec3 origin, Vec3 translation, const CollisionFilter& filter) const override {
        b3QueryFilter f = b3DefaultQueryFilter();
        f.categoryBits = filter.category, f.maskBits = filter.mask;
        // Closest hit that isn't a sensor (trigger volumes are invisible to rays, as in the 2D backend). Returning the
        // fraction clips the ray to that hit; -1 skips the shape.
        struct Closest { std::optional<RayHit3D> hit; } closest;
        b3World_CastRay(m_world, ToPos(origin), ToB3(translation), f,
                        [](b3ShapeId shape, b3Pos point, b3Vec3 normal, float fraction, uint64_t, int, int, void* context) -> float {
                            if (b3Shape_IsSensor(shape)) { return -1.0f; }
                            auto& c = *static_cast<Closest*>(context);
                            RayHit3D h;
                            h.shape = FromB3(shape), h.point = FromPos(point), h.normal = FromB3(normal), h.fraction = fraction;
                            c.hit = h;
                            return fraction;
                        }, &closest);
        if (closest.hit) {
            closest.hit->body = FromB3(b3Shape_GetBody(BitCast<b3ShapeId>(closest.hit->shape.value)));
            closest.hit->entity = EntityOf(closest.hit->body);
        }
        return closest.hit;
    }

    float CastMover(Vec3 origin, const MoverCapsule3D& mover, Vec3 translation, const CollisionFilter& filter) const override {
        b3QueryFilter f = b3DefaultQueryFilter();
        f.categoryBits = filter.category, f.maskBits = filter.mask;
        const b3Capsule capsule{ToB3(mover.a), ToB3(mover.b), mover.radius};
        return b3World_CastMover(m_world, ToPos(origin), &capsule, ToB3(translation), f, [](b3ShapeId shape, void*) { return !b3Shape_IsSensor(shape); }, nullptr);
    }

    void CollideMover(Vec3 origin, const MoverCapsule3D& mover, const CollisionFilter& filter, std::vector<MoverPlane3D>& out) const override {
        b3QueryFilter f = b3DefaultQueryFilter();
        f.categoryBits = filter.category, f.maskBits = filter.mask;
        const b3Capsule capsule{ToB3(mover.a), ToB3(mover.b), mover.radius};
        b3World_CollideMover(m_world, ToPos(origin), &capsule, f,
                             [](b3ShapeId shape, const b3PlaneResult* planes, int count, void* context) -> bool {
                                 if (b3Shape_IsSensor(shape)) { return true; }
                                 auto& list = *static_cast<std::vector<MoverPlane3D>*>(context);
                                 const BodyId body = FromB3(b3Shape_GetBody(shape));
                                 for (int i = 0; i < count && list.size() < 64; ++i) {
                                     MoverPlane3D p;
                                     p.normal = FromB3(planes[i].plane.normal), p.offset = planes[i].plane.offset, p.body = body;
                                     list.push_back(p);
                                 }
                                 return true;
                             }, &out);
    }

    std::span<const Moved> MovedBodies() const override { return m_moved; }
    std::span<const ContactPair3D> ContactBegins() const override { return m_begins; }
    std::span<const ContactPair3D> ContactEnds() const override { return m_ends; }
    std::span<const SensorPair> SensorBegins() const override { return m_sensorBegins; }
    std::span<const SensorPair> SensorEnds() const override { return m_sensorEnds; }

private:
    Entity EntityOf(BodyId body) const {
        const auto it = m_entities.find(body.value);
        return it == m_entities.end() ? Entity{} : it->second;
    }
    ContactPair3D MakePair(b3ShapeId a, b3ShapeId b) const {
        ContactPair3D p;
        if (b3Shape_IsValid(a)) { p.bodyA = FromB3(b3Shape_GetBody(a)); }
        if (b3Shape_IsValid(b)) { p.bodyB = FromB3(b3Shape_GetBody(b)); }
        p.a = EntityOf(p.bodyA), p.b = EntityOf(p.bodyB);
        return p;
    }
    void GatherEvents() {
        m_moved.clear(), m_begins.clear(), m_ends.clear(), m_sensorBegins.clear(), m_sensorEnds.clear();
        const b3BodyEvents bodies = b3World_GetBodyEvents(m_world);
        for (int i = 0; i < bodies.moveCount; ++i) {
            const b3BodyMoveEvent& e = bodies.moveEvents[i];
            const BodyId id = FromB3(e.bodyId);
            m_moved.push_back({id, EntityOf(id), FromPos(e.transform.p), FromB3(e.transform.q)});
        }
        const b3ContactEvents contacts = b3World_GetContactEvents(m_world);
        for (int i = 0; i < contacts.beginCount; ++i) {
            const b3ContactBeginTouchEvent& e = contacts.beginEvents[i];
            ContactPair3D pair = MakePair(e.shapeIdA, e.shapeIdB);
            if (b3Contact_IsValid(e.contactId)) {
                const b3ContactData data = b3Contact_GetData(e.contactId);
                if (data.manifoldCount > 0) {
                    const b3Manifold& m = data.manifolds[0];
                    pair.normal = FromB3(m.normal);
                    float approach = 0.0f;
                    for (int k = 0; k < m.pointCount; ++k) { approach = std::max(approach, -m.points[k].normalVelocity); }
                    if (m.pointCount > 0) { pair.point = FromPos(b3Body_GetWorldCenter(ToB3(pair.bodyA))) + FromB3(m.points[0].anchorA); }
                    pair.approachSpeed = approach;
                }
            }
            m_begins.push_back(pair);
        }
        for (int i = 0; i < contacts.endCount; ++i) { m_ends.push_back(MakePair(contacts.endEvents[i].shapeIdA, contacts.endEvents[i].shapeIdB)); }
        const b3SensorEvents sensors = b3World_GetSensorEvents(m_world);
        for (int i = 0; i < sensors.beginCount; ++i) {
            const ContactPair3D p = MakePair(sensors.beginEvents[i].sensorShapeId, sensors.beginEvents[i].visitorShapeId);
            m_sensorBegins.push_back({p.a, p.b});
        }
        for (int i = 0; i < sensors.endCount; ++i) {
            const ContactPair3D p = MakePair(sensors.endEvents[i].sensorShapeId, sensors.endEvents[i].visitorShapeId);
            m_sensorEnds.push_back({p.a, p.b});
        }
    }

    b3WorldId m_world{};
    int m_subSteps = 4;
    std::unordered_map<std::uint64_t, Entity> m_entities;
    std::unordered_map<std::uint64_t, std::vector<b3MeshData*>> m_meshes;
    std::unordered_map<std::uint64_t, std::vector<b3HeightFieldData*>> m_heightFields;
    std::vector<Moved> m_moved;
    struct JointInfo { JointKind3D kind; float breakForce; };
    std::unordered_map<std::uint64_t, JointInfo> m_joints;
    std::vector<JointId> m_broken;
    b3BodyId m_ground{}; ///< the static body joints to "the world" attach to
    std::vector<ContactPair3D> m_begins, m_ends;
    std::vector<SensorPair> m_sensorBegins, m_sensorEnds;
};

} // namespace

std::unique_ptr<IPhysicsWorld3D> CreateBox3DPhysicsWorld() { return std::make_unique<Box3DPhysicsWorld>(); }

} // namespace macro
