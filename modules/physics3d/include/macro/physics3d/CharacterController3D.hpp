#pragma once
// Game-feel layer over IPhysicsWorld3D: a kinematic capsule character (collide-and-slide with the backend's mover
// queries - Box3D's CastMover / CollideMover, the Box2D v3.1 "mover" design), with the things that make movement
// feel right rather than physical:
//
//   - acceleration / deceleration on the ground and (weaker) in the air, so stopping and turning have weight
//   - walkable slopes up to maxSlope; steeper ones act as walls while grounded, and slide you down in the air
//   - step-up onto ledges up to stepHeight, ground snapping down slopes and stairs (no hopping)
//   - coyote time (jump a moment after walking off a ledge) and jump buffering (press slightly before landing)
//   - variable jump height (release early to cut the jump), heavier falls, terminal velocity
//   - riding moving platforms (the ground body's velocity is added), pushing dynamic bodies out of the way
//
// Backend-agnostic: only uses the IPhysicsWorld3D interface. Call Update at the fixed step.
#include "macro/physics3d/IPhysicsWorld3D.hpp"

namespace macro {

struct CharacterDesc3D {
    float radius = 0.3f, height = 1.8f; ///< capsule: total height including both caps
    float maxSlopeDegrees = 50.0f;
    float stepHeight = 0.35f;
    float walkSpeed = 5.0f;             ///< m/s at full stick
    float groundAcceleration = 60.0f, groundDeceleration = 70.0f, airAcceleration = 15.0f; ///< m/s^2
    float jumpHeight = 1.2f;            ///< metres at full press
    float coyoteTime = 0.1f, jumpBuffer = 0.12f; ///< seconds
    float jumpCut = 0.5f;               ///< upward speed kept when the button is released early
    float gravity = 9.81f, fallGravityScale = 1.8f, maxFallSpeed = 40.0f;
    float snapDistance = 0.3f;          ///< ground snapping reach while walking
    float pushStrength = 1.0f;          ///< 0: dynamic bodies block like walls
    float mass = 80.0f;                 ///< for pushing dynamic bodies
    CollisionFilter filter{};
};

struct CharacterInput3D {
    Vec3 move{};          ///< world-space wish direction on the ground plane (length <= 1)
    bool jumpPressed = false, jumpHeld = false;
};

class CharacterController3D {
public:
    CharacterController3D(IPhysicsWorld3D& world, const CharacterDesc3D& desc, Vec3 feet);
    void Update(const CharacterInput3D& input, float dt);
    void Teleport(Vec3 feet) { m_feet = feet, m_velocity = {}, m_grounded = false; }

    Vec3 Feet() const { return m_feet; }
    Vec3 Velocity() const { return m_velocity; }
    bool Grounded() const { return m_grounded; }
    Vec3 GroundNormal() const { return m_groundNormal; }
    BodyId Ground() const { return m_ground; }
    bool Jumped() const { return m_jumped; }   ///< this update
    bool Landed() const { return m_landed; }   ///< this update
    CharacterDesc3D& Desc() { return m_desc; }

private:
    MoverCapsule3D Capsule() const;
    Vec3 Slide(Vec3 delta, bool grounded); ///< collide-and-slide by delta; returns the displacement done
    bool ProbeGround(float reach, float& distance, Vec3& normal, BodyId& body, float* surfaceY = nullptr) const;

    IPhysicsWorld3D* m_world;
    CharacterDesc3D m_desc;
    Vec3 m_feet{}, m_velocity{}, m_groundNormal{0, 1, 0};
    BodyId m_ground{};
    bool m_grounded = false, m_jumped = false, m_landed = false, m_rising = false;
    float m_coyote = 0, m_buffer = 0;
    std::vector<MoverPlane3D> m_planes;
};

/// Gauss-Seidel push-out of a mover against planes (Box2D v3.1 b2SolvePlanes): the translation closest to target
/// that clears them. Fills each plane's push.
Vec3 SolveMoverPlanes(Vec3 target, std::span<MoverPlane3D> planes);
/// Removes the velocity going into the planes that pushed (push > 0, clip).
Vec3 ClipMoverVelocity(Vec3 velocity, std::span<const MoverPlane3D> planes);

} // namespace macro
