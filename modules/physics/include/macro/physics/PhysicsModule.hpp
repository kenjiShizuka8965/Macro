#pragma once
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>
#include "macro/core/Module.hpp"
#include "macro/physics/IPhysicsWorld.hpp"

namespace macro {

/// Owns the physics backend; publishes IPhysicsWorld; runs the FixedUpdate physics step
/// (late, after gameplay forces), synchronises Transforms and dispatches collision events.
class PhysicsModule final : public IModule {
public:
    static constexpr int kStepOrder = 1000; ///< gameplay FixedUpdate systems should use lower orders

    PhysicsModule(std::unique_ptr<IPhysicsWorld> world, PhysicsWorldDesc desc = {});
    std::string_view Name() const override { return "Physics"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    void StepAndSync(EngineContext& ctx, World& world, const FrameTime& time);
    /// Releases bodies whose RigidBody (or entity) disappeared since the last step, so destroying
    /// an entity never leaks its backend body. Bodies never attached to a RigidBody are untouched.
    void CollectOrphans(World& world);
    std::unique_ptr<IPhysicsWorld> m_world;
    PhysicsWorldDesc m_desc;
    std::unordered_map<std::uint64_t, std::uint64_t> m_owned; ///< body id -> packed entity (seen in a RigidBody)
    std::uint32_t m_sweepGeneration = 0;
    std::unordered_map<std::uint64_t, std::uint32_t> m_seen;   ///< body id -> last sweep it was found in
    std::set<std::pair<std::uint64_t, std::uint64_t>> m_touching; ///< packed entity pairs currently in contact
    std::set<std::pair<std::uint64_t, std::uint64_t>> m_inside;   ///< (trigger, visitor) pairs currently overlapping
};

} // namespace macro
