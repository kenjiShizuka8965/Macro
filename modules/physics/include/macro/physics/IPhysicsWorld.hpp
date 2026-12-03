#pragma once
// Physics module public interface. Game code sees only these engine types; the backend
// (Box2DPhysicsWorld) keeps every b2* type inside its .cpp file, so the physics library can be
// replaced (or a purpose-built solver added) without touching game code.
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#include "macro/core/Ecs.hpp"
#include "macro/core/Math.hpp"

namespace macro {

struct BodyId {
    std::uint64_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const BodyId&) const noexcept = default;
};
struct ShapeId {
    std::uint64_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const ShapeId&) const noexcept = default;
};

enum class BodyType : std::uint8_t { Static, Kinematic, Dynamic };

struct CollisionFilter {
    std::uint64_t category = 1;
    std::uint64_t mask = ~0ull;
    int group = 0; ///< same negative group never collides, same positive group always does
};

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
struct SensorPair {
    Entity sensor{};
    Entity visitor{};
};

struct PhysicsWorldDesc {
    Vec2 gravity{0.0f, 0.0f}; ///< top-down games use zero gravity
    int subSteps = 4;
};

class IPhysicsWorld {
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

    // forces
    virtual void ApplyForce(BodyId body, Vec2 force, Vec2 worldPoint) = 0;
    virtual void ApplyForceToCenter(BodyId body, Vec2 force) = 0;
    virtual void ApplyTorque(BodyId body, float torque) = 0;
    virtual void ApplyLinearImpulse(BodyId body, Vec2 impulse, Vec2 worldPoint) = 0;

    // queries
    virtual std::optional<RayHit> RayCast(Vec2 origin, Vec2 translation, const CollisionFilter& filter) const = 0;
    virtual void QueryAabb(const Rect& area, const CollisionFilter& filter, std::vector<Entity>& out) const = 0;

    // events gathered during the last Step()
    virtual std::span<const ContactPair> ContactBegins() const = 0;
    virtual std::span<const ContactPair> ContactEnds() const = 0;
    virtual std::span<const SensorPair> SensorBegins() const = 0;
    virtual std::span<const SensorPair> SensorEnds() const = 0;
};

std::unique_ptr<IPhysicsWorld> CreateDefaultPhysicsWorld();

} // namespace macro
