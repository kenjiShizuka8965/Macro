#pragma once
// Ray-traced acoustics over scene geometry (triangles in a BVH), for the spatial audio module:
//  - occlusion: what fraction of sound passes the surfaces between two points (per-material transmission);
//  - room estimate: rays from the listener give how enclosed the space is, the mean free path and the average
//    absorption -> Eyring reverberation time (RT60 = 0.161 V / (-S ln(1 - a)), with V/S = mean free path / 4,
//    Kuttruff "Room Acoustics") -> reverb parameters; no hand-placed reverb zones needed;
//  - first-order early reflections by the image-source method (Allen & Berkley 1979) on the surfaces the rays find;
//  - materials in three bands (< 800 Hz, 800 Hz - 8 kHz, > 8 kHz: Steam Audio's split) with scattering;
//  - air absorption per band from temperature, humidity and pressure (ISO 9613-1);
//  - the listener's impulse response: image sources to order 3 for the early part, a stochastic ray-traced tail
//    (specular + diffuse bounces) for the rest, as energy per band per millisecond, synthesised into an IR for
//    convolution (PartitionedConvolver).
// Geometry is static once built (rebuild when the level changes). Plain core code: no physics dependency.
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Bvh.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"

namespace macro::dsp {

/// A value per frequency band: low (< 800 Hz), mid (800 Hz - 8 kHz), high (> 8 kHz).
struct Bands {
    float low = 0, mid = 0, high = 0;
    static constexpr Bands All(float v) { return {v, v, v}; }
    constexpr Bands operator*(Bands o) const { return {low * o.low, mid * o.mid, high * o.high}; }
    constexpr Bands operator*(float s) const { return {low * s, mid * s, high * s}; }
    constexpr Bands operator+(Bands o) const { return {low + o.low, mid + o.mid, high + o.high}; }
    constexpr float operator[](int i) const { return i == 0 ? low : i == 1 ? mid : high; }
    constexpr float Mean() const { return (low + mid + high) / 3.0f; }
};
inline constexpr float kBandCentres[3] = {250.0f, 2500.0f, 12000.0f}; ///< Hz, representative of each band

/// Energy fractions: absorbed on reflection, passed through when sound crosses the surface.
struct AcousticMaterial {
    float absorption = 0.1f;    ///< broadband: concrete 0.02, wood 0.1, carpet 0.3, curtains 0.5, open air 1
    float transmission = 0.03f; ///< broadband: thin wall ~0.1, brick ~0.01, glass ~0.05
    Bands absorptionBands{-1, -1, -1};   ///< per band (negative: use the broadband value)
    Bands transmissionBands{-1, -1, -1};
    float scattering = 0.05f;   ///< 0 = mirror-like, 1 = fully diffuse reflection
    Bands Absorption() const { return absorptionBands.low >= 0 ? absorptionBands : Bands::All(absorption); }
    Bands Transmission() const { return transmissionBands.low >= 0 ? transmissionBands : Bands::All(transmission); }
    /// Presets (Steam Audio's material table).
    static AcousticMaterial Generic();
    static AcousticMaterial Brick();
    static AcousticMaterial Concrete();
    static AcousticMaterial Ceramic();
    static AcousticMaterial Gravel();
    static AcousticMaterial Carpet();
    static AcousticMaterial Glass();
    static AcousticMaterial Plaster();
    static AcousticMaterial Wood();
    static AcousticMaterial Metal();
    static AcousticMaterial Rock();
};

/// The air sound travels through (ISO 9613-1 absorption).
struct Air {
    float temperatureK = 293.15f;
    float humidity = 50.0f;      ///< relative, percent
    float pressurePa = 101325.0f;
};
/// Attenuation coefficient in dB per metre at frequency `hz` (ISO 9613-1).
float AirAbsorptionDb(float hz, const Air& air);
/// Energy fraction per band left after `distance` metres of air.
Bands AirGain(float distance, const Air& air);

class AcousticScene : public IOcclusionQuery {
public:
    std::uint16_t AddMaterial(const AcousticMaterial& m);
    /// Triangles (3 indices each) already in world space.
    void AddMesh(std::span<const Vec3> positions, std::span<const std::uint32_t> indices, std::uint16_t material = 0);
    void Build();
    void Clear();
    std::size_t TriangleCount() const { return m_tris.size(); }

    struct Hit {
        float t = 0;
        Vec3 normal{}; ///< facing the ray's origin
        std::uint32_t triangle = 0;
    };
    /// Nearest surface along origin + t * direction (unit), t in (0, maxT].
    bool Raycast(Vec3 origin, Vec3 direction, float maxT, Hit& hit) const;
    /// Product of the transmissions of every surface between a and b (1 = clear).
    float Transmission(Vec3 a, Vec3 b) const;
    Bands TransmissionBands(Vec3 a, Vec3 b) const;
    const AcousticMaterial& MaterialOf(std::uint32_t triangle) const { return m_materials[m_tris[triangle].material]; }
    float Occlusion(Vec3 listener, Vec3 emitter) const override { return 1.0f - Transmission(listener, emitter); }

    struct Room {
        float enclosure = 0;     ///< fraction of rays that hit a surface within maxDistance (0 outdoors .. 1 closed)
        float meanFreePath = 0;  ///< metres (mean hit distance)
        float absorption = 0;    ///< mean absorption of the surfaces hit
        float rt60 = 0;          ///< seconds (Eyring)
        Reverb::Params reverb{}; ///< Freeverb settings giving about that RT60
        float amount = 0;        ///< how much of the environment reverb to use (= enclosure)
    };
    Room EstimateRoom(Vec3 listener, int rays = 64, float maxDistance = 60.0f) const;

    struct Reflection {
        Vec3 point{};         ///< where the sound bounces
        Vec3 direction{};     ///< from the listener towards the bounce (unit)
        float delay = 0;      ///< seconds after the direct sound
        float gain = 0;       ///< amplitude relative to the direct sound
    };
    /// First-order specular reflections emitter -> surface -> listener on up to out.size() distinct planes found
    /// by `rays` probes from the listener. Returns how many were written (strongest first).
    std::size_t EarlyReflections(Vec3 listener, Vec3 emitter, std::span<Reflection> out, int rays = 64) const;

    // ---- impulse responses ----------------------------------------------------------------------------------------
    struct ResponseSettings {
        int imageOrder = 3;          ///< specular image sources up to this many bounces
        int tailRays = 4096;         ///< stochastic rays from the emitter for the late part
        int maxBounces = 60;
        float duration = 1.5f;       ///< seconds of response
        float binSeconds = 0.001f;
        float listenerRadius = 0.5f; ///< the receiving sphere for the rays
        Air air;
        std::uint32_t seed = 1;
    };
    struct Arrival { float time = 0; Bands energy{}; Vec3 direction{}; int order = 0; }; ///< direction: from the listener
    struct EnergyResponse {
        float binSeconds = 0.001f;
        std::vector<Bands> energy;     ///< per bin, relative to the direct sound's energy at 1 m (1 / d^2 law)
        std::vector<Arrival> specular; ///< the direct sound and image-source reflections (also folded into energy)
    };
    EnergyResponse ComputeResponse(Vec3 listener, Vec3 emitter, const ResponseSettings& settings) const;
    /// A mono impulse response at `sampleRate` from an energy response: the specular arrivals as band-filtered taps,
    /// the rest as noise shaped per band by the energy envelope.
    static std::vector<float> SynthesizeIR(const EnergyResponse& response, int sampleRate, std::uint32_t seed = 1);
    /// Reverberation time of one band (0 low, 1 mid, 2 high) from the energy decay (Schroeder integral, T30 x 2).
    static float DecayTime(const EnergyResponse& response, int band);

    float speedOfSound = SpeedOfSound(); ///< m/s for reflection delays and pre-delay (set from the air's temperature)
    /// Unit directions spread evenly over the sphere (Fibonacci lattice), the same set every call.
    static Vec3 SphereDirection(int i, int count);

private:
    struct Tri { Vec3 a, e1, e2, n; std::uint16_t material; };
    bool HitTri(const Tri& tri, Vec3 o, Vec3 d, float maxT, float& t) const;
    std::vector<Tri> m_tris;
    std::vector<AcousticMaterial> m_materials{AcousticMaterial{}};
    Bvh m_bvh;
};

} // namespace macro::dsp
