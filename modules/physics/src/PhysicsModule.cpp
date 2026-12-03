#include "macro/physics/PhysicsModule.hpp"
#include "macro/core/Components.hpp"
#include "macro/physics/PhysicsComponents.hpp"

namespace macro {

PhysicsModule::PhysicsModule(std::unique_ptr<IPhysicsWorld> world, PhysicsWorldDesc desc) : m_world(std::move(world)), m_desc(desc) {}

bool PhysicsModule::Initialize(EngineContext& ctx) {
    if (!m_world || !m_world->Initialize(m_desc)) {
        ctx.log->Error("Physics", "Physics world failed to initialise");
        return false;
    }
    ctx.services->Provide<IPhysicsWorld>(m_world.get(), ctx.owner);
    // Bodies live in the backend, not in the World: release them when the World is wiped.
    ctx.events->Subscribe<WorldResetEvent>([this, world = ctx.world](const WorldResetEvent&) {
        world->Each<RigidBody>([this](Entity, RigidBody& rb) { m_world->DestroyBody(rb.body); });
        m_touching.clear();
    }, ctx.owner);
    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Physics.Step", Phase::FixedUpdate, [this, moduleCtx](World& w, const FrameTime& t) mutable {
        StepAndSync(moduleCtx, w, t);
    }, ctx.owner, kStepOrder);
    return true;
}

void PhysicsModule::StepAndSync(EngineContext& ctx, World& world, const FrameTime& time) {
    // 1. Kinematic bodies follow their Transform (gameplay-driven).
    world.Each<RigidBody, Transform>([&](Entity, RigidBody& rb, Transform& t) {
        if (rb.type == BodyType::Kinematic && m_world->IsValid(rb.body)) {
            m_world->SetTransform(rb.body, t.local.position, t.local.rotation);
        }
    });

    // 2. Simulate.
    m_world->Step(time.fixedDeltaTime);

    // 3. Dynamic bodies write their pose back into the ECS.
    world.Each<RigidBody, Transform>([&](Entity, RigidBody& rb, Transform& t) {
        if (rb.type == BodyType::Dynamic && m_world->IsValid(rb.body)) {
            const Transform2D pose = m_world->GetTransform(rb.body);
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
    for (const auto& [a, b] : m_touching) {
        ctx.events->Enqueue(CollisionStayEvent{Entity::FromPacked(a), Entity::FromPacked(b)});
    }
    for (const SensorPair& s : m_world->SensorBegins()) { ctx.events->Enqueue(TriggerEnterEvent{s.sensor, s.visitor}); }
    for (const SensorPair& s : m_world->SensorEnds()) { ctx.events->Enqueue(TriggerExitEvent{s.sensor, s.visitor}); }
}

void PhysicsModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IPhysicsWorld>();
    m_touching.clear();
    if (m_world) { m_world->Shutdown(); }
}

} // namespace macro
