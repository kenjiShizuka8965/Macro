#pragma once
// gfx standard library: radiance sweeping - noise-free light from any number of lights through a voxel grid, at a
// fixed cost (the grid's, not the lights').
//
// The grid holds, per cell, the light the cell gives off (rgb) and how much it blocks (an extinction). Light is then
// carried through it along 24 directions (the S4 level-symmetric set: 3 per octant, equal weights) by a
// discrete-ordinates sweep: each cell's radiance along a direction comes from its three upwind neighbours, weighted
// by the direction's components, plus what the cell emits, minus what it blocks:
//
//     I = (S h + |dx| Ix + |dy| Iy + |dz| Iz) / (sigma h + |dx| + |dy| + |dz|)
//
// Cells on one diagonal plane (x + y + z = k, in the direction's own order) only need the plane before them, so a
// group of 64 threads walks the planes in order with the previous and current plane in workgroup memory (fp16 rgb,
// two planes of ny x nz cells: ny * nz <= 1024). One group per direction, all 24 in one dispatch. A second step sums
// the directions into an "ambient cube" per cell (the light arriving at a surface facing +x, -x, +y, -y, +z, -z),
// written as an image the shading samples bilinearly.
//
// Lights are spread over a few cells when injected (a point is smaller than a cell); the discrete directions still
// show faint "ray effect" streaks far from small, bright lights - the price of no noise and no per-light cost.
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx::lib {

struct RadianceGrid {
    std::uint32_t nx = 64, ny = 16, nz = 64; ///< ny * nz <= 1024 (the sweep's planes live in workgroup memory)
    float cell = 0.5f;                        ///< world units per cell
    std::array<float, 3> origin{};            ///< world position of the grid's minimum corner
    std::uint32_t Cells() const { return nx * ny * nz; }
};

constexpr std::uint32_t kSweepDirections = 48;

/// The 24 directions (unit vectors), the order of the sweep's groups and of its output.
const std::array<std::array<float, 3>, kSweepDirections>& SweepDirections();

/// CPU side: the per-cell input words (4 floats per cell: emitted rgb, extinction per world unit), x fastest, then
/// y, then z. Fill with these helpers, then hand the words to FrameBuilder::Storage.
struct RadianceCells {
    RadianceGrid grid;
    std::vector<float> data;   ///< 4 per cell
    std::vector<float> albedo; ///< 4 per cell: the solid content's colour (rgb, covered-fraction weighted), cover in w
    explicit RadianceCells(const RadianceGrid& g) : grid(g), data(std::size_t(g.Cells()) * 4, 0.0f), albedo(std::size_t(g.Cells()) * 4, 0.0f) {}
    /// A light of `rgb` (intensity: irradiance rgb / r^2 at distance r, like a point light) spread over a sphere of
    /// `radius` world units (at least a cell and a half).
    void AddLight(std::array<float, 3> position, std::array<float, 3> rgb, float radius = 0.0f);
    /// A solid axis-aligned box: extinction added in proportion to how much of each cell it covers.
    void AddBox(std::array<float, 3> min, std::array<float, 3> max, float extinction = 40.0f, std::array<float, 3> colour = {0.6f, 0.6f, 0.6f});
    /// A solid triangle (one side of a surface): every cell it passes through blocks fully (an exact triangle / box test,
    /// so a thin rotated wall fills one layer of cells, not its bounding box). Returns the cells it marked.
    std::size_t AddTriangle(std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c, float extinction = 40.0f, std::array<float, 3> colour = {0.6f, 0.6f, 0.6f});
    /// The cells a triangle passes through (what AddTriangle marks), appended to `out` - for callers that cache them.
    void TriangleCells(std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c, std::vector<std::uint32_t>& out) const;
    /// Marks one cell solid (cached TriangleCells).
    void SetSolid(std::uint32_t cell, float extinction, std::array<float, 3> colour);
    void Clear() { std::fill(data.begin(), data.end(), 0.0f), std::fill(albedo.begin(), albedo.end(), 0.0f); }
};

/// The sweep and the resolve. `cells`: the RadianceCells words (4 x Cells()). Returns the ambient-cube image:
/// width nx, height nz * ny * 6, RGBA16F; face f (0 +x, 1 -x, 2 +y, 3 -y, 4 +z, 5 -z: the surface's normal), layer y,
/// row z at row (f * ny + y) * nz + z. Values: irradiance (rgb) a surface with that normal receives.
/// `bounces` (0-2) more sweeps carry the light that lit surfaces give back: each lit cell beside a solid one emits
/// that solid's colour x the irradiance on its face (`albedo`: the RadianceCells albedo words, needed for bounces).
Image SweepRadiance(FrameBuilder& f, const std::string& name, const RadianceGrid& grid, StorageBuffer cells, StorageBuffer albedo = {}, int bounces = 0);

/// Kernel helper: the irradiance at world position `p` for normal `n` (both .xyz), read from the image SweepRadiance
/// returned (kernel input `input`): trilinear in the grid, the ambient cube blended by n^2.
Expr SampleRadiance(KernelContext& k, int input, const RadianceGrid& grid, Expr p, Expr n);

} // namespace macro::gfx::lib
