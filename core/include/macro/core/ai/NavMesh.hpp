#pragma once
// NavMeshNavigation: INavigation over a navigation mesh built from level geometry (Recast + Detour, zlib licence,
// vendor/recastnavigation). Build() voxelises the triangles for an agent of a given size (radius, height, step,
// slope), keeps the walkable surface, carves the agent's radius off walls and returns the polygons Detour searches.
// For multi-floor 3D levels, ramps and stairs; grids (GridNavigation) stay the better fit for tile games.
//
//   NavMeshSettings s;                 // defaults: a human (0.4 m radius, 1.8 m tall, 0.4 m steps, 45 degree slopes)
//   auto nav = NavMeshNavigation::Build(vertices, indices, s, &error);
//   std::vector<Vec3> path;
//   nav->FindPath(from, to, path);     // corner points, ready for Steering's FollowPath
//
// One tile, built at load time (milliseconds for a room, ~0.1-1 s for a large level). Rebuild when the level changes.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "macro/core/ai/Navigation.hpp"

namespace macro::ai {

struct NavMeshSettings {
    float cellSize = 0.2f;          ///< m, voxel width (smaller = closer to the walls, slower to build)
    float cellHeight = 0.1f;        ///< m, voxel height
    float agentRadius = 0.4f, agentHeight = 1.8f, agentMaxClimb = 0.4f;
    float agentMaxSlope = 45.0f;    ///< degrees
    float regionMinSize = 8.0f;     ///< cells^0.5: islands smaller than this are dropped
    float regionMergeSize = 20.0f;
    float edgeMaxLength = 12.0f;    ///< m
    float edgeMaxError = 1.3f;      ///< cells: how far simplified edges may stray
    float detailSampleDistance = 6.0f, detailSampleMaxError = 1.0f; ///< cells (height detail)
    int maxSearchNodes = 2048;
};

class NavMeshNavigation final : public INavigation {
public:
    ~NavMeshNavigation() override;
    /// Triangles (counter-clockwise seen from above are walkable when not too steep); null on failure.
    static std::unique_ptr<NavMeshNavigation> Build(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices,
                                                    const NavMeshSettings& settings = {}, std::string* error = nullptr);

    bool FindPath(Vec3 start, Vec3 goal, std::vector<Vec3>& out, bool partial = false) override;
    bool Walkable(Vec3 position) const override;
    std::optional<Vec3> NearestWalkable(Vec3 position, float radius) const override;
    bool StraightWalk(Vec3 a, Vec3 b) const override;

    int PolygonCount() const;
    /// The walkable surface as triangles (3 points each), for debug drawing.
    void DebugTriangles(std::vector<Vec3>& out) const;

private:
    NavMeshNavigation();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace macro::ai
