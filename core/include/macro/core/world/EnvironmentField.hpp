#pragma once
// One environment field shared by everything that reacts to the weather (audit 7.2): wind, temperature, pressure,
// humidity, cloud and precipitation over a box of the world, updated a couple of times a second on the CPU.
//   inputs   the sun's elevation (days warm, nights cool), the height (lapse rate, barometric pressure, a log wind
//            profile over the ground's roughness), and a Weather state that changes smoothly towards a target
//   readers  ballistics (ToBallistics), sound (ToAir: speed and absorption), aerodynamics (density, wind), foliage /
//            cloth / flags (WindAt: gusts without the grid), fog, clouds and particles (the cells, copied to the GPU)

#include <cstdint>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/Projectiles.hpp"
#include "macro/core/audio/Acoustics.hpp"

namespace macro::world {

struct Weather {
    float cloudCover = 0.2f;      ///< 0..1
    float humidity = 55.0f;       ///< % at the ground
    float precipitation = 0.0f;   ///< mm/h (rain or snow)
    float windSpeed = 3.0f;       ///< m/s at 10 m
    float windDirection = 0.0f;   ///< radians, the direction the wind blows towards (0 = +x, pi/2 = +z)
    float gustiness = 0.3f;       ///< gust strength relative to the mean
    float seaLevelK = 288.15f;    ///< mean temperature at sea level
    float fog = 0.0f;             ///< 0..1
    static Weather Clear();
    static Weather Overcast();
    static Weather Rain();
    static Weather Storm();
    static Weather Snow();
    static Weather Lerp(const Weather& a, const Weather& b, float t);
};

struct AirState {
    Vec3 wind{};
    float temperatureK = 288.15f, pressurePa = 101325.0f, humidity = 55.0f; ///< humidity: relative %
    float cloud = 0.0f, precipitation = 0.0f;
    float Density() const;                 ///< kg/m^3 (moist air)
    float SpeedOfSound() const;
};

class EnvironmentField {
public:
    /// A box from `origin` of `cells` (x, y, z) cells of `cellSize` (y is altitude above `groundAltitude`).
    EnvironmentField(Vec3 origin, Vec3 cellSize, int nx, int ny, int nz, float groundAltitude = 0.0f);

    Weather weather;              ///< current (eases towards the target)
    float roughness = 0.1f;       ///< aerodynamic roughness length of the ground (m): 0.0002 sea, 0.03 grass, 1 city
    /// Starts a change towards `target` over `seconds`.
    void SetTarget(const Weather& target, float seconds);
    /// Advances the weather and rebuilds every cell (call at ~2 Hz). `sunElevation` in radians (negative = night).
    void Update(float dt, float sunElevation);
    AirState Sample(Vec3 position) const;  ///< trilinear between cells (clamped at the box)
    /// Mean wind plus coherent gusts at a point and time, analytic (no grid): for swaying foliage and flags.
    Vec3 WindAt(Vec3 position, double time) const;

    ballistics::Atmosphere ToBallistics(Vec3 position) const;
    dsp::Air ToAir(Vec3 position) const;

    int CellsX() const { return m_nx; }
    int CellsY() const { return m_ny; }
    int CellsZ() const { return m_nz; }
    const AirState& Cell(int x, int y, int z) const { return m_cells[Index(x, y, z)]; }
    double Time() const { return m_time; }

private:
    std::size_t Index(int x, int y, int z) const { return (std::size_t(z) * std::size_t(m_ny) + std::size_t(y)) * std::size_t(m_nx) + std::size_t(x); }
    AirState Compute(Vec3 p, float sunElevation) const;
    Vec3 m_origin, m_cell;
    int m_nx, m_ny, m_nz;
    float m_ground;
    std::vector<AirState> m_cells;
    Weather m_from, m_to;
    float m_blend = 1.0f, m_blendSeconds = 0.0f;
    double m_time = 0.0;
    float m_sun = 0.5f;
};

} // namespace macro::world
