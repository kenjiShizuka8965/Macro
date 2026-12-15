#pragma once
// Voxel worlds: sparse chunks of material ids (+ density for smooth terrain), edited at run time, meshed on worker
// threads (greedy for blocks, surface nets / dual contouring for smooth), with LOD rings, physics colliders from the
// same meshes and streaming to disk. Design notes: docs/design/LaterSystems.md#voxels.
#include <cstdint>
#include <functional>
#include <optional>

#include "macro/core/Math3D.hpp"

namespace macro {

struct VoxelWorldSettings {
    int chunkSize = 32;            ///< voxels per chunk edge
    float voxelSize = 0.5f;        ///< metres
    bool smooth = false;           ///< density field (surface nets) instead of blocks (greedy meshing)
    int lodRings = 4;              ///< each ring halves the resolution
    int viewDistanceChunks = 16;
};

struct VoxelHit {
    Vec3 position, normal;
    std::uint16_t material = 0;
};

class IVoxelWorld {
public:
    virtual ~IVoxelWorld() = default;
    /// The material at a voxel (0 = air) and editing (single voxels and shapes; marks chunks for remeshing).
    virtual std::uint16_t Get(int x, int y, int z) const = 0;
    virtual void Set(int x, int y, int z, std::uint16_t material) = 0;
    virtual void FillSphere(Vec3 centre, float radius, std::uint16_t material) = 0; ///< 0 = carve
    virtual void FillBox(Vec3 min, Vec3 max, std::uint16_t material) = 0;
    /// Procedural generation for chunks never edited: called on workers, must be deterministic.
    virtual void SetGenerator(std::function<std::uint16_t(int x, int y, int z)> generator) = 0;
    virtual std::optional<VoxelHit> Raycast(Vec3 origin, Vec3 direction, float maxDistance) const = 0;
    /// Streams and meshes around the viewer (call each frame), then submits visible chunk meshes for drawing.
    virtual void Update(Vec3 viewer) = 0;
    virtual bool Save(const char* folder) const = 0;
    virtual bool Load(const char* folder) = 0;
};

} // namespace macro
