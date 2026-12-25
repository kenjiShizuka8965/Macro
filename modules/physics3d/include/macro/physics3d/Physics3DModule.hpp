#pragma once
// 3D physics module (Box3D): steps an IPhysicsWorld3D at the fixed rate and keeps RigidBody3D entities' Transform3D
// in sync - dynamic bodies write their pose after each step, kinematic bodies follow their Transform3D. Contacts
// and sensors become Collision3D / Trigger3D events (deferred like the 2D module's). Works beside PhysicsModule.
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "macro/core/Components.hpp"
#include "macro/core/Module.hpp"
#include "macro/physics3d/IPhysicsWorld3D.hpp"

namespace macro {

/// Links an entity to a 3D body (made with IPhysicsWorld3D::CreateBody, entity set in the BodyDesc3D).
struct RigidBody3D {
    BodyId body{};
    BodyType type = BodyType::Dynamic;
};

struct Collision3DEnterEvent { ContactPair3D contact; };
struct Collision3DExitEvent { Entity a{}, b{}; };
struct Trigger3DEnterEvent { Entity trigger{}, other{}; };
struct Trigger3DExitEvent { Entity trigger{}, other{}; };

class Physics3DModule final : public IModule {
public:
    static constexpr int kStepOrder = 1001; ///< right after the 2D physics step

    explicit Physics3DModule(std::unique_ptr<IPhysicsWorld3D> world = CreateBox3DPhysicsWorld(), PhysicsWorldDesc3D desc = {});
    std::string_view Name() const override { return "Physics 3D"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    IPhysicsWorld3D& WorldPhysics() noexcept { return *m_world; }

private:
    void StepAndSync(EngineContext& ctx, World& world, const FrameTime& time);
    void CollectOrphans(World& world);
    std::unique_ptr<IPhysicsWorld3D> m_world;
    PhysicsWorldDesc3D m_desc;
    std::unordered_map<std::uint64_t, std::uint32_t> m_seen; ///< body -> last sweep it had a RigidBody3D
    std::uint32_t m_sweep = 0;
    std::set<std::pair<std::uint64_t, std::uint64_t>> m_touching, m_inside;
    std::vector<std::pair<Entity, PreviousTransform3D>> m_needHistory; ///< bodies that get their first PreviousTransform3D this step
};

} // namespace macro
