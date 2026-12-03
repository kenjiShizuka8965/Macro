// Box2D v3 backend for IPhysicsWorld. All b2* types stay inside this translation unit; engine ids
// are the Box2D ids bit-copied into opaque 64-bit handles.
#include <cstring>
#include <unordered_map>
#include "box2d/box2d.h"
#include "macro/physics/IPhysicsWorld.hpp"

namespace macro {
namespace {

static_assert(sizeof(b2BodyId) == sizeof(std::uint64_t) && sizeof(b2ShapeId) == sizeof(std::uint64_t));

template <typename To, typename From>
To BitCast(const From& from) {
    To to{};
    std::memcpy(&to, &from, sizeof(To));
    return to;
}

b2BodyId ToB2(BodyId id) { return BitCast<b2BodyId>(id.value); }
b2ShapeId ToB2(ShapeId id) { return BitCast<b2ShapeId>(id.value); }
BodyId FromB2(b2BodyId id) { return BodyId{BitCast<std::uint64_t>(id)}; }
ShapeId FromB2(b2ShapeId id) { return ShapeId{BitCast<std::uint64_t>(id)}; }
b2Vec2 ToB2(Vec2 v) { return {v.x, v.y}; }
Vec2 FromB2(b2Vec2 v) { return {v.x, v.y}; }

b2Filter ToB2(const CollisionFilter& f) {
    b2Filter out = b2DefaultFilter();
    out.categoryBits = f.category;
    out.maskBits = f.mask;
    out.groupIndex = f.group;
    return out;
}

class Box2DPhysicsWorld final : public IPhysicsWorld {
public:
    ~Box2DPhysicsWorld() override { Shutdown(); }

    bool Initialize(const PhysicsWorldDesc& desc) override {
        b2WorldDef def = b2DefaultWorldDef();
        def.gravity = ToB2(desc.gravity);
        m_world = b2CreateWorld(&def);
        m_subSteps = desc.subSteps;
        return b2World_IsValid(m_world);
    }

    void Shutdown() override {
        if (b2World_IsValid(m_world)) { b2DestroyWorld(m_world); }
        m_world = b2_nullWorldId;
        m_entities.clear();
    }

    void Step(float dt) override {
        b2World_Step(m_world, dt, m_subSteps);
        GatherEvents();
    }

    void SetGravity(Vec2 g) override { b2World_SetGravity(m_world, ToB2(g)); }

    BodyId CreateBody(const BodyDesc& d) override {
        b2BodyDef def = b2DefaultBodyDef();
        def.type = d.type == BodyType::Static ? b2_staticBody : d.type == BodyType::Kinematic ? b2_kinematicBody : b2_dynamicBody;
        def.position = ToB2(d.position);
        def.rotation = b2MakeRot(d.angle);
        def.linearVelocity = ToB2(d.linearVelocity);
        def.angularVelocity = d.angularVelocity;
        def.linearDamping = d.linearDamping;
        def.angularDamping = d.angularDamping;
        def.gravityScale = d.gravityScale;
        def.motionLocks.angularZ = d.fixedRotation;
        def.isBullet = d.bullet;
        const BodyId id = FromB2(b2CreateBody(m_world, &def));
        m_entities[id.value] = d.entity;
        return id;
    }

    void DestroyBody(BodyId body) override {
        if (IsValid(body)) { b2DestroyBody(ToB2(body)); }
        m_entities.erase(body.value);
    }

    bool IsValid(BodyId body) const override { return body.IsValid() && b2Body_IsValid(ToB2(body)); }

    ShapeId AddShape(BodyId body, const ShapeDesc& s) override {
        b2ShapeDef def = b2DefaultShapeDef();
        def.density = s.density;
        def.material.friction = s.friction;
        def.material.restitution = s.restitution;
        def.isSensor = s.isSensor;
        def.enableSensorEvents = true;
        def.enableContactEvents = !s.isSensor;
        def.filter = ToB2(s.filter);
        const b2BodyId b = ToB2(body);
        switch (s.kind) {
            case ShapeKind::Circle: {
                const b2Circle c{ToB2(s.offset), s.radius};
                return FromB2(b2CreateCircleShape(b, &def, &c));
            }
            case ShapeKind::Capsule: {
                const b2Capsule c{ToB2(s.offset), ToB2(s.capsuleEnd), s.radius};
                return FromB2(b2CreateCapsuleShape(b, &def, &c));
            }
            case ShapeKind::Box: {
                const b2Polygon p = b2MakeOffsetBox(s.halfExtents.x, s.halfExtents.y, ToB2(s.offset), b2MakeRot(s.angle));
                return FromB2(b2CreatePolygonShape(b, &def, &p));
            }
            case ShapeKind::Polygon: {
                b2Vec2 pts[B2_MAX_POLYGON_VERTICES];
                const int n = std::min<int>(s.vertexCount, B2_MAX_POLYGON_VERTICES);
                for (int i = 0; i < n; ++i) { pts[i] = ToB2(s.vertices[static_cast<std::size_t>(i)]); }
                const b2Hull hull = b2ComputeHull(pts, n);
                if (hull.count == 0) { return {}; }
                const b2Polygon p = b2MakePolygon(&hull, 0.0f);
                return FromB2(b2CreatePolygonShape(b, &def, &p));
            }
        }
        return {};
    }

    ShapeId AddChain(BodyId body, std::span<const Vec2> points, bool loop, float friction, const CollisionFilter& filter) override {
        if (points.size() < 4) { return {}; }
        std::vector<b2Vec2> pts(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) { pts[i] = ToB2(points[i]); }
        b2SurfaceMaterial material = b2DefaultSurfaceMaterial();
        material.friction = friction;
        b2ChainDef def = b2DefaultChainDef();
        def.points = pts.data();
        def.pointCount = static_cast<int>(pts.size());
        def.isLoop = loop;
        def.materials = &material;
        def.materialCount = 1;
        def.filter = ToB2(filter);
        const b2ChainId chain = b2CreateChain(ToB2(body), &def);
        return ShapeId{BitCast<std::uint64_t>(chain)};
    }

    void SetShapeFriction(ShapeId shape, float friction) override { b2Shape_SetFriction(ToB2(shape), friction); }

    Transform2D GetTransform(BodyId body) const override {
        const b2Transform t = b2Body_GetTransform(ToB2(body));
        return Transform2D{FromB2(t.p), b2Rot_GetAngle(t.q), {1, 1}};
    }
    void SetTransform(BodyId body, Vec2 position, float angle) override { b2Body_SetTransform(ToB2(body), ToB2(position), b2MakeRot(angle)); }
    Vec2 GetLinearVelocity(BodyId body) const override { return FromB2(b2Body_GetLinearVelocity(ToB2(body))); }
    void SetLinearVelocity(BodyId body, Vec2 v) override { b2Body_SetLinearVelocity(ToB2(body), ToB2(v)); }
    float GetAngularVelocity(BodyId body) const override { return b2Body_GetAngularVelocity(ToB2(body)); }
    void SetAngularVelocity(BodyId body, float w) override { b2Body_SetAngularVelocity(ToB2(body), w); }
    Vec2 GetVelocityAtPoint(BodyId body, Vec2 p) const override { return FromB2(b2Body_GetWorldPointVelocity(ToB2(body), ToB2(p))); }
    float GetMass(BodyId body) const override { return b2Body_GetMass(ToB2(body)); }
    float GetInertia(BodyId body) const override { return b2Body_GetRotationalInertia(ToB2(body)); }
    void SetAwake(BodyId body, bool awake) override { b2Body_SetAwake(ToB2(body), awake); }

    void ApplyForce(BodyId body, Vec2 f, Vec2 p) override { b2Body_ApplyForce(ToB2(body), ToB2(f), ToB2(p), true); }
    void ApplyForceToCenter(BodyId body, Vec2 f) override { b2Body_ApplyForceToCenter(ToB2(body), ToB2(f), true); }
    void ApplyTorque(BodyId body, float t) override { b2Body_ApplyTorque(ToB2(body), t, true); }
    void ApplyLinearImpulse(BodyId body, Vec2 i, Vec2 p) override { b2Body_ApplyLinearImpulse(ToB2(body), ToB2(i), ToB2(p), true); }

    std::optional<RayHit> RayCast(Vec2 origin, Vec2 translation, const CollisionFilter& filter) const override {
        b2QueryFilter qf = b2DefaultQueryFilter();
        qf.categoryBits = filter.category;
        qf.maskBits = filter.mask;
        const b2RayResult r = b2World_CastRayClosest(m_world, ToB2(origin), ToB2(translation), qf);
        if (!r.hit) { return std::nullopt; }
        const BodyId body = FromB2(b2Shape_GetBody(r.shapeId));
        return RayHit{EntityOf(body), body, FromB2(r.shapeId), FromB2(r.point), FromB2(r.normal), r.fraction};
    }

    void QueryAabb(const Rect& area, const CollisionFilter& filter, std::vector<Entity>& out) const override {
        b2QueryFilter qf = b2DefaultQueryFilter();
        qf.categoryBits = filter.category;
        qf.maskBits = filter.mask;
        struct Ctx { const Box2DPhysicsWorld* self; std::vector<Entity>* out; } ctx{this, &out};
        const b2AABB box{ToB2(area.min), ToB2(area.max)};
        b2World_OverlapAABB(m_world, b2Pos_zero, box, qf, [](b2ShapeId shape, void* c) {
            auto* q = static_cast<Ctx*>(c);
            q->out->push_back(q->self->EntityOf(FromB2(b2Shape_GetBody(shape))));
            return true;
        }, &ctx);
    }

    std::span<const ContactPair> ContactBegins() const override { return m_begins; }
    std::span<const ContactPair> ContactEnds() const override { return m_ends; }
    std::span<const SensorPair> SensorBegins() const override { return m_sensorBegins; }
    std::span<const SensorPair> SensorEnds() const override { return m_sensorEnds; }

private:
    Entity EntityOf(BodyId body) const {
        auto it = m_entities.find(body.value);
        return it == m_entities.end() ? Entity{} : it->second;
    }

    ContactPair MakePair(b2ShapeId a, b2ShapeId b) const {
        ContactPair pair;
        if (!b2Shape_IsValid(a) || !b2Shape_IsValid(b)) { return pair; }
        pair.bodyA = FromB2(b2Shape_GetBody(a));
        pair.bodyB = FromB2(b2Shape_GetBody(b));
        pair.a = EntityOf(pair.bodyA);
        pair.b = EntityOf(pair.bodyB);
        return pair;
    }

    void GatherEvents() {
        m_begins.clear();
        m_ends.clear();
        m_sensorBegins.clear();
        m_sensorEnds.clear();
        const b2ContactEvents contacts = b2World_GetContactEvents(m_world);
        for (int i = 0; i < contacts.beginCount; ++i) {
            const b2ContactBeginTouchEvent& e = contacts.beginEvents[i];
            ContactPair pair = MakePair(e.shapeIdA, e.shapeIdB);
            if (b2Contact_IsValid(e.contactId)) {
                const b2ContactData data = b2Contact_GetData(e.contactId);
                pair.normal = FromB2(data.manifold.normal);
                if (data.manifold.pointCount > 0) {
                    pair.point = FromB2(b2Body_GetWorldCenter(ToB2(pair.bodyA))) + FromB2(data.manifold.points[0].anchorA);
                }
                const Vec2 rel = GetVelocityAtPoint(pair.bodyB, pair.point) - GetVelocityAtPoint(pair.bodyA, pair.point);
                pair.approachSpeed = std::max(0.0f, -rel.Dot(pair.normal));
            }
            m_begins.push_back(pair);
        }
        for (int i = 0; i < contacts.endCount; ++i) {
            m_ends.push_back(MakePair(contacts.endEvents[i].shapeIdA, contacts.endEvents[i].shapeIdB));
        }
        const b2SensorEvents sensors = b2World_GetSensorEvents(m_world);
        for (int i = 0; i < sensors.beginCount; ++i) {
            const ContactPair p = MakePair(sensors.beginEvents[i].sensorShapeId, sensors.beginEvents[i].visitorShapeId);
            m_sensorBegins.push_back({p.a, p.b});
        }
        for (int i = 0; i < sensors.endCount; ++i) {
            const ContactPair p = MakePair(sensors.endEvents[i].sensorShapeId, sensors.endEvents[i].visitorShapeId);
            m_sensorEnds.push_back({p.a, p.b});
        }
    }

    b2WorldId m_world = b2_nullWorldId;
    int m_subSteps = 4;
    std::unordered_map<std::uint64_t, Entity> m_entities;
    std::vector<ContactPair> m_begins, m_ends;
    std::vector<SensorPair> m_sensorBegins, m_sensorEnds;
};

} // namespace

std::unique_ptr<IPhysicsWorld> CreateDefaultPhysicsWorld() { return std::make_unique<Box2DPhysicsWorld>(); }

} // namespace macro
