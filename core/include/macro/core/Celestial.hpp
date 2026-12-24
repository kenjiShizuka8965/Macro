#pragma once
// Sun, moon and stars for a date, time and place on Earth (low-precision ephemerides: Meeus, "Astronomical
// Algorithms", ch. 25 sun and ch. 47 moon with the larger terms; ~0.01 deg sun, ~0.05 deg moon - enough for eclipses
// to happen on the right days). World axes: y up, north towards -z rotated by `northDegrees` about y (clockwise seen
// from above), east = +x at northDegrees 0.
//
//   const CelestialState sky = Celestial({.year = 2026, .month = 8, .day = 12, .hoursUtc = 18.5, .latitude = 43.2, .longitude = -2.9});
//   sun.direction = -sky.sunDirection; // a directional light travels away from the sun
//   sun.intensity = 3.0f * sky.sunVisible; // (a solar eclipse dims it)
#include <array>
#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderTypes3D.hpp"

namespace macro {

struct CelestialTime {
    int year = 2026, month = 6, day = 21;
    double hoursUtc = 12.0;          ///< fractional hours (UTC)
    double latitude = 51.5;          ///< degrees north
    double longitude = 0.0;          ///< degrees east
    float northDegrees = 0.0f;       ///< where north points in the world: rotation of -z about +y
};

struct CelestialState {
    Vec3 sunDirection{0, 1, 0};      ///< unit, towards the sun (world)
    Vec3 moonDirection{0, -1, 0};    ///< unit, towards the moon
    float sunAltitude = 0, moonAltitude = 0; ///< degrees above the horizon
    float moonIllumination = 0;      ///< lit fraction of the disk as seen (0 new .. 1 full)
    float moonAngularRadius = 0.0045f, sunAngularRadius = 0.00465f; ///< radians
    float sunVisible = 1;            ///< fraction of the sun's disk not covered by the moon (solar eclipse < 1)
    float moonInUmbra = 0;           ///< 0 .. 1: how deep the moon is in Earth's shadow (lunar eclipse: reddened)
    /// Equatorial (J2000-ish, x = RA 0h, z = RA 6h, y = north pole) to world: stars rotate with sidereal time.
    std::array<float, 9> equatorialToWorld{1, 0, 0, 0, 1, 0, 0, 0, 1}; ///< row-major 3x3
};

/// Julian day of a UTC date and time.
double JulianDay(int year, int month, int day, double hoursUtc);
CelestialState Celestial(const CelestialTime& t);

/// The night-sky part of View3D::atmosphere from a CelestialState (stars, moon). The sun light stays yours: point a
/// directional light along -sunDirection, dimmed by sunVisible (and to nothing below the horizon) if you want.
inline void SetNightSky(View3D::Atmosphere& a, const CelestialState& s) {
    a.nightSky = true, a.moonDirection = s.moonDirection, a.moonAngularRadius = s.moonAngularRadius, a.moonInUmbra = s.moonInUmbra;
    for (int i = 0; i < 9; ++i) { a.equatorialToWorld[i] = s.equatorialToWorld[std::size_t(i)]; }
}

} // namespace macro
