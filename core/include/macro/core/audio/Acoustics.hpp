#pragma once
// Ray-traced acoustics over scene geometry (triangles in a BVH), for the spatial audio module:
//  - occlusion: what fraction of sound passes the surfaces between two points (per-material transmission);
//  - room estimate: rays from the listener give how enclosed the space is, the mean free path and the average
//    absorption -> Eyring reverberation time (RT60 = 0.161 V / (-S ln(1 - a)), with V/S = mean free path / 4,
//    Kuttruff "Room Acoustics") -> reverb parameters; no hand-placed reverb zones needed;
//  - first-order early reflections by the image-source method (Allen & Berkley 1979) on the surfaces the rays find.
// Geometry is static once built (rebuild when the level changes). Plain core code: no physics dependency.
#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Bvh.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"

namespace macro::dsp {

/// Energy fractions: absorbed on reflection, passed through when sound crosses the surface.
struct AcousticMaterial {
    float absorption = 0.1f;    ///< concrete 0.02, wood 0.1, carpet 0.3, curtains 0.5, open air 1
    float transmission = 0.03f; ///< thin wall ~0.1, brick ~0.01, glass ~0.05
};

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
