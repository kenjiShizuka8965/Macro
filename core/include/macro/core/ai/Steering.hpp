#pragma once
// Steering behaviours (Reynolds) and crowd avoidance (ORCA, the RVO2 algorithm), in 2D: games on a ground plane use
// x and z. Each behaviour returns a steering force (an acceleration); blend several (weighted, or by priority with a
// force budget), then Integrate. For crowds, Crowd steps every agent with ORCA: each picks the velocity closest to
// the one it wants that cannot hit a neighbour within the time horizon (reciprocal: both sides take half the effort).

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "macro/core/Math.hpp"

namespace macro::ai {

struct Mover {
    Vec2 position{}, velocity{};
    float maxSpeed = 4.0f;  ///< m/s
    float maxForce = 12.0f; ///< m/s^2 (steering acceleration; behaviours aim to reach their velocity in ~0.1 s)
    float radius = 0.4f;
};

Vec2 Seek(const Mover& m, Vec2 target);
Vec2 Flee(const Mover& m, Vec2 threat, float panicDistance = std::numeric_limits<float>::infinity());
/// Seek that slows inside `slowRadius` and stops at the target.
Vec2 Arrive(const Mover& m, Vec2 target, float slowRadius);
/// Seek / flee the quarry's predicted position (prediction capped at maxPrediction seconds).
Vec2 Pursue(const Mover& m, const Mover& quarry, float maxPrediction = 2.0f);
Vec2 Evade(const Mover& m, const Mover& threat, float maxPrediction = 2.0f);

struct WanderState { float angle = 0.0f; std::uint32_t seed = 1; };
/// A target on a circle ahead that drifts randomly (jitter: radians per second): smooth aimless motion.
Vec2 Wander(const Mover& m, WanderState& state, float dt, float distance = 2.0f, float radius = 1.0f, float jitter = 3.0f);

struct PathFollow { std::size_t next = 0; bool loop = false; bool finished = false; };
/// Seeks each waypoint in turn (advancing within reachRadius); arrives at the last one unless looping.
Vec2 FollowPath(const Mover& m, std::span<const Vec2> path, PathFollow& state, float reachRadius = 0.5f, float slowRadius = 2.0f);

struct Circle { Vec2 centre{}; float radius = 0.5f; };
struct Segment { Vec2 a{}, b{}; };
/// Steers sideways around the nearest circle the mover would hit within lookAhead seconds.
Vec2 AvoidObstacles(const Mover& m, std::span<const Circle> obstacles, float lookAhead = 1.0f);
/// Feelers ahead and to the sides; pushes away from walls they cross.
Vec2 AvoidWalls(const Mover& m, std::span<const Segment> walls, float lookAhead = 1.0f);

// flocking: neighbours within `radius` (the mover itself, if present in the list, is skipped)
Vec2 Separation(const Mover& m, std::span<const Mover> neighbours, float radius);
Vec2 Alignment(const Mover& m, std::span<const Mover> neighbours, float radius);
Vec2 Cohesion(const Mover& m, std::span<const Mover> neighbours, float radius);

/// Combines forces. Weighted: the weighted sum. Prioritised: higher priority first, each taking what is left of the
/// force budget (avoidance before wandering: a crowded mover still dodges).
class SteeringBlend {
public:
    void Add(Vec2 force, float weight = 1.0f, int priority = 0) { m_items.push_back({force * weight, priority}); }
    Vec2 Weighted(float maxForce) const;
    Vec2 Prioritised(float maxForce) const;
    void Clear() { m_items.clear(); }

private:
    struct Item { Vec2 force; int priority; };
    std::vector<Item> m_items;
};

/// Applies the force (clamped to maxForce) for dt and clamps the speed.
void Integrate(Mover& m, Vec2 force, float dt);

// --- crowds -----------------------------------------------------------------------------------------------------------
/// Uniform-grid neighbour lookup (rebuilt every step: O(n)).
class NeighbourGrid {
public:
    void Build(std::span<const Vec2> positions, float cellSize);
    /// Indices within `radius` of `p`, nearest first, at most `max` (excluding `skip`).
    void Query(Vec2 p, float radius, std::size_t max, std::size_t skip, std::vector<std::uint32_t>& out) const;

private:
    std::uint32_t Bucket(int cx, int cy) const;
    float m_cell = 1.0f;
    std::uint32_t m_mask = 0;
    std::vector<std::uint32_t> m_head, m_next;
    std::vector<Vec2> m_positions;
};

struct CrowdAgent {
    Vec2 position{}, velocity{};
    Vec2 preferred{};       ///< the velocity it wants (towards its goal, from steering, a path or a flow field)
    float radius = 0.4f;
    float maxSpeed = 2.0f;
};

/// The ORCA lines for one agent against its neighbours, solved by RVO2's three linear programs.
Vec2 OrcaVelocity(const CrowdAgent& self, std::span<const CrowdAgent> all, std::span<const std::uint32_t> neighbours, float timeHorizon, float dt);

class Crowd {
public:
    std::vector<CrowdAgent> agents;
    float timeHorizon = 2.0f;     ///< seconds ahead to guarantee no collisions
    float neighbourDistance = 5.0f;
    std::size_t maxNeighbours = 10;
    float symmetryBreak = 0.02f;  ///< small deterministic nudge of preferred velocities (0: off)
    /// New velocities for every agent (from `preferred`), then positions advance by dt.
    void Step(float dt);

private:
    NeighbourGrid m_grid;
    std::vector<Vec2> m_positions, m_newVelocity;
    std::vector<std::uint32_t> m_near;
    std::uint32_t m_seed = 12345;
};

} // namespace macro::ai
