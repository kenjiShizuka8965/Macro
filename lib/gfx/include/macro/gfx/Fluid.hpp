#pragma once
// Liquids on the GPU: Position Based Fluids (Macklin & Müller, SIGGRAPH 2013) - a density constraint per particle
// solved by Jacobi iterations (one-sided: pressure only pushes), with XSPH viscosity. Neighbours come from a
// uniform grid rebuilt every substep with atomics (cell = kernel radius h; up to 31 particles per cell are seen).
// The particle buffer has the gfx particle layout (Particles.hpp), so DrawParticles draws the liquid as sprites.
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct FluidSettings {
    std::string name = "fluid";
    float radius = 0.1f;         ///< kernel radius h (m); particles start h / 2 apart
    float restDensity = 1000.0f; ///< kg/m^3
    int substeps = 3, iterations = 4;
    float viscosity = 0.05f;     ///< XSPH: share of the neighbours' mean velocity taken each substep
    Vec3 gravity{0, -9.81f, 0};
    Vec3 boxMin{-1, 0, -1}, boxMax{1, 2, 1}; ///< the container (also the grid's extent: at most 64 cells per axis)
};

struct FluidState {
    std::uint32_t particles = 0;
    std::uint64_t frames = 0;
};

/// A block of particles filling [min, max] at h / 2 spacing (the starting state).
std::vector<Vec3> FluidBlock(const FluidSettings& settings, Vec3 min, Vec3 max);

/// Steps the liquid (first call uploads `start`). Returns the particle buffer: 8 words per particle (position xyz,
/// 0; velocity xyz, 1e9) - DrawParticles' layout, every particle alive.
StorageBuffer SimulateFluid(FrameBuilder& f, FluidState& state, const FluidSettings& settings, std::span<const Vec3> start, float dt);

} // namespace macro::gfx
