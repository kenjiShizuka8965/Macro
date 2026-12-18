#pragma once
// Liquids on the GPU: Position Based Fluids (Macklin & Müller, SIGGRAPH 2013) - a density constraint per particle
// solved by Jacobi iterations (one-sided: pressure only pushes), with XSPH viscosity. Neighbours come from a
// uniform grid rebuilt every substep with atomics (cell = kernel radius h; up to 31 particles per cell are seen).
// The particle buffer has the gfx particle layout (Particles.hpp), so DrawParticles draws the liquid as sprites.
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/FluidSettings.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

using FluidSettings = macro::FluidSettings; // (core/render/FluidSettings.hpp: renderers share it)

struct FluidState {
    std::uint32_t particles = 0;
    std::uint64_t frames = 0;
    std::vector<std::uint32_t> init; ///< the first frame's upload (Storage keeps a span until EndFrame: per state, not shared)
};

using macro::FluidBlock; // (core/render/FluidSettings.hpp)

/// Steps the liquid (first call uploads `start`). Returns the particle buffer: 8 words per particle (position xyz,
/// 0; velocity xyz, 1e9) - DrawParticles' layout, every particle alive.
StorageBuffer SimulateFluid(FrameBuilder& f, FluidState& state, const FluidSettings& settings, std::span<const Vec3> start, float dt);

} // namespace macro::gfx
