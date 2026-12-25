#pragma once
// Handles and small types shared by the physics backends (2D: physics module / Box2D; 3D: physics3d module / Box3D).
// Kept in core so the two modules never depend on each other.
#include <cstdint>

#include "macro/core/Ecs.hpp"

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

struct JointId {
    std::uint64_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const JointId&) const noexcept = default;
};

enum class BodyType : std::uint8_t { Static, Kinematic, Dynamic };

struct CollisionFilter {
    std::uint64_t category = 1;
    std::uint64_t mask = ~0ull;
    int group = 0; ///< same negative group never collides, same positive group always does
};

/// A trigger volume and the entity inside it.
struct SensorPair {
    Entity sensor{};
    Entity visitor{};
};

} // namespace macro
