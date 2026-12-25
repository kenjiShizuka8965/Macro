#pragma once
// 3D physics interface (Box3D backend), the counterpart of IPhysicsWorld for 3D games. Game code sees only these
// engine types; b3* types stay inside Box3DPhysicsWorld.cpp. Metres, seconds, kilograms; +Y up.
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "macro/core/Ecs.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/NonCopyable.hpp"
#include "macro/core/PhysicsTypes.hpp"

namespace macro {

struct BodyDesc3D {
    BodyType type = BodyType::Dynamic;
    Vec3 position{};
    Quat rotation{};
    Vec3 linearVelocity{}, angularVelocity{};
    float linearDamping = 0.0f, angularDamping = 0.05f;
    float gravityScale = 1.0f;
    bool fixedRotation = false; ///< characters: no tipping over
    bool bullet = false;        ///< continuous collision against other dynamic bodies (fast projectiles)
    Entity entity{};            ///< owner, reported back in contacts and ray hits
};

enum class ShapeKind3D : std::uint8_t { Sphere, Box, Capsule, Hull, Mesh, HeightField };

struct ShapeDesc3D {
    ShapeKind3D kind = ShapeKind3D::Box;
    Vec3 offset{};                ///< local centre (sphere, box) or first centre (capsule)
    Quat rotation{};              ///< local rotation (box)
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};
    float radius = 0.5f;          ///< sphere / capsule
    Vec3 capsuleEnd{0, 1, 0};     ///< capsule: second centre
    std::span<const Vec3> points; ///< hull: points (the convex hull of them is built); mesh: vertices
    std::span<const std::uint32_t> indices; ///< mesh: triangles (static bodies only)
    /// HeightField (static bodies; terrain): heights[x + z * countX] in metres, a grid of countX by countZ points
    /// `cellSize` apart, its corner at the body's position, x along +X, z along +Z. Cheaper than a mesh.
    std::span<const float> heights;
    int countX = 0, countZ = 0;
    float cellSize = 1.0f;
    float density = 1000.0f;      ///< kg/m^3 (water); about 7800 for steel, 500 for wood
    float friction = 0.6f, restitution = 0.0f;
    bool isSensor = false;
    CollisionFilter filter{};
};

/// Joints connect two bodies (b may be a static body for "pinned to the world"). Positions and axes are in world space
/// at creation; the joint remembers them relative to each body.
enum class JointKind3D : std::uint8_t {
    Hinge,    ///< rotation about `axis` through `anchor` (doors, wheels on an axle, levers); limit / motor / spring: angle
    Slider,   ///< translation along `axis` (pistons, elevators, drawers); limit / motor / spring: distance from the start
    Ball,     ///< rotation about `anchor` in every direction (shoulders, chains); `coneAngle` limits the swing about `axis`
    Distance, ///< keeps `anchor` (on a) and `anchorB` (on b) at `length` (ropes with limit, springs with spring on)
    Weld,     ///< glues the two bodies (stiff, or soft with spring)
    Wheel,    ///< spins about `axis`, suspension along `suspensionAxis` (spring), optional steering (motor = drive)
};

struct JointDesc3D {
    JointKind3D kind = JointKind3D::Hinge;
    BodyId a{}, b{};
    Vec3 anchor{};                     ///< world point the joint acts at (on a; Distance: a's end)
    Vec3 anchorB{};                    ///< Distance: b's end
    Vec3 axis{0, 1, 0};                ///< hinge / slide / spin axis, ball cone centre (world, normalised by the backend)
    Vec3 suspensionAxis{0, 1, 0};      ///< Wheel: the suspension's direction (usually up)
    bool collideConnected = false;
    bool enableLimit = false;
    float lower = 0, upper = 0;        ///< Hinge: radians; Slider: metres; Distance: min / max length; Wheel: suspension travel
    float coneAngle = 0;               ///< Ball: the swing limit (radians; 0 = none)
    bool enableMotor = false;
    float motorSpeed = 0;              ///< rad/s or m/s (Wheel: spin)
    float maxMotorForce = 0;           ///< N or N m
    bool enableSpring = false;
    float hertz = 0, dampingRatio = 0.7f; ///< spring stiffness as a frequency (Weld: softness; Wheel: suspension)
    float length = 0;                  ///< Distance: rest length (0: the distance at creation)
    float breakForce = 0;              ///< N: past it the joint breaks (BrokenJoints); 0 = never
};

struct RayHit3D {
    Entity entity{};
    BodyId body{};
    ShapeId shape{};
    Vec3 point{}, normal{};
    float fraction = 0.0f;
};

/// A capsule for character movers, relative to an origin (two sphere centres + radius).
struct MoverCapsule3D { Vec3 a{}, b{0, 1, 0}; float radius = 0.3f; };
/// A plane the mover touches (CollideMover), relative to the same origin: moving the mover by delta keeps it clear
/// while dot(normal, delta) >= offset. pushLimit / push / clip are for SolveMoverPlanes.
struct MoverPlane3D {
    Vec3 normal{0, 1, 0};
    float offset = 0;
    BodyId body{};
    float pushLimit = 3.0e38f; ///< lower: soft (other characters)
    float push = 0;            ///< filled by SolveMoverPlanes
    bool clip = true;          ///< ClipMoverVelocity uses it
};

struct ContactPair3D {
    Entity a{}, b{};
    BodyId bodyA{}, bodyB{};
    Vec3 point{}, normal{}; ///< begin events: first manifold point, normal from A to B
    float approachSpeed = 0.0f;
};

struct PhysicsWorldDesc3D {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    int subSteps = 4;
    IJobSystem* jobs = nullptr;
    int threads = 1; ///< as PhysicsWorldDesc::threads
};

class IPhysicsWorld3D : public NonCopyable {
public:
    virtual ~IPhysicsWorld3D() = default;
    virtual bool Initialize(const PhysicsWorldDesc3D& desc) = 0;
    virtual void Shutdown() = 0;
    virtual void Step(float fixedDeltaTime) = 0;
    virtual void SetGravity(Vec3 gravity) = 0;

    virtual BodyId CreateBody(const BodyDesc3D& desc) = 0;
    virtual void DestroyBody(BodyId body) = 0;
    virtual bool IsValid(BodyId body) const = 0;
    virtual ShapeId AddShape(BodyId body, const ShapeDesc3D& shape) = 0;
    virtual std::size_t BodyCount() const = 0;

    virtual Vec3 GetPosition(BodyId body) const = 0;
    virtual Quat GetRotation(BodyId body) const = 0;
    virtual void SetTransform(BodyId body, Vec3 position, Quat rotation) = 0;
    virtual Vec3 GetLinearVelocity(BodyId body) const = 0;
    virtual void SetLinearVelocity(BodyId body, Vec3 velocity) = 0;
    virtual Vec3 GetAngularVelocity(BodyId body) const = 0;
    virtual void SetAngularVelocity(BodyId body, Vec3 velocity) = 0;
    virtual float GetMass(BodyId body) const = 0;
    virtual bool IsAwake(BodyId body) const = 0;

    virtual void ApplyForceToCenter(BodyId body, Vec3 force) = 0;
    virtual void ApplyTorque(BodyId body, Vec3 torque) = 0;
    virtual void ApplyLinearImpulseToCenter(BodyId body, Vec3 impulse) = 0;

    // Joints (backends without them return an invalid id).
    virtual JointId CreateJoint(const JointDesc3D& desc) { (void)desc; return {}; }
    virtual void DestroyJoint(JointId joint) { (void)joint; }
    virtual bool IsValid(JointId joint) const { (void)joint; return false; }
    /// Hinge: angle (rad); Slider: translation (m); Distance: current length; Wheel: suspension travel.
    virtual float GetJointValue(JointId joint) const { (void)joint; return 0; }
    /// The force the joint applied in the last step (N): what breaking compares with.
    virtual Vec3 GetJointForce(JointId joint) const { (void)joint; return {}; }
    virtual void SetJointMotor(JointId joint, bool enable, float speed, float maxForce) { (void)joint, (void)enable, (void)speed, (void)maxForce; }
    /// Wheel: the steering angle (rad) the steering spring turns towards.
    virtual void SetWheelSteering(JointId joint, float angle) { (void)joint, (void)angle; }
    /// Joints that broke in the last Step (already destroyed).
    virtual std::span<const JointId> BrokenJoints() const { return {}; }
    virtual std::size_t JointCount() const { return 0; }

    virtual std::optional<RayHit3D> RayCast(Vec3 origin, Vec3 translation, const CollisionFilter& filter) const = 0;
    /// Sweeps a mover capsule (relative to origin) by translation; returns the fraction that is free (1 = no hit).
    /// Sensors are ignored. Backends without it never hit.
    virtual float CastMover(Vec3 origin, const MoverCapsule3D& mover, Vec3 translation, const CollisionFilter& filter) const {
        (void)origin, (void)mover, (void)translation, (void)filter;
        return 1.0f;
    }
    /// The planes of everything the mover capsule touches or overlaps (relative to origin), appended to out.
    virtual void CollideMover(Vec3 origin, const MoverCapsule3D& mover, const CollisionFilter& filter, std::vector<MoverPlane3D>& out) const {
        (void)origin, (void)mover, (void)filter, (void)out;
    }

    /// Bodies that moved in the last Step (asleep bodies don't): the module syncs only these to Transform3D.
    struct Moved { BodyId body; Entity entity; Vec3 position; Quat rotation; };
    virtual std::span<const Moved> MovedBodies() const = 0;
    virtual std::span<const ContactPair3D> ContactBegins() const = 0;
    virtual std::span<const ContactPair3D> ContactEnds() const = 0;
    virtual std::span<const SensorPair> SensorBegins() const = 0;
    virtual std::span<const SensorPair> SensorEnds() const = 0;
};

std::unique_ptr<IPhysicsWorld3D> CreateBox3DPhysicsWorld();

} // namespace macro
