#pragma once
// NeDO - Neural Deformable Optimizer (Zhou, Zhou, Cao, Macklin, Chen 2026; Apache-2.0, assets/nedo/LICENSE-NeDO.txt)
// on the GPU, in kernel ops. Each time step minimises cloth's incremental potential (inertia, gravity, membrane
// stretching, dihedral bending, body contact + friction) by a fixed number of iterations; instead of Newton or
// gradient descent, a tiny graph network (115k weights) looks at every vertex's gradient, its last gradient and its
// last move, averages over mesh neighbours, and proposes the move; a global per-axis step size adapts itself.
//
// Here: one compute pass per network layer (dense layers as "one thread per vertex and 4 outputs, loop over the
// inputs"), gathered energy gradients (per-vertex lists of faces and hinges, no float atomics), two-level
// reductions for the gradient scale and the pooled scale-head input. Differences from the reference release:
// colliders are analytic spheres / capsules / a ground plane (not body meshes), penetration is undone by projecting
// out of them (the reference truncates steps with its DAT collision structure), and there is no cloth self-contact
// yet. The weights file: tools/nedo/convert.py from the released checkpoint.
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/render/SoftBody.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

struct NedoSettings {
    std::string name = "nedo";
    float density = 0.2f;        ///< kg/m^2
    float triKe = 10.0f, triKa = 20.0f; ///< membrane shear / area stiffness (N/m)
    float edgeKe = 1e-3f;        ///< bending
    float friction = 0.6f, frictionEps = 0.01f;
    float gravity = 9.81f;
    float contactRadius = 0.002f, contactStiffness = 1000.0f;
    float groundY = -1e9f;
    float dt = 1.0f / 300.0f;    ///< the step the network was trained with
    int iterations = 30;         ///< optimiser iterations per step (the reference: 15..30)
    int maxStepsPerFrame = 6;    ///< frame time beyond this many steps is dropped (slow motion instead of a spiral)
    // Safety rails outside what the network was trained on (a character dragging the sheet far):
    float maxStretch = 1.1f;     ///< grid edges are pulled back to at most this x their rest length after each step
    int strainIterations = 3;    ///< passes of that pull per step (2 small dispatches each)
    float maxSpeed = 8.0f;       ///< m/s: faster particles are slowed (no flinging off the map)
    /// The network after the neighbour gather in one workgroup-memory kernel instead of 7 passes. Off: measured slower
    /// at 576 vertices (XTX 0.55x, M1 0.58x, M5 0.64x - the 384-wide layer loses its parallelism); try it for big meshes.
    bool fusedTail = false;
    /// How the dense layers run: 0 lib::Dense, 1 lib::DenseTiled (workgroup-memory tiles), 2 lib::DenseMatrix (matrix
    /// units). The 3D renderer picks it at boot with lib::Autotune on the actual GPU.
    std::uint8_t layers = 0;
    float maxIterationStep = 0.02f; ///< m: one optimiser iteration moves a particle at most this far (and never to inf/NaN)
};

/// The network's weights, as tools/nedo/convert.py writes them ("NEDO", version 1, width 96, then floats).
struct NedoWeights {
    std::vector<float> data;
    bool Parse(std::span<const std::byte> file, std::string* error = nullptr);
};

struct NedoState {
    std::uint64_t frames = 0;
    float accumulator = 0;
    std::uint32_t vertices = 0, faces = 0, hinges = 0;
    std::vector<std::uint32_t> topology; ///< built on the first frame (vertex records, face / hinge data, lists)
    std::uint32_t freeCount = 0;
    std::vector<std::uint32_t> init, pins, scalars; ///< upload data (FrameBuilder keeps pointers until EndFrame)
};

/// Steps the cloth `body` (a Cloth() grid: triangles from gridWidth; inverseMass 0 = pinned) and returns its
/// particle buffer (12 words per particle, position in words 0-2: the same layout SimulateXpbd returns).
StorageBuffer SimulateNedo(FrameBuilder& f, NedoState& state, const XpbdBody& body, const NedoSettings& settings, const NedoWeights& weights,
                           float dt, std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders);

/// The words NedoNetworkReference uploads: FrameBuilder::Storage keeps only a view until EndFrame, so the caller owns
/// them (one per call when several calls share a frame).
struct NedoReferenceScratch {
    std::vector<std::uint32_t> gradient, lastGradient, lastUpdate, scalars, topology;
};

/// Test hook: one network evaluation on given inputs (per vertex: gradient, last gradient, last update; the
/// global log step scale; an edge list; pinned vertices). Returns the update (3 floats per vertex) and the new log scale.
/// `name` prefixes its storage buffers: calls in one frame need different names.
void NedoNetworkReference(FrameBuilder& f, const NedoWeights& weights, std::span<const Vec3> gradient, std::span<const Vec3> lastGradient,
                          std::span<const Vec3> lastUpdate, Vec3 logScale, std::span<const std::pair<std::uint32_t, std::uint32_t>> edges,
                          std::span<const std::uint32_t> pinned, StorageBuffer& updateOut, StorageBuffer& logScaleOut,
                          NedoReferenceScratch& scratch, const std::string& name = "nedo test");

} // namespace macro::gfx
