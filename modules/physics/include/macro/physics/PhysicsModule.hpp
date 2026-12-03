#pragma once
#include <memory>
#include <set>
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
    std::unique_ptr<IPhysicsWorld> m_world;
    PhysicsWorldDesc m_desc;
    std::set<std::pair<std::uint64_t, std::uint64_t>> m_touching; ///< packed entity pairs currently in contact
};

} // namespace macro
