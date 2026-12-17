#include "macro/physics/PhysicsModule.hpp"
#include "macro/core/Components.hpp"
#include "macro/physics/PhysicsComponents.hpp"

namespace macro {

PhysicsModule::PhysicsModule(std::unique_ptr<IPhysicsWorld> world, PhysicsWorldDesc desc) : m_world(std::move(world)), m_desc(desc) {}

bool PhysicsModule::Initialize(EngineContext& ctx) {
    m_desc.jobs = ctx.jobs; // solver threads (inline job system = single-threaded Box2D)
    if (ctx.config && ctx.config->physicsThreads >= 0) { m_desc.threads = ctx.config->physicsThreads; }
    if (!m_world || !m_world->Initialize(m_desc)) {
        ctx.log->Error("Physics", "Physics world failed to initialise");
        return false;
    }
    ctx.services->Provide<IPhysicsWorld>(m_world.get(), ctx.owner);
    // Bodies live in the backend, not in the World: release them when the World is wiped.
    ctx.events->Subscribe<WorldResetEvent>([this, world = ctx.world](const WorldResetEvent&) {
        world->Each<RigidBody>([this](Entity, RigidBody& rb) { m_world->DestroyBody(rb.body); });
        m_touching.clear();
        m_inside.clear();
        m_owned.clear();
        m_seen.clear();
    }, ctx.owner);
    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Physics.Step", Phase::FixedUpdate, [this, moduleCtx](World& w, const FrameTime& t) mutable {
        StepAndSync(moduleCtx, w, t);
    }, ctx.owner, kStepOrder);
    // Visualiser: shape outlines once per frame while it is on.
    if (DebugDraw* debug = ctx.debugDraw) {
        ctx.scheduler->Add("Physics.DebugDraw", Phase::LateUpdate, [this, debug](World&, const FrameTime&) {
            if (debug->enabled) { m_world->DrawDebug(*debug); }
        }, ctx.owner);
    }
    return true;
}

void PhysicsModule::CollectOrphans(World& world) {
    ++m_sweepGeneration;
    world.Each<RigidBody>([&](Entity e, RigidBody& rb) {
        if (!rb.body.IsValid()) { return; }
        m_owned[rb.body.value] = e.Packed();
        m_seen[rb.body.value] = m_sweepGeneration;
    });
    for (auto it = m_owned.begin(); it != m_owned.end();) {
        const auto seen = m_seen.find(it->first);
        if (seen != m_seen.end() && seen->second == m_sweepGeneration) { ++it; continue; }
        const BodyId body{it->first};
        if (m_world->IsValid(body)) { m_world->DestroyBody(body); }
        if (seen != m_seen.end()) { m_seen.erase(seen); }
        it = m_owned.erase(it);
    }
}

void PhysicsModule::StepAndSync(EngineContext& ctx, World& world, const FrameTime& time) {
    // 0. Release bodies of destroyed entities / removed RigidBody components.
    CollectOrphans(world);

    // 1. Kinematic bodies follow their Transform (gameplay-driven).
    world.Each<RigidBody, Transform>([&](Entity, RigidBody& rb, Transform& t) {
        if (rb.type == BodyType::Kinematic && m_world->IsValid(rb.body)) {
            m_world->SetTransform(rb.body, t.local.position, t.local.rotation);
        }
    });

    // 2. Simulate.
    m_world->Step(time.fixedDeltaTime);

    // 3. Dynamic bodies write their pose back into the ECS. Transform::local is relative to Parent, so a body with
    // a parent must write its local pose (the inverse parent world x body world pose) - the world pose written
    // directly would get the parent's transform applied a second time by the scene graph. The parent's cached
    // WorldTransform is the previous frame's (the scene graph runs after physics); the next transform pass
    // reconciles it, as in Unity's rigidbody-in-hierarchy handling.
    world.Each<RigidBody, Transform>([&](Entity e, RigidBody& rb, Transform& t) {
        if (rb.type != BodyType::Dynamic || !m_world->IsValid(rb.body)) { return; }
        const Transform2D pose = m_world->GetTransform(rb.body);
        const Parent* p = world.Get<Parent>(e);
        const WorldTransform* pw = p && world.IsAlive(p->entity) ? world.Get<WorldTransform>(p->entity) : nullptr;
        if (pw) {
            t.local.position = pw->value.InverseTransformPoint(pose.position);
            t.local.rotation = pose.rotation - pw->value.rotation;
        } else {
            t.local.position = pose.position;
            t.local.rotation = pose.rotation;
        }
    });

    // 4. Collision events (deferred: delivered after this phase, never re-entrantly inside the step).
    auto key = [](Entity a, Entity b) {
        const auto pa = a.Packed(), pb = b.Packed();
        return pa < pb ? std::pair{pa, pb} : std::pair{pb, pa};
    };
    for (const ContactPair& c : m_world->ContactBegins()) {
        m_touching.insert(key(c.a, c.b));
        ctx.events->Enqueue(CollisionEnterEvent{c});
    }
    for (const ContactPair& c : m_world->ContactEnds()) {
        m_touching.erase(key(c.a, c.b));
        ctx.events->Enqueue(CollisionExitEvent{c.a, c.b});
    }
    // A destroyed entity's body is gone, so Box2D cannot report the "end touch" with it. The survivor still gets its
    // CollisionExit (as in Unity's OnCollisionExit), exactly once; the pair is then forgotten.
    auto dead = [&](const std::pair<std::uint64_t, std::uint64_t>& pair) {
        return !world.IsAlive(Entity::FromPacked(pair.first)) || !world.IsAlive(Entity::FromPacked(pair.second));
    };
    for (auto it = m_touching.begin(); it != m_touching.end();) {
        if (!dead(*it)) { ++it; continue; }
        ctx.events->Enqueue(CollisionExitEvent{Entity::FromPacked(it->first), Entity::FromPacked(it->second)});
        it = m_touching.erase(it);
    }
    for (const auto& [a, b] : m_touching) {
        ctx.events->Enqueue(CollisionStayEvent{Entity::FromPacked(a), Entity::FromPacked(b)});
    }
    // Sensors: (trigger, visitor) pairs, ordered, with the same rule for destroyed entities.
    for (const SensorPair& s : m_world->SensorBegins()) {
        if (m_inside.insert({s.sensor.Packed(), s.visitor.Packed()}).second) { ctx.events->Enqueue(TriggerEnterEvent{s.sensor, s.visitor}); }
    }
    for (const SensorPair& s : m_world->SensorEnds()) {
        if (m_inside.erase({s.sensor.Packed(), s.visitor.Packed()}) > 0) { ctx.events->Enqueue(TriggerExitEvent{s.sensor, s.visitor}); }
    }
    for (auto it = m_inside.begin(); it != m_inside.end();) {
        if (!dead(*it)) { ++it; continue; }
        ctx.events->Enqueue(TriggerExitEvent{Entity::FromPacked(it->first), Entity::FromPacked(it->second)});
        it = m_inside.erase(it);
    }
}

void PhysicsModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IPhysicsWorld>();
    m_touching.clear();
    m_inside.clear();
    m_owned.clear();
    m_seen.clear();
    if (m_world) { m_world->Shutdown(); }
}

} // namespace macro
