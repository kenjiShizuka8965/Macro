#pragma once
// Physics components and the collision events the physics module publishes (deferred, after each
// fixed step). Enter/Exit come from the backend; Stay is derived by the module from the set of
// currently touching pairs.
#include "macro/physics/IPhysicsWorld.hpp"

namespace macro {

/// Links an entity to a physics body. Dynamic bodies write their pose into Transform after each step;
/// kinematic bodies read Transform before each step.
struct RigidBody {
    BodyId body{};
    BodyType type = BodyType::Dynamic;
};

struct CollisionEnterEvent { ContactPair contact; };
struct CollisionStayEvent { Entity a{}, b{}; };
struct CollisionExitEvent { Entity a{}, b{}; };
struct TriggerEnterEvent { Entity trigger{}, other{}; };
struct TriggerExitEvent { Entity trigger{}, other{}; };

} // namespace macro
