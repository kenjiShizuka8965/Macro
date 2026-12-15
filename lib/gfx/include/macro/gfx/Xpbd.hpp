#pragma once
// Cloth and hair on the GPU: small-steps XPBD (Macklin et al., "Small Steps in Physics Simulation", SCA 2019) -
// n substeps of one XPBD iteration each; distance constraints solved colour by colour (graph colouring on the CPU,
// so no two constraints of one compute step share a particle: Gauss-Seidel without atomics). Collisions with
// spheres, capsules and a ground plane are position projections after each substep (TressFX's "push-out first").
// Research brief: docs/research/OpenXR-and-XPBD.md part 2.
#include <array>
#include <cstdint>
#include <string>
#include <span>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct XpbdConstraint {
    std::uint32_t a = 0, b = 0;
    float rest = 0.0f;       ///< 0 = the distance at creation
    float compliance = 0.0f; ///< inverse stiffness (m/N); 0 = rigid
};

/// A set of particles and distance constraints, made once on the CPU (Coloured() before use).
struct XpbdBody {
    std::vector<Vec3> positions;
    std::vector<float> inverseMass; ///< 0 = pinned (moved only by Pin targets)
    std::vector<XpbdConstraint> constraints;
    /// Filled by Colour(): constraints reordered so each colour is a contiguous range none of whose constraints
    /// share a particle; colourStart[c] .. colourStart[c + 1].
    std::vector<std::uint32_t> colourStart;
    void Colour();
    /// A cloth sheet: w x h particles `spacing` apart in the x-z plane (particle x + z * w), with structural, shear
    /// and bending constraints; the two corners of the first row (0 and w - 1) are pinned.
    static XpbdBody Cloth(int w, int h, float spacing, float stretchCompliance = 0.0f, float bendCompliance = 1e-4f);
    /// `count` strands of `points` particles hanging from roots, `segment` apart, with distance and bending
    /// (every second point) constraints; the roots (point 0 of each strand) are pinned.
    static XpbdBody Hair(std::span<const Vec3> roots, std::span<const Vec3> directions, int points, float segment, float bendCompliance = 1e-3f);
};

struct XpbdCollider {
    enum class Shape : std::uint8_t { Sphere, Capsule };
    Shape shape = Shape::Sphere;
    Vec3 a{}, b{};       ///< sphere: centre a; capsule: segment a-b
    float radius = 0.1f;
};

struct XpbdSettings {
    std::string name = "xpbd";
    int substeps = 15;
    Vec3 gravity{0, -9.81f, 0};
    Vec3 wind{};                 ///< air velocity (m/s): drag towards it
    float drag = 0.2f;           ///< per second, relative to the air
    float groundY = -1e9f;
    float friction = 0.3f;       ///< on colliders and the ground: tangential velocity kept = 1 - friction
    float maxSpeed = 50.0f;      ///< depenetration / velocity clamp (m/s): no explosive pops
};

/// Per-body GPU state between frames (kept by the caller).
struct XpbdState {
    std::uint64_t frames = 0;
    std::uint32_t particles = 0, constraintCount = 0;
    std::vector<std::uint32_t> colourStart;
};

/// Steps `body` by dt (first call uploads it). `pins`: (particle index, world target) pairs for this frame - pinned
/// particles (inverse mass 0) are placed there; colliders are this frame's (at most 16). Returns the particle buffer:
/// 8 words per particle (position xyz, inverse mass; previous position xyz, 0).
StorageBuffer SimulateXpbd(FrameBuilder& f, XpbdState& state, const XpbdBody& body, const XpbdSettings& settings, float dt,
                           std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders);

} // namespace macro::gfx
