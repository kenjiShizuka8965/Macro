#pragma once
// Physics module public interface. Game code sees only these engine types; the backend
// (Box2DPhysicsWorld) keeps every b2* type inside its .cpp file, so the physics library can be
// replaced (or a purpose-built solver added) without touching game code.
#include "macro/core/JobSystem.hpp"
#include "macro/core/NonCopyable.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#include "macro/core/DebugDraw.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/Math.hpp"
#include "macro/core/PhysicsTypes.hpp"

namespace macro {

struct BodyDesc {
    BodyType type = BodyType::Dynamic;
    Vec2 position{};
    float angle = 0.0f;
    Vec2 linearVelocity{};
    float angularVelocity = 0.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    float gravityScale = 1.0f;
    bool fixedRotation = false;
    bool bullet = false;  ///< continuous collision against dynamic bodies
    Entity entity{};      ///< owner entity, reported back in contacts and ray hits
};

enum class ShapeKind : std::uint8_t { Circle, Box, Polygon, Capsule };

struct ShapeDesc {
    ShapeKind kind = ShapeKind::Box;
    Vec2 offset{};               ///< local centre (circle/box/capsule start)
    float radius = 0.5f;         ///< circle/capsule radius, polygon rounding
    Vec2 halfExtents{0.5f, 0.5f};
    float angle = 0.0f;          ///< local rotation (box)
    Vec2 capsuleEnd{};           ///< second centre (capsule)
    std::array<Vec2, 8> vertices{};
    std::uint8_t vertexCount = 0;
    float density = 1.0f;
    float friction = 0.6f;
    float restitution = 0.0f;
    bool isSensor = false;       ///< trigger volume: reports overlaps, no collision response
    CollisionFilter filter{};
};

/// Joints between two bodies (b invalid: pinned to the world). Points are world positions at creation.
enum class JointKind2D : std::uint8_t {
    Hinge,    ///< rotation about `anchor` (wheels, doors, ragdoll limbs); limit / motor / spring: angle
    Slider,   ///< translation along `axis` (pistons, lifts); limit / motor / spring: distance
    Distance, ///< `anchor` (on a) and `anchorB` (on b) kept at `length` (ropes with limit, springs)
    Weld,     ///< glued (soft with spring)
    Wheel,    ///< free spin with suspension along `axis` (a car's wheel; motor = drive)
};

struct JointDesc2D {
    JointKind2D kind = JointKind2D::Hinge;
    BodyId a{}, b{};
    Vec2 anchor{}, anchorB{};
    Vec2 axis{0, 1};          ///< Slider: direction; Wheel: suspension direction
    bool collideConnected = false;
    bool enableLimit = false;
    float lower = 0, upper = 0;
    bool enableMotor = false;
    float motorSpeed = 0, maxMotorForce = 0;
    bool enableSpring = false;
    float hertz = 0, dampingRatio = 0.7f;
    float length = 0;         ///< Distance: rest length (0: the distance at creation)
    float breakForce = 0;     ///< N; 0 = never breaks
};

struct RayHit {
    Entity entity{};
    BodyId body{};
    ShapeId shape{};
    Vec2 point{};
    Vec2 normal{};
    float fraction = 0.0f;
};

struct ContactPair {
    Entity a{}, b{};
    BodyId bodyA{}, bodyB{};
    Vec2 point{};
    Vec2 normal{};          ///< from A to B
    float approachSpeed = 0.0f;
};

struct PhysicsWorldDesc {
    Vec2 gravity{0.0f, 0.0f}; ///< top-down games use zero gravity
    int subSteps = 4;
    /// Optional: lets the backend spread its solver over the engine's threads (Box2D's task callbacks).
    IJobSystem* jobs = nullptr;
    /// Solver threads: 1 = on the stepping thread (the default), 0 = the engine's worker count + 1, N = up to N.
    /// Box2D's workers spin-wait for each other between solver stages, so for small worlds (up to a few hundred
    /// moving bodies) and on busy or small CPUs extra threads cost far more than they save: Turbo Racers' 6 cars
    /// took 2 ms per frame with workers vs 0.03 ms on one thread on a 2-core machine.
    int threads = 1;
};

class IPhysicsWorld : public NonCopyable {
public:
    virtual ~IPhysicsWorld() = default;
    virtual bool Initialize(const PhysicsWorldDesc& desc) = 0;
    virtual void Shutdown() = 0;
    virtual void Step(float fixedDeltaTime) = 0;
    virtual void SetGravity(Vec2 gravity) = 0;

    // bodies & shapes
    virtual BodyId CreateBody(const BodyDesc& desc) = 0;
    virtual void DestroyBody(BodyId body) = 0;
    virtual bool IsValid(BodyId body) const = 0;
    virtual ShapeId AddShape(BodyId body, const ShapeDesc& shape) = 0;
    /// One-sided-free polyline (e.g. track walls). `loop` closes the chain.
    virtual ShapeId AddChain(BodyId body, std::span<const Vec2> points, bool loop, float friction, const CollisionFilter& filter) = 0;
    virtual void SetShapeFriction(ShapeId shape, float friction) = 0;

    // state
    virtual Transform2D GetTransform(BodyId body) const = 0;
    virtual void SetTransform(BodyId body, Vec2 position, float angle) = 0;
    virtual Vec2 GetLinearVelocity(BodyId body) const = 0;
    virtual void SetLinearVelocity(BodyId body, Vec2 velocity) = 0;
    virtual float GetAngularVelocity(BodyId body) const = 0;
    virtual void SetAngularVelocity(BodyId body, float velocity) = 0;
    virtual Vec2 GetVelocityAtPoint(BodyId body, Vec2 worldPoint) const = 0;
    virtual float GetMass(BodyId body) const = 0;
    virtual float GetInertia(BodyId body) const = 0;
    virtual void SetAwake(BodyId body, bool awake) = 0;
    /// How many bodies are awake right now (tests log the sleeping share at the end). Optional for backends.
    virtual int AwakeBodyCount() const { return 0; }

    // forces
    virtual void ApplyForce(BodyId body, Vec2 force, Vec2 worldPoint) = 0;
    virtual void ApplyForceToCenter(BodyId body, Vec2 force) = 0;
    virtual void ApplyTorque(BodyId body, float torque) = 0;
    virtual void ApplyLinearImpulse(BodyId body, Vec2 impulse, Vec2 worldPoint) = 0;

    // queries
    // Joints (backends without them return an invalid id).
    virtual JointId CreateJoint(const JointDesc2D& desc) { (void)desc; return {}; }
    virtual void DestroyJoint(JointId joint) { (void)joint; }
    virtual bool IsValid(JointId joint) const { (void)joint; return false; }
    /// Hinge: angle; Slider: translation; Distance: length.
    virtual float GetJointValue(JointId joint) const { (void)joint; return 0; }
    virtual Vec2 GetJointForce(JointId joint) const { (void)joint; return {}; }
    virtual void SetJointMotor(JointId joint, bool enable, float speed, float maxForce) { (void)joint, (void)enable, (void)speed, (void)maxForce; }
    virtual std::span<const JointId> BrokenJoints() const { return {}; }
    virtual std::size_t JointCount() const { return 0; }

    virtual std::optional<RayHit> RayCast(Vec2 origin, Vec2 translation, const CollisionFilter& filter) const = 0;
    virtual void QueryAabb(const Rect& area, const CollisionFilter& filter, std::vector<Entity>& out) const = 0;

    // events gathered during the last Step()
    virtual std::span<const ContactPair> ContactBegins() const = 0;
    virtual std::span<const ContactPair> ContactEnds() const = 0;
    virtual std::span<const SensorPair> SensorBegins() const = 0;
    virtual std::span<const SensorPair> SensorEnds() const = 0;

    /// Visualiser: outlines of every shape into `out` (Ctrl+Shift+V). Optional for backends.
    virtual void DrawDebug(DebugDraw& out) const { (void)out; }
};

std::unique_ptr<IPhysicsWorld> CreateDefaultPhysicsWorld();

} // namespace macro
