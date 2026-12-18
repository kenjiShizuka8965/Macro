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
#include "macro/core/render/SoftBody.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

using XpbdConstraint = macro::XpbdConstraint; // (core/render/SoftBody.hpp: renderers share these)
using XpbdBody = macro::XpbdBody;
using XpbdCollider = macro::XpbdCollider;
using XpbdSettings = macro::XpbdSettings;

/// Per-body GPU state between frames (kept by the caller).
struct XpbdState {
    std::uint64_t frames = 0;
    std::uint32_t particles = 0, constraintCount = 0;
    std::vector<std::uint32_t> colourStart;
    std::vector<std::uint32_t> init, cons, pinWords; ///< uploads (Storage keeps a span until EndFrame: per body, not shared)
};

/// Steps `body` by dt (first call uploads it). `pins`: (particle index, world target) pairs for this frame - pinned
/// particles (inverse mass 0) are placed there; colliders are this frame's (at most 16). Returns the particle buffer:
/// 12 words per particle: position xyz + inverse mass, velocity xyz + 0, substep-start position xyz + 0.
StorageBuffer SimulateXpbd(FrameBuilder& f, XpbdState& state, const XpbdBody& body, const XpbdSettings& settings, float dt,
                           std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders);

} // namespace macro::gfx
