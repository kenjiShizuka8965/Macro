#pragma once
// Grid pathfinding: A* over weighted grids (4 or 8 neighbours, no corner cutting), Jump Point Search for uniform
// grids (same paths, far fewer nodes on open maps), line-of-sight path smoothing, and flow fields (one Dijkstra from
// the goal, then every agent anywhere reads its direction: crowds heading to one place).
//
// A Pathfinder keeps its scratch arrays between searches (stamped, never cleared), so repeated queries allocate
// nothing. Costs: 0 = blocked, 1 = normal, up to 255 = expensive (mud, danger).

#include <cstdint>
#include <span>
#include <vector>

#include "macro/core/Math.hpp"

namespace macro::tiles { class Tilemap; }

namespace macro::ai {

struct GridPoint {
    int x = 0, y = 0;
    bool operator==(const GridPoint&) const = default;
};

struct GridGraph {
    int width = 0, height = 0;
    std::vector<std::uint8_t> cost; ///< width * height, row-major; 0 = blocked
    bool diagonal = true;           ///< 8 neighbours (diagonals only between two open orthogonals)

    GridGraph() = default;
    GridGraph(int w, int h, std::uint8_t fill = 1) : width(w), height(h), cost(std::size_t(w) * std::size_t(h), fill) {}
    bool Inside(int x, int y) const { return x >= 0 && y >= 0 && x < width && y < height; }
    std::uint8_t At(int x, int y) const { return Inside(x, y) ? cost[std::size_t(y) * std::size_t(width) + std::size_t(x)] : 0; }
    bool Open(int x, int y) const { return At(x, y) != 0; }
    void Set(int x, int y, std::uint8_t c) { if (Inside(x, y)) { cost[std::size_t(y) * std::size_t(width) + std::size_t(x)] = c; } }
    bool Uniform() const; ///< every open cell costs 1 (Jump Point Search applies)
};

/// The tilemap's region as a grid: cells whose tiles have any of `blockMask` flags are blocked (Solid by default),
/// the rest cost 1. Grid (0, 0) = tile (region.x, region.y).
GridGraph GridFromTilemap(const tiles::Tilemap& map, int x, int y, int width, int height, std::uint8_t blockMask = 1);

enum class Search : std::uint8_t {
    Auto,      ///< JPS on uniform 8-neighbour grids (unless a partial path is wanted), A* otherwise
    AStar,
    JumpPoint,
};

struct PathResult {
    std::vector<GridPoint> points; ///< start .. goal, every cell (empty when there is no path)
    float cost = 0.0f;             ///< sum of step costs (diagonal steps x sqrt 2)
    int expanded = 0;              ///< nodes taken off the open list (a measure of the work)
    bool found = false;
    bool partial = false;          ///< no path (or maxExpanded hit): `points` leads to the reachable cell nearest the goal
};

class Pathfinder {
public:
    struct Options {
        Search search = Search::Auto;
        int maxExpanded = 0;       ///< 0 = no limit
        bool partial = false;      ///< on failure, return a path to the closest reachable cell
        float heuristicWeight = 1.0f; ///< > 1 trades optimality for speed (weighted A*)
    };
    PathResult Find(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& options);
    PathResult Find(const GridGraph& graph, GridPoint start, GridPoint goal) { return Find(graph, start, goal, Options{}); }

private:
    struct Node { float g = 0, f = 0; std::int32_t parent = -1; std::uint32_t stamp = 0; bool closed = false; };
    void Reset(const GridGraph& graph);
    void Push(std::int32_t index, float f);
    std::int32_t Pop();
    PathResult AStar(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& o);
    PathResult Jps(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& o);
    bool Jump(const GridGraph& g, int x, int y, int dx, int dy, GridPoint goal, GridPoint& out) const;
    PathResult Build(const GridGraph& graph, std::int32_t end, GridPoint start, bool expandJumps);

    std::vector<Node> m_nodes;
    std::vector<std::pair<float, std::int32_t>> m_heap;
    std::uint32_t m_stamp = 0;
    int m_width = 0, m_height = 0;
};

/// True when the straight line between two cell centres touches only open cells (supercover: never squeezes
/// between two diagonal walls).
bool LineOfSight(const GridGraph& graph, GridPoint a, GridPoint b);
/// The path with every point dropped that the line of sight can skip (string pulling): few waypoints, straight runs.
std::vector<GridPoint> SmoothPath(const GridGraph& graph, std::span<const GridPoint> path);

/// Distance-to-goal field over the whole grid and a direction per cell: build once per goal, read per agent.
class FlowField {
public:
    /// Dijkstra from the goals (several = nearest of them). Cells that cannot reach any get infinity.
    void Build(const GridGraph& graph, std::span<const GridPoint> goals);
    float Distance(int x, int y) const;
    /// Unit direction from the cell towards the goal (zero at the goal or when unreachable).
    Vec2 Direction(int x, int y) const;
    /// The direction at a point in cell units (cell (x, y) spans [x, x+1) x [y, y+1)), blended between cells.
    Vec2 Sample(Vec2 position) const;
    int Width() const { return m_width; }
    int Height() const { return m_height; }

private:
    int m_width = 0, m_height = 0;
    std::vector<float> m_distance;
    std::vector<Vec2> m_direction;
};

} // namespace macro::ai
