#pragma once
// Deformable ground (snow, sand, mud, dirt): a height field over a hard base, with a compaction value per cell.
// Wheels and feet press it down (sinkage grows with pressure, less where it is already packed), leaving ruts and
// footprints; shovels dig and deposit (volume kept); loose material slumps to its angle of repose. Grip and rolling
// resistance come from the material and how packed it is (fresh snow drags, packed snow slips). Changed regions
// are reported so a renderer re-uploads only those. Raycast() plugs into vehicle::Vehicle.

#include <algorithm>
#include <cstdint>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::ground {

struct Material {
    float stiffness = 60000.0f; ///< Pa per metre of sinkage (fresh snow ~ 2e4, sand ~ 1e5, dirt ~ 4e5)
    float maxSinkage = 0.3f;    ///< m: depth of the loose layer that can still be pressed
    float compaction = 0.6f;    ///< how much a full press packs it (0..1)
    float looseGrip = 0.55f, packedGrip = 0.35f; ///< friction coefficients
    float looseResistance = 0.12f, packedResistance = 0.02f; ///< rolling resistance coefficients
    float reposeAngle = 0.6f;   ///< radians: steeper slopes slump
    static Material Snow();
    static Material Sand();
    static Material Mud();
    static Material Dirt();
};

class SoftGround {
public:
    /// width x depth cells of `cellSize` metres, the corner at `origin` (x, z), surface `depth` above `baseHeight`.
    SoftGround(int width, int depth, float cellSize, Vec2 origin, float baseHeight, float layer, Material material);
    Material material;

    float HeightAt(float x, float z) const;   ///< bilinear surface height
    Vec3 NormalAt(float x, float z) const;
    float CompactionAt(float x, float z) const;
    float GripAt(float x, float z) const;
    float ResistanceAt(float x, float z) const;

    /// A contact pressing with `force` N over a disc of `radius`: sinks and packs the cells under it towards the
    /// depth that pressure reaches. Returns the sinkage at the centre (m).
    float Press(Vec2 centre, float radius, float force);
    /// Removes up to `depth` metres (not below the base) inside the disc; returns the volume taken (m^3).
    float Dig(Vec2 centre, float radius, float depth);
    /// Spreads `volume` (m^3) over the disc (loose: un-packed).
    void Deposit(Vec2 centre, float radius, float volume);
    /// One pass of slumping: material flows from cells steeper than the repose angle to their lower neighbours.
    /// Returns the volume moved.
    float Relax(float rate = 0.5f);
    float Volume() const;                     ///< material above the base (m^3)

    struct Contact { float height = 0.0f; float sinkage = 0.0f; float grip = 1.0f; float resistance = 0.0f; Vec3 normal{0, 1, 0}; };
    /// A wheel or foot: presses (radius ~ half the contact patch), and reports what it stands on.
    Contact Touch(Vec3 position, float radius, float load);

    /// A down-cast for vehicle::Vehicle: distance from `from` along `dir` (pointing down) to the surface, its normal
    /// and grip. The vehicle's wheels then press via Touch if the caller wants ruts.
    bool Raycast(Vec3 from, Vec3 dir, float length, float& distance, Vec3& normal, float& grip) const;

    // grid access (rendering, saving)
    int Width() const { return m_w; }
    int Depth() const { return m_d; }
    float CellSize() const { return m_cell; }
    Vec2 Origin() const { return m_origin; }
    float CellHeight(int x, int z) const { return m_height[Idx(x, z)]; }
    float CellCompaction(int x, int z) const { return m_pack[Idx(x, z)]; }
    /// Cells changed since the last call (min x, min z, max x, max z; empty when width <= 0).
    struct Region { int x0 = 0, z0 = 0, x1 = -1, z1 = -1; };
    Region TakeDirty();

private:
    std::size_t Idx(int x, int z) const { return std::size_t(std::clamp(z, 0, m_d - 1)) * std::size_t(m_w) + std::size_t(std::clamp(x, 0, m_w - 1)); }
    void Mark(int x, int z);
    template <typename Fn> void ForDisc(Vec2 centre, float radius, Fn&& fn);
    int m_w, m_d;
    float m_cell, m_base;
    Vec2 m_origin;
    std::vector<float> m_height, m_top, m_pack; ///< surface, the loose level before pressing, compaction
    Region m_dirty;
};

} // namespace macro::ground
