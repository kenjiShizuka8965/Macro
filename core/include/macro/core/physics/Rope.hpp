#pragma once
// Ropes and chains on the CPU for gameplay (grappling hooks, hanging lamps, towing, bridges): a particle chain solved
// with small-step XPBD (one iteration per substep, which converges like many), with
//   - stretch and bending compliance (a steel cable, a rope, a loose chain),
//   - pins that follow moving points, and two-way links to rigid bodies (the rope pulls the body back),
//   - spheres, capsules and a ground plane to collide with (with friction),
//   - tension per segment, tearing above a breaking tension, and a winch (reel in / out).
// The GPU solver in render/SoftBody.hpp is for cloth and hair at scale; this one is for a few ropes that gameplay
// reads back every frame.

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro::rope {

struct Collider {
    enum class Shape : std::uint8_t { Sphere, Capsule };
    Shape shape = Shape::Sphere;
    Vec3 a{}, b{};
    float radius = 0.5f;
};

struct Settings {
    int substeps = 12;
    Vec3 gravity{0, -9.81f, 0};
    float damping = 0.05f;          ///< velocity lost per second (air)
    float stretchCompliance = 0.0f; ///< m/N per metre of rope (0 = inextensible)
    float bendCompliance = 0.5f;    ///< 0 = a stiff rod, large = a limp chain
    float radius = 0.02f;           ///< collision thickness
    float friction = 0.4f;
    float groundY = -std::numeric_limits<float>::infinity();
    float breakTension = std::numeric_limits<float>::infinity(); ///< N; a segment pulled harder snaps
};

class Rope {
public:
    Settings settings;
    /// A rope from a to b in `segments` pieces; `slack` > 1 makes it longer than the gap (it sags).
    static Rope Between(Vec3 a, Vec3 b, int segments, float massPerMetre = 0.3f, float slack = 1.0f);

    std::size_t PointCount() const { return m_pos.size(); }
    std::span<const Vec3> Points() const { return m_pos; }
    /// Holds a point where it is told each step (index -1 = the last point).
    void Pin(int index, Vec3 position);
    void Unpin(int index);
    /// Links a point to a rigid body of `mass` kg: before each Step give the body's point and velocity there;
    /// afterwards BodyForce says what the rope does to the body (apply it at that point).
    void AttachBody(int index, float mass);
    void SetBodyPoint(int index, Vec3 position, Vec3 velocity);
    Vec3 BodyForce(int index) const;
    /// Scales every segment's rest length (winch): 0.5 = reeled in to half. Change it a little each step (a winch
    /// reels at a speed); a sudden jump yanks the load like a snapped bungee.
    void SetLengthScale(float scale);
    float RestLength() const;       ///< current total rest length
    float Length() const;           ///< current total length along the points

    void Step(float dt, std::span<const Collider> colliders = {});

    float Tension(std::size_t segment) const { return segment < m_tension.size() ? m_tension[segment] : 0.0f; } ///< N
    float MaxTension() const;
    bool Broken() const { return m_brokenAt >= 0; }
    int BrokenAt() const { return m_brokenAt; } ///< the segment that snapped first (-1 none)

private:
    int Index(int i) const { return i < 0 ? int(m_pos.size()) + i : i; }
    std::vector<Vec3> m_pos, m_prev, m_vel, m_pinTarget;
    std::vector<float> m_invMass, m_rest, m_baseRest, m_bendRest, m_tension;
    std::vector<std::uint8_t> m_pinned, m_cut;
    struct Link { int index; float mass; Vec3 velocityBefore{}, force{}; bool set = false; };
    std::vector<Link> m_links;
    float m_scale = 1.0f, m_segmentMass = 0.0f;
    int m_brokenAt = -1;
};

} // namespace macro::rope
