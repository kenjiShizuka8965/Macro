#pragma once
// Predictive locomotion (docs/research/reports/2026-12-22-B-predictive-locomotion.md): plan the feet before they
// get there instead of reacting under them.
//
//   CharacterSpring   the character's future path: an exact critically damped spring towards the desired velocity
//                     and facing, evaluated at any future time without stepping (Holden, "Spring-It-On", 2021)
//   FootstepPlanner   where the next footfalls land on that path: whisker down-casts per footfall, snapped onto stair
//                     treads (clear of the nose and the next riser), classified (flat / slope / stairs up / stairs
//                     down / gap), with a suggested stride scale so the clip's steps land on the treads
//   Inertializer      transitions without cross-fades: the pose offset at the switch decays to zero (spring decay)
//
// FootPlacement (Procedural.hpp) reads a plan: a swinging foot lifts for its planned foothold and the hips lower for
// a step down before the stance foot leaves the upper tread. The world is read only through IAnimationProbe; the
// whiskers go out as one RaycastBatch. Units: metres, seconds, radians; y-up unless `up` says otherwise.

#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/anim/Procedural.hpp"

namespace macro::anim {

/// Spring damping from a half-life (time to cover half the distance): 4 ln 2 / halflife.
float HalflifeToDamping(float halflife);
/// Exact critically damped spring: x, v move towards `goal` (at rest there) over dt, framerate independent.
void SpringDamperExact(float& x, float& v, float goal, float halflife, float dt);
/// Exact decay of an offset (and its velocity) to zero: what inertialization runs every frame.
void DecaySpringExact(Vec3& x, Vec3& v, float halflife, float dt);

struct TrajectorySample {
    float time = 0;     ///< seconds from now
    Vec3 position, velocity;
    float yaw = 0;      ///< facing about `up` (radians; 0 = -z, positive turns left)
};

/// The character's root on the ground plane: velocity follows the desired velocity through a critically damped
/// spring (so position, velocity and acceleration are known exactly at any future time), facing follows its own.
class CharacterSpring {
public:
    Vec3 position, velocity, acceleration;
    float yaw = 0, yawVelocity = 0;
    float halflife = 0.25f;    ///< velocity response (bigger: smoother, laggier)
    float yawHalflife = 0.2f;
    void Update(Vec3 desiredVelocity, float desiredYaw, float dt);
    /// out[i] = the state at time (i + 1) * step from now (the whole array in one go, no stepping).
    void Predict(Vec3 desiredVelocity, float desiredYaw, float step, std::span<TrajectorySample> out) const;
};

enum class Terrain : std::uint8_t { Flat, Slope, StairUp, StairDown, Gap };
const char* TerrainName(Terrain t);

struct Foothold {
    Vec3 point, normal{0, 1, 0};
    float time = 0;        ///< when the foot lands (seconds from the Plan call)
    int side = 0;          ///< 0 left, 1 right
    Terrain kind = Terrain::Flat;
    bool valid = false;    ///< false: nothing to stand on (a gap) - point is where the path wanted it
    float riser = 0;       ///< stairs: the step height found here (0 elsewhere)
};

class FootstepPlanner {
public:
    struct Settings {
        float stepPeriod = 0.5f;   ///< seconds per footfall (one foot; a stride is two)
        float hipHalfWidth = 0.1f; ///< feet land this far either side of the path
        float contactLength = 0.18f; ///< heel to ball of the foot: what must be on a tread (toes may overhang)
        float treadMargin = 0.04f; ///< kept clear of a stair's nose and the next riser
        float maxStep = 0.45f;     ///< highest step / deepest drop a foot takes; more is a gap / wall
        float riserMin = 0.08f;    ///< a height jump this big (over a few cm) is a stair edge, not a slope
        float slopeNormal = 0.995f; ///< up . normal below this (about 6 degrees) = a slope
        float probeSpacing = 0.05f;///< whisker spacing along the path around each footfall
        float probeRange = 0.35f;  ///< whiskers reach this far either side of the footfall
        int footfalls = 4;         ///< planned ahead
    };
    Settings settings;
    float scale = 1.0f; ///< body size (BodyMetrics::scale): lengths in settings are for an adult

    /// Plans the next `footfalls` on `path` (CharacterSpring::Predict samples, time-ordered). `nextSide` lands
    /// first, `toNextFootfall` seconds from now; `ground` = the support height now (dot(point, up)).
    void Plan(std::span<const TrajectorySample> path, Vec3 up, const IAnimationProbe& probe, int nextSide, float toNextFootfall, float ground);
    std::span<const Foothold> Footholds() const { return m_footholds; }
    /// The first planned foothold for `side`, or null.
    const Foothold* Next(int side) const;
    /// Playback speed for the walk clip so its steps land on the planned footholds (1 = as authored; clamp in the
    /// animation graph). Uses the planned step lengths against speed * stepPeriod.
    float StrideScale() const { return m_strideScale; }
    /// Down-casts the last Plan used (cost / LOD bookkeeping).
    std::uint32_t Rays() const { return m_rays; }

private:
    std::vector<Foothold> m_footholds;
    std::vector<ProbeRay> m_whiskers;
    std::vector<std::optional<ProbeHit>> m_hits;
    float m_strideScale = 1.0f;
    std::uint32_t m_rays = 0;
};

/// Inertialized transitions for a bone set: call Transition(from, to) at the switch with the outgoing pose (and its
/// velocity, if known) and the incoming one, then Apply every frame after the incoming pose is evaluated - the
/// offset decays to zero with one half-life for every bone. One pose is evaluated per frame, never two.
class Inertializer {
public:
    float halflife = 0.1f;
    /// Offsets = from - to, per bone (translation + rotation as a scaled axis); velocities in units per second.
    void Transition(std::span<const Vec3> fromT, std::span<const Quat> fromR, std::span<const Vec3> toT, std::span<const Quat> toR,
                    std::span<const Vec3> fromTVel = {}, std::span<const Vec3> fromRVel = {});
    /// Decays the offsets by dt and adds them to the pose (local bone transforms).
    void Apply(std::span<Vec3> translation, std::span<Quat> rotation, float dt);
    bool Active() const { return m_active; }

private:
    std::vector<Vec3> m_offT, m_velT, m_offR, m_velR;
    bool m_active = false;
};

} // namespace macro::anim
