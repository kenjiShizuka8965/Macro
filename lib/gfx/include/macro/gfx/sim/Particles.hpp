#pragma once
// GPU particles from layer-1 ops: the state lives in a storage buffer that a compute step updates every frame
// (spawning into a ring, then integrating gravity, drag and a ground plane), and a mesh pass draws every particle
// as a camera-facing quad (one instanced draw per 65535; dead particles are dropped in the vertex stage).
#include <array>
#include <string>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/ParticleSettings.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

using ParticleSettings = macro::ParticleSettings; // (core/render/ParticleSettings.hpp: renderers share it)


/// One emitter's state between frames, kept by the caller (the buffer itself stays on the GPU under `name`).
struct ParticleState {
    std::string name = "particles";
    std::uint32_t head = 0;      ///< next ring slot to spawn into
    float carry = 0.0f;          ///< fractional particles not spawned yet
    float time = 0.0f;
    std::uint64_t frames = 0;
};

/// Steps the simulation by `dt` seconds (emitter at `emitter`, a world transform) and returns the particle buffer.
StorageBuffer SimulateParticles(FrameBuilder& f, ParticleState& state, const ParticleSettings& settings, const Mat4& emitter, float dt);

/// Draws the particles onto `target` (blended), depth tested against `depth` (the view's depth buffer name) without
/// writing it. `viewProjection` maps world to clip space (depth 0..1, as RasterMeshes); `right` / `up` are the
/// camera's world axes. `flipY` for views whose image row 0 is the top (GfxScene3D).
Image DrawParticles(FrameBuilder& f, StorageBuffer particles, const ParticleSettings& settings, Image target, std::string_view depth,
                    const Mat4& viewProjection, Vec3 right, Vec3 up, bool flipY = false);

} // namespace macro::gfx
