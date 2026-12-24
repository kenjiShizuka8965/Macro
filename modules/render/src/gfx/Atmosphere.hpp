// Physically based sky (View3D::Atmosphere): an Earth-like atmosphere (Rayleigh + Mie scattering, ozone absorption;
// Bruneton / Hillaire constants), single scattering plus a ground bounce, baked on the CPU into a small sky-view table
// (azimuth from the sun x elevation, non-linear towards the horizon) that the sky pass and the lit passes' aerial
// perspective sample. Rebaked only when the sun or the settings change.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "macro/core/gfx/Kernel.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro::gfx3d {

struct AtmosphereBake {
    static constexpr int kWidth = 64, kHeight = 32; ///< sky-view table: azimuth (0 = towards the sun .. pi) x elevation
    std::uint64_t version = 0;                      ///< hash of the inputs (0: never baked)
    std::vector<float> skyView;                     ///< kWidth x kHeight RGBA, radiance in scene units (a white diffuse surface under the sun = its illuminance)
    std::array<float, 3> sunTransmittance{1, 1, 1}; ///< from the viewer's altitude towards the sun
    std::array<float, 3> ambientSky{}, ambientGround{}; ///< cosine-weighted mean radiance of the upper / lower hemisphere
    std::array<float, 3> extinction{};              ///< per metre at the ground (aerial perspective)
    std::array<float, 3> zenithOpticalDepth{};      ///< straight up from the viewer (stars: dimmed by exp(-depth / cos zenith))
    std::vector<float> transmittance;               ///< the transmittance table (altitude x cos zenith), built for these scattering scales:
    float transmittanceScales[2] = {-1, -1};
    std::vector<float> multiScattering;             ///< Hillaire's multiple-scattering table (altitude x cos sun zenith), same scales
};

/// Bakes (if anything changed) for a sun travelling along `sunDirection` (a directional light's direction) with
/// illuminance `sunColour` (linear), seen from `altitudeMetres`. Returns true if it baked.
bool BakeAtmosphere(const View3D::Atmosphere& settings, Vec3 sunDirection, std::array<float, 3> sunColour, float altitudeMetres, AtmosphereBake& out);

/// The bright-star catalogue as an equirectangular map in equatorial coordinates (u = right ascension 0..360 deg,
/// v = declination +90 at the top .. -90), RGBA radiance for starBrightness 1 (colour from each star's temperature).
/// Built once (static, ~2.7 ms).
const std::vector<float>& StarMap(int& width, int& height);

/// The sky's radiance towards world direction `dir` (unit) from the sky-view table (input `slot`). `sunHorizontal`:
/// the direction towards the sun projected on the ground plane, normalised, in .x / .y (world x / z).
gfx::Expr SkyRadiance(gfx::KernelContext& k, int slot, gfx::Expr dir, gfx::Expr sunHorizontal);

} // namespace macro::gfx3d
