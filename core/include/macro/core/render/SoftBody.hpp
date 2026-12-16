#pragma once
// Soft bodies for the GPU XPBD solver (gfx::SimulateXpbd) and IRenderer3D::DrawSoftBody: particles, distance
// constraints, colliders and settings. Building and colouring happen here on the CPU (core/src/render/SoftBody.cpp).
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro {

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
    int gridWidth = 0; ///< Cloth(): particles per row (renderers draw it as a sheet); 0 = strands (Hair)
    int strandPoints = 0; ///< Hair(): points per strand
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
    /// Cloth only: solve with NeDO, the learned optimiser (gfx renderer; tools/nedo, assets/nedo) instead of XPBD.
    /// These are the network's weights (NedoWeights::data); null = XPBD.
    std::shared_ptr<const std::vector<float>> neuralWeights;
};

} // namespace macro
