#include "macro/core/world/EnvironmentField.hpp"

#include <algorithm>
#include <cmath>

namespace macro::world {

Weather Weather::Clear() { return {0.05f, 45.0f, 0.0f, 2.5f, 0.3f, 0.25f, 290.0f, 0.0f}; }
Weather Weather::Overcast() { return {0.9f, 70.0f, 0.0f, 5.0f, 0.5f, 0.35f, 286.0f, 0.1f}; }
Weather Weather::Rain() { return {1.0f, 90.0f, 4.0f, 7.0f, 0.6f, 0.45f, 284.0f, 0.25f}; }
Weather Weather::Storm() { return {1.0f, 95.0f, 20.0f, 16.0f, 0.8f, 0.7f, 283.0f, 0.3f}; }
Weather Weather::Snow() { return {1.0f, 85.0f, 2.0f, 4.0f, 0.2f, 0.4f, 268.0f, 0.4f}; }

Weather Weather::Lerp(const Weather& a, const Weather& b, float t) {
    auto l = [t](float x, float y) { return x + (y - x) * t; };
    Weather w;
    w.cloudCover = l(a.cloudCover, b.cloudCover), w.humidity = l(a.humidity, b.humidity), w.precipitation = l(a.precipitation, b.precipitation);
    w.windSpeed = l(a.windSpeed, b.windSpeed), w.gustiness = l(a.gustiness, b.gustiness), w.seaLevelK = l(a.seaLevelK, b.seaLevelK), w.fog = l(a.fog, b.fog);
    w.windDirection = a.windDirection + std::remainder(b.windDirection - a.windDirection, 6.2831853f) * t; // (the short way round)
    return w;
}

float AirState::Density() const {
    ballistics::Atmosphere a;
    a.pressurePa = pressurePa, a.temperatureK = temperatureK, a.humidity = humidity / 100.0f;
    return a.Density();
}
float AirState::SpeedOfSound() const { return dsp::SpeedOfSound(temperatureK); }

EnvironmentField::EnvironmentField(Vec3 origin, Vec3 cell, int nx, int ny, int nz, float ground)
    : m_origin(origin), m_cell(cell), m_nx(std::max(nx, 1)), m_ny(std::max(ny, 1)), m_nz(std::max(nz, 1)), m_ground(ground),
      m_cells(std::size_t(m_nx) * std::size_t(m_ny) * std::size_t(m_nz)) {
    m_from = m_to = weather;
    Update(0.0f, 0.5f);
}

void EnvironmentField::SetTarget(const Weather& target, float seconds) {
    m_from = weather, m_to = target, m_blend = 0.0f, m_blendSeconds = std::max(seconds, 1e-3f);
}

AirState EnvironmentField::Compute(Vec3 p, float sun) const {
    AirState s;
    const Weather& w = weather;
    const float agl = std::max(p.y - m_ground, 0.0f); // above the ground
    const float h = m_ground + agl;                    // altitude
    // temperature: the sea-level mean, the lapse rate, a day / night swing damped by clouds and height, rain cools
    const float diurnal = 6.0f * std::clamp(std::sin(std::clamp(sun, -0.5f, 1.2f)) + 0.1f, -0.6f, 1.0f) * (1.0f - 0.7f * w.cloudCover) * std::exp(-agl / 600.0f);
    s.temperatureK = w.seaLevelK - 0.0065f * h + diurnal - 0.15f * std::min(w.precipitation, 20.0f);
    // pressure: barometric formula with the standard lapse rate
    s.pressurePa = 101325.0f * std::pow(std::max(1.0f - 0.0065f * h / 288.15f, 0.1f), 5.2559f);
    // humidity: thins with height, rises in rain
    s.humidity = std::clamp(w.humidity * std::exp(-agl / 3000.0f) + 10.0f * std::min(w.precipitation, 5.0f) / 5.0f, 1.0f, 100.0f);
    // cloud: a layer between about 0.8 and 3.2 km, its amount from the cover
    s.cloud = agl > 800.0f && agl < 3200.0f ? w.cloudCover * std::clamp(std::min(agl - 800.0f, 3200.0f - agl) / 400.0f, 0.0f, 1.0f) : 0.0f;
    s.precipitation = agl < 3000.0f ? w.precipitation : 0.0f;
    // wind: the log profile over the ground's roughness, referenced to 10 m
    const float z0 = std::max(roughness, 1e-4f);
    const float profile = std::log(std::max(agl, z0 * 1.5f) / z0) / std::log(10.0f / z0);
    const float speed = w.windSpeed * std::clamp(profile, 0.0f, 3.0f);
    s.wind = Vec3{std::cos(w.windDirection), 0.0f, std::sin(w.windDirection)} * speed;
    return s;
}

void EnvironmentField::Update(float dt, float sunElevation) {
    m_time += double(dt), m_sun = sunElevation;
    if (m_blend < 1.0f) {
        m_blend = std::min(1.0f, m_blend + dt / m_blendSeconds);
        const float t = m_blend * m_blend * (3.0f - 2.0f * m_blend);
        weather = Weather::Lerp(m_from, m_to, t);
    }
    for (int z = 0; z < m_nz; ++z) {
        for (int y = 0; y < m_ny; ++y) {
            for (int x = 0; x < m_nx; ++x) {
                const Vec3 p = m_origin + Vec3{(float(x) + 0.5f) * m_cell.x, (float(y) + 0.5f) * m_cell.y, (float(z) + 0.5f) * m_cell.z};
                m_cells[Index(x, y, z)] = Compute(p, sunElevation);
            }
        }
    }
}

AirState EnvironmentField::Sample(Vec3 p) const {
    const float fx = std::clamp((p.x - m_origin.x) / m_cell.x - 0.5f, 0.0f, float(m_nx - 1));
    const float fy = std::clamp((p.y - m_origin.y) / m_cell.y - 0.5f, 0.0f, float(m_ny - 1));
    const float fz = std::clamp((p.z - m_origin.z) / m_cell.z - 0.5f, 0.0f, float(m_nz - 1));
    const int x0 = std::min(int(fx), m_nx - 1), y0 = std::min(int(fy), m_ny - 1), z0 = std::min(int(fz), m_nz - 1);
    const int x1 = std::min(x0 + 1, m_nx - 1), y1 = std::min(y0 + 1, m_ny - 1), z1 = std::min(z0 + 1, m_nz - 1);
    const float tx = fx - float(x0), ty = fy - float(y0), tz = fz - float(z0);
    AirState out;
    out.wind = {}, out.temperatureK = out.pressurePa = out.humidity = 0.0f;
    for (int k = 0; k < 8; ++k) {
        const int xi = (k & 1) ? x1 : x0, yi = (k & 2) ? y1 : y0, zi = (k & 4) ? z1 : z0;
        const float w = ((k & 1) ? tx : 1 - tx) * ((k & 2) ? ty : 1 - ty) * ((k & 4) ? tz : 1 - tz);
        const AirState& c = m_cells[Index(xi, yi, zi)];
        out.wind = out.wind + c.wind * w;
        out.temperatureK += c.temperatureK * w, out.pressurePa += c.pressurePa * w, out.humidity += c.humidity * w;
        out.cloud += c.cloud * w, out.precipitation += c.precipitation * w;
    }
    return out;
}

Vec3 EnvironmentField::WindAt(Vec3 p, double time) const {
    const AirState base = Sample(p);
    // gusts: a few travelling waves riding the mean wind (coherent in space, varying in time), zero mean
    const float speed = base.wind.Length();
    const Vec3 along = speed > 1e-4f ? base.wind * (1.0f / speed) : Vec3{1, 0, 0};
    float gust = 0.0f, cross = 0.0f;
    const float t = float(std::fmod(time, 10000.0));
    static constexpr float kWave[3][3] = {{0.071f, 0.37f, 0.5f}, {0.173f, 0.91f, 0.3f}, {0.031f, 0.13f, 0.2f}}; // spatial freq, temporal freq, weight
    for (const auto& wv : kWave) {
        const float phase = (Dot(p, along) - speed * t) * wv[0] + t * wv[1];
        gust += std::sin(phase) * wv[2];
        cross += std::sin(phase * 1.37f + 1.1f + p.y * 0.05f) * wv[2] * 0.4f;
    }
    const Vec3 side{-along.z, 0.0f, along.x};
    const float scale = weather.gustiness * std::max(speed, 0.5f);
    return base.wind + along * (gust * scale) + side * (cross * scale);
}

ballistics::Atmosphere EnvironmentField::ToBallistics(Vec3 p) const {
    const AirState s = Sample(p);
    ballistics::Atmosphere a;
    a.pressurePa = s.pressurePa, a.temperatureK = s.temperatureK, a.humidity = s.humidity / 100.0f, a.wind = s.wind;
    return a;
}

dsp::Air EnvironmentField::ToAir(Vec3 p) const {
    const AirState s = Sample(p);
    return {s.temperatureK, s.humidity, s.pressurePa};
}

} // namespace macro::world
