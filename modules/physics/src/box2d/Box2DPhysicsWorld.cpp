// Box2D v3 backend for IPhysicsWorld. All b2* types stay inside this translation unit; engine ids
// are the Box2D ids bit-copied into opaque 64-bit handles.
// <cfloat> must come first. With Zig 0.17's headers for macOS, <cmath> includes <float.h> only partially (the
// INFINITY/NAN part); libc++'s include guard then blocks the full header, and Box2D's FLT_MIN/FLT_EPSILON
// are undeclared.
#include <cfloat>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include "box2d/box2d.h"
#include "macro/core/Threading.hpp"
#include "macro/physics/IPhysicsWorld.hpp"
#if MACRO_WEB_THREADS
#include <cstdlib>
#endif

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

b2JointId ToB2(JointId id) { return BitCast<b2JointId>(id.value); }
JointId FromB2(b2JointId id) { return JointId{BitCast<std::uint64_t>(id)}; }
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
        // Multithreaded solver through the engine's job system. Box2D v3 is deterministic for any
        // worker count, so training runs stay reproducible whatever machine they run on.
        if (desc.jobs && desc.jobs->WorkerCount() > 0 && desc.threads != 1) {
            m_jobs = desc.jobs;
            std::uint32_t workers = std::min<std::uint32_t>(desc.jobs->WorkerCount() + 1, B2_MAX_WORKERS);
            if (desc.threads > 1) { workers = std::min<std::uint32_t>(workers, static_cast<std::uint32_t>(desc.threads)); }
            def.workerCount = static_cast<int>(workers);
            def.enqueueTask = [](b2TaskCallbackFcn* task, void* taskContext, void* user) -> void* {
                auto* jobs = static_cast<IJobSystem*>(user);
                const JobHandle h = jobs->Run(task, taskContext);
                return h.slot; // null = ran inline, Box2D then skips finishTask
            };
            def.finishTask = [](void* userTask, void* user) { static_cast<IJobSystem*>(user)->Wait(JobHandle{userTask}); };
            def.userTaskContext = desc.jobs;
        }
#if MACRO_WEB_THREADS
        // Box2D allocates from its worker tasks too; the web libc allocator is not thread-safe.
        b2SetAllocator(
            [](std::size_t size, int alignment) -> void* {
                LockGuard guard(HeapLock());
                return std::aligned_alloc(static_cast<std::size_t>(alignment), size);
            },
            [](void* mem, std::size_t) {
                LockGuard guard(HeapLock());
                std::free(mem);
            });
#endif
        m_world = b2CreateWorld(&def);
        m_subSteps = desc.subSteps;
        return b2World_IsValid(m_world);
    }

    void Shutdown() override {
        if (b2World_IsValid(m_world)) { b2DestroyWorld(m_world); }
        m_world = b2_nullWorldId;
        m_entities.clear(), m_joints.clear(), m_broken.clear(), m_ground = b2_nullBodyId;
    }

    void Step(float dt) override {
        b2World_Step(m_world, dt, m_subSteps);
        BreakJoints();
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
    // ---- joints ----
    b2Transform LocalFrame(b2BodyId body, Vec2 point, float angle) const {
        const b2Transform t = b2Body_GetTransform(body);
        return {b2InvTransformPoint(t, ToB2(point)), b2MakeRot(angle - b2Rot_GetAngle(t.q))};
    }
    b2BodyId Ground() {
        if (!b2Body_IsValid(m_ground)) {
            b2BodyDef def = b2DefaultBodyDef();
            m_ground = b2CreateBody(m_world, &def);
        }
        return m_ground;
    }
    JointId CreateJoint(const JointDesc2D& d) override {
        if (!IsValid(d.a)) { return {}; }
        const b2BodyId a = ToB2(d.a), b = IsValid(d.b) ? ToB2(d.b) : Ground();
        const Vec2 axis = d.axis.Length() > 1e-6f ? d.axis / d.axis.Length() : Vec2{0, 1};
        const float axisAngle = std::atan2(axis.y, axis.x); // (sliders and wheels move along frame A's x axis)
        auto base = [&](b2JointDef& j, float angle, Vec2 pointB) {
            j.bodyIdA = a, j.bodyIdB = b, j.collideConnected = d.collideConnected;
            j.localFrameA = LocalFrame(a, d.anchor, angle), j.localFrameB = LocalFrame(b, pointB, angle);
        };
        b2JointId id = b2_nullJointId;
        switch (d.kind) {
        case JointKind2D::Hinge: {
            b2RevoluteJointDef j = b2DefaultRevoluteJointDef();
            base(j.base, 0.0f, d.anchor);
            j.enableLimit = d.enableLimit, j.lowerAngle = d.lower, j.upperAngle = d.upper;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorTorque = d.maxMotorForce;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            id = b2CreateRevoluteJoint(m_world, &j);
            break;
        }
        case JointKind2D::Slider: {
            b2PrismaticJointDef j = b2DefaultPrismaticJointDef();
            base(j.base, axisAngle, d.anchor);
            j.enableLimit = d.enableLimit, j.lowerTranslation = d.lower, j.upperTranslation = d.upper;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorForce = d.maxMotorForce;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            id = b2CreatePrismaticJoint(m_world, &j);
            break;
        }
        case JointKind2D::Distance: {
            b2DistanceJointDef j = b2DefaultDistanceJointDef();
            base(j.base, 0.0f, d.anchorB);
            j.length = d.length > 0 ? d.length : (d.anchorB - d.anchor).Length();
            j.enableLimit = d.enableLimit, j.minLength = d.lower, j.maxLength = d.upper > 0 ? d.upper : j.length;
            j.enableSpring = d.enableSpring, j.hertz = d.hertz, j.dampingRatio = d.dampingRatio;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorForce = d.maxMotorForce;
            id = b2CreateDistanceJoint(m_world, &j);
            break;
        }
        case JointKind2D::Weld: {
            b2WeldJointDef j = b2DefaultWeldJointDef();
            base(j.base, 0.0f, d.anchor);
            if (d.enableSpring) { j.linearHertz = j.angularHertz = d.hertz, j.linearDampingRatio = j.angularDampingRatio = d.dampingRatio; }
            id = b2CreateWeldJoint(m_world, &j);
            break;
        }
        case JointKind2D::Wheel: {
            b2WheelJointDef j = b2DefaultWheelJointDef();
            base(j.base, axisAngle, d.anchor);
            j.enableSpring = true, j.hertz = d.hertz > 0 ? d.hertz : 4.0f, j.dampingRatio = d.dampingRatio;
            j.enableLimit = d.enableLimit, j.lowerTranslation = d.lower, j.upperTranslation = d.upper;
            j.enableMotor = d.enableMotor, j.motorSpeed = d.motorSpeed, j.maxMotorTorque = d.maxMotorForce;
            id = b2CreateWheelJoint(m_world, &j);
            break;
        }
        }
        if (!b2Joint_IsValid(id)) { return {}; }
        const JointId out = FromB2(id);
        m_joints[out.value] = {d.kind, d.breakForce};
        return out;
    }
    void DestroyJoint(JointId joint) override {
        if (IsValid(joint)) { b2DestroyJoint(ToB2(joint)); }
        m_joints.erase(joint.value);
    }
    bool IsValid(JointId joint) const override { return joint.IsValid() && b2Joint_IsValid(ToB2(joint)); }
    float GetJointValue(JointId joint) const override {
        const auto it = m_joints.find(joint.value);
        if (it == m_joints.end() || !IsValid(joint)) { return 0; }
        switch (it->second.kind) {
        case JointKind2D::Hinge: return b2RevoluteJoint_GetCurrentAngle(ToB2(joint));
        case JointKind2D::Slider: return b2PrismaticJoint_GetCurrentTranslation(ToB2(joint));
        case JointKind2D::Distance: return b2DistanceJoint_GetCurrentLength(ToB2(joint));
        default: return 0;
        }
    }
    Vec2 GetJointForce(JointId joint) const override { return IsValid(joint) ? FromB2(b2Joint_GetConstraintForce(ToB2(joint))) : Vec2{}; }
    void SetJointMotor(JointId joint, bool enable, float speed, float maxForce) override {
        const auto it = m_joints.find(joint.value);
        if (it == m_joints.end() || !IsValid(joint)) { return; }
        const b2JointId j = ToB2(joint);
        switch (it->second.kind) {
        case JointKind2D::Hinge: b2RevoluteJoint_EnableMotor(j, enable), b2RevoluteJoint_SetTargetMotorSpeed(j, speed), b2RevoluteJoint_SetMaxMotorTorque(j, maxForce); break;
        case JointKind2D::Slider: b2PrismaticJoint_EnableMotor(j, enable), b2PrismaticJoint_SetTargetMotorSpeed(j, speed), b2PrismaticJoint_SetMaxMotorForce(j, maxForce); break;
        case JointKind2D::Wheel: b2WheelJoint_EnableMotor(j, enable), b2WheelJoint_SetTargetMotorSpeed(j, speed), b2WheelJoint_SetMaxMotorTorque(j, maxForce); break;
        default: break;
        }
        b2Joint_WakeBodies(j);
    }
    std::span<const JointId> BrokenJoints() const override { return m_broken; }
    std::size_t JointCount() const override { return m_joints.size(); }
    void BreakJoints() {
        m_broken.clear();
        for (auto it = m_joints.begin(); it != m_joints.end();) {
            const JointId id{it->first};
            if (!IsValid(id)) { it = m_joints.erase(it); continue; }
            if (it->second.breakForce > 0 && GetJointForce(id).Length() > it->second.breakForce) {
                b2DestroyJoint(ToB2(id)), m_broken.push_back(id), it = m_joints.erase(it);
                continue;
            }
            ++it;
        }
    }


    ShapeId AddShape(BodyId body, const ShapeDesc& s) override {
        b2ShapeDef def = b2DefaultShapeDef();
        def.density = s.density;
        def.material.friction = s.friction;
        def.material.restitution = s.restitution;
        def.isSensor = s.isSensor;
        def.enableSensorEvents = true;
        def.enableContactEvents = !s.isSensor;
        def.enableHitEvents = !s.isSensor; // makes Box2D compute pre-solve normal velocities (approach speed)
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
                const int n = std::min<int>({static_cast<int>(s.vertexCount), B2_MAX_POLYGON_VERTICES, static_cast<int>(std::size(s.vertices))});
                if (n < 3) { return {}; }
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

    // Box2D asserts (debug) or reads garbage (release) on a stale id; the engine API is forgiving instead.
    Transform2D GetTransform(BodyId body) const override {
        if (!IsValid(body)) { return {}; }
        const b2Transform t = b2Body_GetTransform(ToB2(body));
        return Transform2D{FromB2(t.p), b2Rot_GetAngle(t.q), {1, 1}};
    }
    void SetTransform(BodyId body, Vec2 position, float angle) override {
        if (IsValid(body)) { b2Body_SetTransform(ToB2(body), ToB2(position), b2MakeRot(angle)); }
    }
    Vec2 GetLinearVelocity(BodyId body) const override { return IsValid(body) ? FromB2(b2Body_GetLinearVelocity(ToB2(body))) : Vec2{}; }
    void SetLinearVelocity(BodyId body, Vec2 v) override { if (IsValid(body)) { b2Body_SetLinearVelocity(ToB2(body), ToB2(v)); } }
    float GetAngularVelocity(BodyId body) const override { return IsValid(body) ? b2Body_GetAngularVelocity(ToB2(body)) : 0.0f; }
    void SetAngularVelocity(BodyId body, float w) override { if (IsValid(body)) { b2Body_SetAngularVelocity(ToB2(body), w); } }
    Vec2 GetVelocityAtPoint(BodyId body, Vec2 p) const override {
        return IsValid(body) ? FromB2(b2Body_GetWorldPointVelocity(ToB2(body), ToB2(p))) : Vec2{};
    }
    float GetMass(BodyId body) const override { return IsValid(body) ? b2Body_GetMass(ToB2(body)) : 0.0f; }
    float GetInertia(BodyId body) const override { return IsValid(body) ? b2Body_GetRotationalInertia(ToB2(body)) : 0.0f; }
    void SetAwake(BodyId body, bool awake) override { if (IsValid(body)) { b2Body_SetAwake(ToB2(body), awake); } }
    int AwakeBodyCount() const override { return b2World_GetAwakeBodyCount(m_world); }

    // Non-finite forces would poison the solver (NaN spreads to every touching body): reject them.
    void ApplyForce(BodyId body, Vec2 f, Vec2 p) override {
        if (IsValid(body) && Finite(f) && Finite(p)) { b2Body_ApplyForce(ToB2(body), ToB2(f), ToB2(p), true); }
    }
    void ApplyForceToCenter(BodyId body, Vec2 f) override {
        if (IsValid(body) && Finite(f)) { b2Body_ApplyForceToCenter(ToB2(body), ToB2(f), true); }
    }
    void ApplyTorque(BodyId body, float t) override { if (IsValid(body) && std::isfinite(t)) { b2Body_ApplyTorque(ToB2(body), t, true); } }
    void ApplyLinearImpulse(BodyId body, Vec2 i, Vec2 p) override {
        if (IsValid(body) && Finite(i) && Finite(p)) { b2Body_ApplyLinearImpulse(ToB2(body), ToB2(i), ToB2(p), true); }
    }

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

    void DrawDebug(DebugDraw& out) const override {
        if (!b2World_IsValid(m_world)) { return; }
        b2DebugDraw draw = b2DefaultDebugDraw();
        draw.context = &out;
        draw.drawShapes = true;
        draw.drawJoints = true;
        static constexpr auto color = [](b2HexColor c) { return Color::FromHex((std::uint32_t(c) << 8) | 0xFFu); };
        static constexpr auto place = [](b2WorldTransform t, b2Vec2 v) {
            const b2Vec2 p = b2ToVec2(t.p);
            return Vec2{p.x + t.q.c * v.x - t.q.s * v.y, p.y + t.q.s * v.x + t.q.c * v.y};
        };
        draw.DrawPolygonFcn = [](b2WorldTransform t, const b2Vec2* v, int n, b2HexColor c, void* ctx) {
            for (int i = 0; i < n; ++i) { static_cast<DebugDraw*>(ctx)->AddLine(place(t, v[i]), place(t, v[(i + 1) % n]), color(c)); }
        };
        draw.DrawSolidPolygonFcn = [](b2WorldTransform t, const b2Vec2* v, int n, float, b2HexColor c, void* ctx) {
            for (int i = 0; i < n; ++i) { static_cast<DebugDraw*>(ctx)->AddLine(place(t, v[i]), place(t, v[(i + 1) % n]), color(c)); }
        };
        draw.DrawCircleFcn = [](b2Pos p, float r, b2HexColor c, void* ctx) {
            const b2Vec2 v = b2ToVec2(p);
            static_cast<DebugDraw*>(ctx)->AddCircle({v.x, v.y}, r, color(c));
        };
        draw.DrawSolidCircleFcn = [](b2WorldTransform t, b2Vec2 center, float r, b2HexColor c, void* ctx) {
            auto* out = static_cast<DebugDraw*>(ctx);
            const Vec2 p = place(t, center);
            out->AddCircle(p, r, color(c));
            out->AddLine(p, place(t, {center.x + r, center.y}), color(c)); // shows the rotation
        };
        draw.DrawSolidCapsuleFcn = [](b2Pos a, b2Pos b, float r, b2HexColor c, void* ctx) {
            auto* out = static_cast<DebugDraw*>(ctx);
            const b2Vec2 p = b2ToVec2(a), q = b2ToVec2(b);
            out->AddCircle({p.x, p.y}, r, color(c), 12);
            out->AddCircle({q.x, q.y}, r, color(c), 12);
            out->AddLine({p.x, p.y}, {q.x, q.y}, color(c));
        };
        draw.DrawLineFcn = [](b2Pos a, b2Pos b, b2HexColor c, void* ctx) {
            const b2Vec2 p = b2ToVec2(a), q = b2ToVec2(b);
            static_cast<DebugDraw*>(ctx)->AddLine({p.x, p.y}, {q.x, q.y}, color(c));
        };
        draw.DrawTransformFcn = [](b2WorldTransform, void*) {};
        draw.DrawPointFcn = [](b2Pos p, float, b2HexColor c, void* ctx) {
            const b2Vec2 v = b2ToVec2(p);
            static_cast<DebugDraw*>(ctx)->AddCircle({v.x, v.y}, 0.05f, color(c), 6);
        };
        draw.DrawStringFcn = [](b2Pos, const char*, b2HexColor, void*) {};
        draw.DrawBoundsFcn = [](b2AABB, b2HexColor, void*) {};
        b2World_Draw(m_world, &draw);
    }

private:
    IJobSystem* m_jobs = nullptr;
    static bool Finite(Vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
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
                // Pre-solve relative normal velocity (negative = approaching), i.e. the impact speed *before*
                // the solver resolved the collision.
                float approach = 0.0f;
                for (int k = 0; k < data.manifold.pointCount; ++k) { approach = std::max(approach, -data.manifold.points[k].normalVelocity); }
                if (approach <= 0.0f) { // fall back to current relative velocity
                    const Vec2 rel = GetVelocityAtPoint(pair.bodyB, pair.point) - GetVelocityAtPoint(pair.bodyA, pair.point);
                    approach = std::max(0.0f, -rel.Dot(pair.normal));
                }
                pair.approachSpeed = approach;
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
    struct JointInfo { JointKind2D kind; float breakForce; };
    std::unordered_map<std::uint64_t, JointInfo> m_joints;
    std::vector<JointId> m_broken;
    b2BodyId m_ground = b2_nullBodyId;
    std::vector<ContactPair> m_begins, m_ends;
    std::vector<SensorPair> m_sensorBegins, m_sensorEnds;
};

} // namespace

std::unique_ptr<IPhysicsWorld> CreateDefaultPhysicsWorld() { return std::make_unique<Box2DPhysicsWorld>(); }

} // namespace macro
