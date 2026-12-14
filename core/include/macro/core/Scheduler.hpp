#pragma once
#include <string_view>
// Frame phases and the system scheduler.
//
// Frame:   Input -> [FixedUpdate x N] -> Update -> LateUpdate -> Render
// FixedUpdate runs at a constant rate (default 120 Hz) using an accumulator, so physics and
// gameplay are frame-rate independent and deterministic; Render receives an interpolation alpha.
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <vector>
#include "macro/core/Events.hpp"

namespace macro {

/// The profiler label ("system: Name") of the system running on this thread, empty outside systems. Lets
/// subsystems say who asked for work (the renderer counts each system's draws).
std::string_view CurrentSystemLabel() noexcept;

class FrameProfiler;

class World;

enum class Phase : std::uint8_t { Input, FixedUpdate, Update, LateUpdate, Render, Count };

struct FrameTime {
    double elapsed = 0.0;        ///< seconds since engine start (scaled)
    float deltaTime = 0.0f;      ///< variable step for Update/LateUpdate/Render (scaled by timeScale)
    float unscaledDeltaTime = 0.0f; ///< real seconds this frame (UI, FPS counters; keeps running while paused)
    float fixedDeltaTime = 1.0f / 120.0f;
    float interpolation = 0.0f;  ///< 0..1 progress between the last two fixed steps (for rendering)
    std::uint64_t frame = 0;
    std::uint64_t fixedStep = 0;
    /// steady_clock seconds (since its epoch) just before this frame's input was polled: the start of the
    /// input -> screen / speaker latency the render and audio modules measure.
    double inputSeconds = 0.0;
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
    /// Times every system run ("system: <name>") into the profiler; null stops it.
    void SetProfiler(FrameProfiler* profiler) noexcept { m_profiler = profiler; }

private:
    struct Entry {
        SystemId id;
        std::string name;
        Phase phase;
        std::shared_ptr<SystemFn> fn; // shared: Run() keeps it alive while systems add/remove systems
        std::shared_ptr<const std::string> label; // "system: <name>" for the profiler (alive while it runs)
        OwnerId owner;
        int order;
        bool enabled = true;
    };
    struct Run_ { SystemId id; std::shared_ptr<SystemFn> fn; std::shared_ptr<const std::string> label; };
    std::vector<Run_> m_runList; // reused buffer (no per-frame allocation)
    FrameProfiler* m_profiler = nullptr;
    std::vector<Entry> m_systems;
    std::uint32_t m_nextId = 1;
    bool m_dirtyOrder = false;
};

} // namespace macro
