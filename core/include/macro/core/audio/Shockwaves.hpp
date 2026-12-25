#pragma once
// Shock-wave sounds that are not recordings played back: the physics decides when they arrive and what they sound
// like at the listener.
//   crack    a supersonic bullet's Mach cone: the arrival time and the point it was "emitted" from (which is not the
//            gun), and the N-wave's peak and length from Whitham's theory (miss distance, calibre, length, Mach)
//   blast    a free-air explosion: peak overpressure and positive-phase duration from the scaled distance
//            (Kinney & Graham), and its Friedlander waveform
//   thunder  a lightning channel as a tortuous 3D path; every segment's N-wave arrives at its own distance / c and
//            air absorption over that distance takes the highs: a near crack, then the long rumble
// Outputs are pressure waveforms (Pa) at a sample rate; scale to the mixer as you like.

#include <cstdint>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/audio/Acoustics.hpp"

namespace macro::dsp {

/// An N-wave: a jump to +peak, a straight fall to -peak over `seconds`, a jump back to 0 (rise times one sample).
std::vector<float> NWave(float peakPa, float seconds, int sampleRate);

struct Crack {
    bool heard = false;       ///< false when the bullet is subsonic or the cone never reaches the listener
    float arrival = 0.0f;     ///< seconds after the shot
    Vec3 origin{};            ///< where on the trajectory the shock that arrives was born (sounds come from here)
    float missDistance = 0.0f;///< closest approach of the trajectory (m)
    float peakPa = 0.0f, duration = 0.0f; ///< N-wave (Whitham)
};
/// A straight trajectory from `muzzle` along unit `direction` at `speed` m/s (projectile `diameter` and `length`
/// in metres; 5.56 mm NATO ~ 0.0057 / 0.023).
Crack BulletCrack(Vec3 muzzle, Vec3 direction, float speed, Vec3 listener, float diameter = 0.0057f, float length = 0.023f,
                  float soundSpeed = 343.0f, float ambientPa = 101325.0f);

struct Blast {
    float arrival = 0.0f;     ///< seconds (at the speed of sound; strong shocks near the charge travel faster)
    float peakPa = 0.0f;      ///< overpressure
    float duration = 0.0f;    ///< positive phase, seconds
    float scaledDistance = 0.0f; ///< Z = R / W^(1/3), m / kg^(1/3)
};
Blast BlastAt(float distance, float tntKg, float soundSpeed = 343.0f, float ambientPa = 101325.0f);
/// The Friedlander pressure curve with a negative phase (seconds of output).
std::vector<float> BlastWaveform(const Blast& blast, float seconds, int sampleRate);

struct ThunderSettings {
    Vec3 cloud{0, 2000, 0}, ground{0, 0, 0}; ///< the channel's ends
    int segments = 600;
    float tortuosity = 0.35f;  ///< how much the channel wanders (radians of turn per segment)
    float peakPa = 30.0f;      ///< per-segment N-wave peak at 1 m before spreading
    Air air;
    std::uint32_t seed = 1;
};
/// Thunder heard at `listener`: `seconds` long from the stroke.
std::vector<float> Thunder(const ThunderSettings& s, Vec3 listener, float seconds, int sampleRate);

} // namespace macro::dsp
