#pragma once
// INavigation: where an agent can walk and how to get there, in world space, whatever the backend. Game code (AI,
// steering, click-to-move) talks to this; the backend is chosen per game or level:
//   GridNavigation - a GridGraph laid on the x/z plane (2D games use x/y with `planeXY`); A* / JPS + smoothing.
//   (later) a navmesh backend (Recast/Detour or our own) for multi-floor 3D levels, behind the same calls.
// Paths come back as corner points (start .. goal), ready for Steering's FollowPath.

#include <optional>
#include <utility>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/core/ai/Pathfinding.hpp"

namespace macro::ai {

class INavigation {
public:
    virtual ~INavigation() = default;
    /// Corner points from `start` to `goal` (empty and false when unreachable). With `partial`, an unreachable goal
    /// gives the path to the nearest reachable spot instead (still returns false).
    virtual bool FindPath(Vec3 start, Vec3 goal, std::vector<Vec3>& out, bool partial = false) = 0;
    virtual bool Walkable(Vec3 position) const = 0;
    /// The closest walkable point within `radius` (none if there is none).
    virtual std::optional<Vec3> NearestWalkable(Vec3 position, float radius) const = 0;
    /// Can an agent walk straight from `a` to `b`?
    virtual bool StraightWalk(Vec3 a, Vec3 b) const = 0;
};

class GridNavigation final : public INavigation {
public:
    /// Cell (0,0)'s corner sits at `origin`; cells are `cellSize` wide. Heights (y, or z with planeXY) come from the
    /// query points: a grid is flat.
    GridNavigation(GridGraph graph, Vec3 origin, float cellSize, bool planeXY = false)
        : m_graph(std::move(graph)), m_origin(origin), m_cell(cellSize), m_xy(planeXY) {}

    bool FindPath(Vec3 start, Vec3 goal, std::vector<Vec3>& out, bool partial = false) override;
    bool Walkable(Vec3 position) const override { const GridPoint c = Cell(position); return m_graph.Open(c.x, c.y); }
    std::optional<Vec3> NearestWalkable(Vec3 position, float radius) const override;
    bool StraightWalk(Vec3 a, Vec3 b) const override { return LineOfSight(m_graph, Cell(a), Cell(b)); }

    GridGraph& Graph() { return m_graph; } ///< edit costs at run time (doors, mud); the next query sees them
    GridPoint Cell(Vec3 p) const;
    Vec3 Centre(GridPoint c, float height) const;

private:
    GridGraph m_graph;
    Vec3 m_origin;
    float m_cell;
    bool m_xy;
    Pathfinder m_finder;
};

} // namespace macro::ai
