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

enum class ShapeKind3D : std::uint8_t { Sphere, Box, Capsule, Hull, Mesh };

struct ShapeDesc3D {
    ShapeKind3D kind = ShapeKind3D::Box;
    Vec3 offset{};                ///< local centre (sphere, box) or first centre (capsule)
    Quat rotation{};              ///< local rotation (box)
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};
    float radius = 0.5f;          ///< sphere / capsule
    Vec3 capsuleEnd{0, 1, 0};     ///< capsule: second centre
    std::span<const Vec3> points; ///< hull: points (the convex hull of them is built); mesh: vertices
    std::span<const std::uint32_t> indices; ///< mesh: triangles (static bodies only)
    float density = 1000.0f;      ///< kg/m^3 (water); about 7800 for steel, 500 for wood
    float friction = 0.6f, restitution = 0.0f;
    bool isSensor = false;
    CollisionFilter filter{};
};

struct RayHit3D {
    Entity entity{};
    BodyId body{};
    ShapeId shape{};
    Vec3 point{}, normal{};
    float fraction = 0.0f;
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

    virtual std::optional<RayHit3D> RayCast(Vec3 origin, Vec3 translation, const CollisionFilter& filter) const = 0;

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
