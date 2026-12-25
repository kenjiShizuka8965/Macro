#pragma once
// Projectiles for shooters and mil-sims (docs/design/AuthoritativeSim.md): point-mass ballistics with drag from a
// standard drag function (G1 / G7 against Mach), air density from pressure, temperature and humidity, wind and
// gravity; each step's flight is swept as a segment against the terrain (a heightfield), the world (boxes in a BVH)
// and hitboxes (capsules), with lag compensation from a hitbox history. Structure of arrays, fixed steps,
// deterministic for the same inputs.
//
//   ballistics::ProjectileSystem shots;
//   shots.ammo.push_back({0.151f, ballistics::DragModel::G7});         // 5.56 mm M855: G7 BC 0.151 lb/in^2
//   shots.terrain = &heightfield;  shots.world = &bvh;  shots.worldBoxes = boxes;
//   shots.Spawn(fireTime, muzzle, direction * 940.0f, 0, shooterId, shooterViewDelay);  // exact time inside a tick
//   each tick:  hitboxHistory.Record(now, capsules);  shots.hitboxes = &hitboxHistory;
//               shots.Step(now, 1.0f / 240, impacts);                 // flies everything to now + dt
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "macro/core/Bvh.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::ballistics {

/// Air: pressure (Pa), temperature (K), relative humidity (0..1), wind (m/s, the direction the air moves).
struct Atmosphere {
    float pressurePa = 101325.0f, temperatureK = 288.15f, humidity = 0.0f;
    Vec3 wind{};
    float Density() const;      ///< kg/m^3 (moist air: water vapour is lighter than dry air)
    float SpeedOfSound() const; ///< m/s
};

enum class DragModel : std::uint8_t { G1, G7 };
/// The standard drag function's coefficient at a Mach number (Lowry 1965 tables; linear between points).
float DragCoefficient(DragModel model, float mach);

struct Ammo {
    float ballisticCoefficient = 0.151f; ///< lb/in^2, against `model` (as printed on ammunition boxes); 0 = no drag
    DragModel model = DragModel::G7;
    float maxSeconds = 8.0f;             ///< flights longer than this end (Impact::What::Expired)
};

struct Capsule {
    Vec3 a, b;           ///< the axis's ends
    float radius = 0.1f;
    std::uint32_t id = 0; ///< (the player / limb it belongs to)
};

/// Terrain heights on a regular grid (row z, column x), cell `cellSize` metres, corner (0, 0) at `origin` (x, z).
struct Heightfield {
    int width = 0, depth = 0;
    float cellSize = 1.0f;
    Vec2 origin{};
    std::span<const float> heights;
    float HeightAt(float x, float z) const; ///< bilinear; outside: the nearest edge
    /// The first point where the segment p0 -> p1 goes under the surface: t (0..1) and true, else false.
    bool Segment(Vec3 p0, Vec3 p1, float& t) const;
};

/// Hitboxes over time (the last `seconds`), for lag compensation: a shot is tested against the hitboxes as the
/// shooter saw them (`viewDelay` seconds before the server's time).
class HitboxHistory {
public:
    float seconds = 1.0f;
    void Record(double time, std::span<const Capsule> capsules); ///< the same capsules (count, order) each time
    /// The capsules at `time`, interpolated between the two nearest records (clamped to the oldest / newest).
    void At(double time, std::vector<Capsule>& out) const;
    bool Empty() const { return m_frames.empty(); }
private:
    struct Frame { double time; std::vector<Capsule> capsules; };
    std::vector<Frame> m_frames; ///< oldest first
};

struct Impact {
    enum class What : std::uint8_t { Terrain, World, Hitbox, Expired } what = What::Terrain;
    std::uint32_t projectile = 0, owner = 0;
    std::uint32_t id = 0;  ///< World: the box index; Hitbox: Capsule::id
    Vec3 point{}, velocity{};
    double time = 0.0;     ///< when it hit
};

class ProjectileSystem {
public:
    std::vector<Ammo> ammo;
    Atmosphere atmosphere;
    /// Optional: the air at a point (an atmosphere field); null = `atmosphere` everywhere.
    std::function<Atmosphere(Vec3)> atmosphereAt;
    Vec3 gravity{0.0f, -9.80665f, 0.0f};
    const Heightfield* terrain = nullptr;
    const Bvh* world = nullptr;          ///< over `worldBoxes`
    std::span<const Aabb> worldBoxes;
    const HitboxHistory* hitboxes = nullptr;

    /// A shot fired at `time` (may be inside the coming step: it then flies only the part after `time`). `viewDelay`:
    /// how far behind the server's time the shooter saw the others (lag compensation). Returns its id.
    std::uint32_t Spawn(double time, Vec3 position, Vec3 velocity, std::uint16_t ammoType, std::uint32_t owner, float viewDelay = 0.0f);
    /// Flies every shot to `now + dt` (from its own time), sweeping each step's segment; hits and expiries are appended
    /// to `out` and those shots removed.
    void Step(double now, float dt, std::vector<Impact>& out);
    std::size_t Count() const { return m_id.size(); }
    /// The live shots' positions (a tracer renderer draws them), in the order of Ids().
    std::span<const float> X() const { return m_px; }
    std::span<const float> Y() const { return m_py; }
    std::span<const float> Z() const { return m_pz; }
    std::span<const std::uint32_t> Ids() const { return m_id; }

private:
    void Remove(std::size_t i);
    // structure of arrays (one entry per live shot)
    std::vector<float> m_px, m_py, m_pz, m_vx, m_vy, m_vz, m_delay;
    std::vector<double> m_time, m_born;
    std::vector<std::uint32_t> m_id, m_owner;
    std::vector<std::uint16_t> m_ammo;
    std::uint32_t m_next = 1;
    // hitboxes per view delay (5 ms buckets) for this step, with their broad phase
    struct HitboxSet { int bucket = 0; bool used = false; std::vector<Capsule> capsules; std::vector<Aabb> boxes; Bvh bvh; };
    std::vector<HitboxSet> m_sets;
};

/// Where a segment p0 -> p1 first touches a capsule: t (0..1) and true, else false.
bool SegmentCapsule(Vec3 p0, Vec3 p1, const Capsule& c, float& t);

} // namespace macro::ballistics
