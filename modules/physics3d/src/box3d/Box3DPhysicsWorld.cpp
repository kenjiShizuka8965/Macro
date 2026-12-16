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
        m_entities.clear();
    }
    void Step(float dt) override {
        b3World_Step(m_world, dt, m_subSteps);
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
    }
    bool IsValid(BodyId body) const override { return body.IsValid() && b3Body_IsValid(ToB3(body)); }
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
    std::vector<Moved> m_moved;
    std::vector<ContactPair3D> m_begins, m_ends;
    std::vector<SensorPair> m_sensorBegins, m_sensorEnds;
};

} // namespace

std::unique_ptr<IPhysicsWorld3D> CreateBox3DPhysicsWorld() { return std::make_unique<Box3DPhysicsWorld>(); }

} // namespace macro
