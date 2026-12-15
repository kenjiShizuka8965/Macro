#pragma once
// What a particle emitter does (gfx::SimulateParticles / IRenderer3D::DrawParticles).
#include <array>
#include <cstdint>

#include "macro/core/Math3D.hpp"

namespace macro {

struct ParticleSettings {
    std::uint32_t maxParticles = 4096;
    float spawnPerSecond = 500.0f;
    float lifetimeMin = 1.0f, lifetimeMax = 2.0f;       ///< seconds
    Vec3 velocity{0, 2, 0};                             ///< at spawn (emitter space)
    float spread = 0.5f;                                ///< random velocity added, any direction (m/s)
    float spawnRadius = 0.05f;                          ///< spawn positions within this sphere
    Vec3 gravity{0, -9.81f, 0};
    float drag = 0.5f;                                  ///< per second (velocity *= exp(-drag dt))
    float groundY = -1e9f, bounce = 0.3f;               ///< a ground plane (world y): particles bounce off it
    float sizeStart = 0.05f, sizeEnd = 0.02f;           ///< quad half-size in metres
    std::array<float, 4> colourStart{1, 0.8f, 0.3f, 1}, colourEnd{1, 0.2f, 0.05f, 0}; ///< linear RGBA over the life
    bool additive = true;                               ///< additive (sparks, fire) or alpha-blended (smoke)
};

} // namespace macro
