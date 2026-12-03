#pragma once
// Frame phases and the system scheduler.
//
// Frame:   Input -> [FixedUpdate x N] -> Update -> LateUpdate -> Render
// FixedUpdate runs at a constant rate (default 120 Hz) using an accumulator, so physics and
// gameplay are frame-rate independent and deterministic; Render receives an interpolation alpha.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "macro/core/Events.hpp"

namespace macro {

class World;

enum class Phase : std::uint8_t { Input, FixedUpdate, Update, LateUpdate, Render, Count };

struct FrameTime {
    double elapsed = 0.0;        ///< seconds since engine start (scaled)
    float deltaTime = 0.0f;      ///< variable step for Update/LateUpdate/Render
    float fixedDeltaTime = 1.0f / 120.0f;
    float interpolation = 0.0f;  ///< 0..1 progress between the last two fixed steps (for rendering)
    std::uint64_t frame = 0;
    std::uint64_t fixedStep = 0;
};

using SystemFn = std::function<void(World&, const FrameTime&)>;

struct SystemId {
    std::uint32_t value = 0;
    constexpr bool operator==(const SystemId&) const noexcept = default;
};

class SystemScheduler {
public:
    /// Lower `order` runs first within a phase.
    SystemId Add(std::string name, Phase phase, SystemFn fn, OwnerId owner = kEngineOwner, int order = 0);
    void Remove(SystemId id);
    void RemoveOwner(OwnerId owner);
    void Run(Phase phase, World& world, const FrameTime& time);
    void SetEnabled(SystemId id, bool enabled);

    struct Info { SystemId id; std::string name; Phase phase; OwnerId owner; int order; bool enabled; };
    std::vector<Info> List() const;

private:
    struct Entry { SystemId id; std::string name; Phase phase; SystemFn fn; OwnerId owner; int order; bool enabled = true; };
    std::vector<Entry> m_systems;
    std::uint32_t m_nextId = 1;
    bool m_dirtyOrder = false;
};

} // namespace macro
