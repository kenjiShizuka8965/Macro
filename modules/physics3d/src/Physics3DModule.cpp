#include "macro/physics3d/Physics3DModule.hpp"

#include "macro/core/Components.hpp"

namespace macro {

Physics3DModule::Physics3DModule(std::unique_ptr<IPhysicsWorld3D> world, PhysicsWorldDesc3D desc) : m_world(std::move(world)), m_desc(desc) {}

bool Physics3DModule::Initialize(EngineContext& ctx) {
    m_desc.jobs = ctx.jobs;
    if (!m_world || !m_world->Initialize(m_desc)) {
        ctx.log->Error("Physics", "3D physics world failed to initialise");
        return false;
    }
    ctx.services->Provide<IPhysicsWorld3D>(m_world.get(), ctx.owner);
    ctx.events->Subscribe<WorldResetEvent>([this, world = ctx.world](const WorldResetEvent&) {
        world->Each<RigidBody3D>([this](Entity, RigidBody3D& rb) { m_world->DestroyBody(rb.body); });
        m_seen.clear(), m_touching.clear(), m_inside.clear();
    }, ctx.owner);
    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Physics3D.Step", Phase::FixedUpdate, [this, moduleCtx](World& w, const FrameTime& t) mutable {
        StepAndSync(moduleCtx, w, t);
    }, ctx.owner, kStepOrder);
    return true;
}

void Physics3DModule::CollectOrphans(World& world) {
    // Bodies whose RigidBody3D (or entity) went away since the last step are destroyed, so nothing leaks.
    ++m_sweep;
    world.Each<RigidBody3D>([&](Entity, RigidBody3D& rb) {
        if (rb.body.IsValid()) { m_seen[rb.body.value] = m_sweep; }
    });
    for (auto it = m_seen.begin(); it != m_seen.end();) {
        if (it->second == m_sweep) { ++it; continue; }
        m_world->DestroyBody(BodyId{it->first});
        it = m_seen.erase(it);
    }
}

void Physics3DModule::StepAndSync(EngineContext& ctx, World& world, const FrameTime& time) {
    CollectOrphans(world);
    if (m_world->BodyCount() == 0) { return; } // 2D games pay nothing
    m_needHistory.clear();
    world.Each<RigidBody3D, Transform3D>([&](Entity e, RigidBody3D& rb, Transform3D& t) {
        if (rb.type == BodyType::Kinematic) { m_world->SetTransform(rb.body, t.position, t.rotation); }
        if (rb.type == BodyType::Static) { return; }
        // the pose before this step, for render interpolation (moving bodies only)
        if (PreviousTransform3D* p = world.Get<PreviousTransform3D>(e)) { p->position = t.position, p->rotation = t.rotation; }
        else { m_needHistory.push_back({e, PreviousTransform3D{t.position, t.rotation}}); }
    });
    for (const auto& [e, p] : m_needHistory) { world.Add<PreviousTransform3D>(e, p); } // (adding during Each would move storage)
    m_world->Step(time.fixedDeltaTime);
    // Only bodies that moved (sleeping ones don't) write back.
    for (const IPhysicsWorld3D::Moved& m : m_world->MovedBodies()) {
        if (!world.IsAlive(m.entity)) { continue; }
        if (Transform3D* t = world.Get<Transform3D>(m.entity)) {
            const RigidBody3D* rb = world.Get<RigidBody3D>(m.entity);
            if (rb && rb->type == BodyType::Dynamic) { t->position = m.position, t->rotation = m.rotation; }
        }
    }
    auto key = [](Entity a, Entity b) {
        const auto pa = a.Packed(), pb = b.Packed();
        return pa < pb ? std::pair{pa, pb} : std::pair{pb, pa};
    };
    for (const ContactPair3D& c : m_world->ContactBegins()) {
        m_touching.insert(key(c.a, c.b));
        ctx.events->Enqueue(Collision3DEnterEvent{c});
    }
    for (const ContactPair3D& c : m_world->ContactEnds()) {
        if (m_touching.erase(key(c.a, c.b))) { ctx.events->Enqueue(Collision3DExitEvent{c.a, c.b}); }
    }
    for (const SensorPair& s : m_world->SensorBegins()) {
        if (m_inside.insert({s.sensor.Packed(), s.visitor.Packed()}).second) { ctx.events->Enqueue(Trigger3DEnterEvent{s.sensor, s.visitor}); }
    }
    for (const SensorPair& s : m_world->SensorEnds()) {
        if (m_inside.erase({s.sensor.Packed(), s.visitor.Packed()})) { ctx.events->Enqueue(Trigger3DExitEvent{s.sensor, s.visitor}); }
    }
    // Destroyed entities can't report "end touch": the survivor gets its exit once.
    auto dead = [&](const std::pair<std::uint64_t, std::uint64_t>& p) {
        return !world.IsAlive(Entity::FromPacked(p.first)) || !world.IsAlive(Entity::FromPacked(p.second));
    };
    for (auto it = m_touching.begin(); it != m_touching.end();) {
        if (!dead(*it)) { ++it; continue; }
        ctx.events->Enqueue(Collision3DExitEvent{Entity::FromPacked(it->first), Entity::FromPacked(it->second)});
        it = m_touching.erase(it);
    }
    for (auto it = m_inside.begin(); it != m_inside.end();) {
        if (!dead(*it)) { ++it; continue; }
        ctx.events->Enqueue(Trigger3DExitEvent{Entity::FromPacked(it->first), Entity::FromPacked(it->second)});
        it = m_inside.erase(it);
    }
}

void Physics3DModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IPhysicsWorld3D>();
    m_seen.clear(), m_touching.clear(), m_inside.clear();
    if (m_world) { m_world->Shutdown(); }
}

} // namespace macro
