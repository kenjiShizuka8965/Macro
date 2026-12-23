#pragma once
// Exact critically damped springs and inertialization (Holden, "Spring-It-On", 2021; Bollo, GDC 2018): transitions
// without cross-fades - at the switch the pose offset (and its velocity) is captured and decays to zero while only
// the new pose is evaluated. Used by StateMachine transitions (AnimGraph.hpp) and the locomotion planner.

#include <span>
#include <vector>

#include "macro/core/anim/Pose.hpp"

namespace macro::anim {

/// Spring damping from a half-life (time to cover half the distance): 4 ln 2 / halflife.
float HalflifeToDamping(float halflife);
/// Rotation <-> scaled axis (angle times unit axis), the short way round: offsets between rotations add and decay.
Vec3 QuatToScaledAxis(Quat q);
Quat ScaledAxisToQuat(Vec3 v);
/// Exact critically damped spring: x, v move towards `goal` (at rest there) over dt, framerate independent.
void SpringDamperExact(float& x, float& v, float goal, float halflife, float dt);
/// Exact decay of an offset (and its velocity) to zero: what inertialization runs every frame.
void DecaySpringExact(Vec3& x, Vec3& v, float halflife, float dt);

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
    /// Whole poses: `from` = what was shown last frame, `fromPrevious` (optional) the frame before, dt apart - for
    /// the outgoing velocity (without it the offset starts at rest).
    void Transition(const Pose& from, const Pose& to, const Pose* fromPrevious = nullptr, float dt = 0);
    void Apply(Pose& pose, float dt);
    bool Active() const { return m_active; }

private:
    std::vector<Vec3> m_offT, m_velT, m_offR, m_velR;
    bool m_active = false;
};

} // namespace macro::anim
