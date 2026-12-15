#pragma once
// A liquid for the GPU Position Based Fluids solver (gfx::SimulateFluid, IRenderer3D::DrawFluid).
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"

namespace macro {

struct FluidSettings {
    std::string name = "fluid";
    float radius = 0.1f;         ///< kernel radius h (m); particles start h / 2 apart
    float restDensity = 1000.0f; ///< kg/m^3
    int substeps = 3, iterations = 4;
    float viscosity = 0.05f;     ///< XSPH: share of the neighbours' mean velocity taken each substep
    Vec3 gravity{0, -9.81f, 0};
    Vec3 boxMin{-1, 0, -1}, boxMax{1, 2, 1}; ///< the container (also the grid's extent: at most 64 cells per axis)
};

/// A block of particles filling [min, max] at h / 2 spacing (a starting state).
inline std::vector<Vec3> FluidBlock(const FluidSettings& s, Vec3 min, Vec3 max) {
    std::vector<Vec3> out;
    const float d = s.radius * 0.5f;
    if (d <= 0.0f) { return out; }
    for (float z = min.z + d * 0.5f; z < max.z; z += d) {
        for (float y = min.y + d * 0.5f; y < max.y; y += d) {
            for (float x = min.x + d * 0.5f; x < max.x; x += d) { out.push_back({x, y, z}); }
        }
    }
    return out;
}

} // namespace macro
