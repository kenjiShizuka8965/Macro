#include "macro/core/ai/Navigation.hpp"

#include <cmath>

namespace macro::ai {

GridPoint GridNavigation::Cell(Vec3 p) const {
    const float u = p.x - m_origin.x, v = m_xy ? p.y - m_origin.y : p.z - m_origin.z;
    return {int(std::floor(u / m_cell)), int(std::floor(v / m_cell))};
}

Vec3 GridNavigation::Centre(GridPoint c, float height) const {
    const float u = m_origin.x + (float(c.x) + 0.5f) * m_cell, v = (float(c.y) + 0.5f) * m_cell;
    return m_xy ? Vec3{u, m_origin.y + v, height} : Vec3{u, height, m_origin.z + v};
}

bool GridNavigation::FindPath(Vec3 start, Vec3 goal, std::vector<Vec3>& out, bool partial) {
    out.clear();
    const GridPoint a = Cell(start), b = Cell(goal);
    Pathfinder::Options options;
    options.partial = partial;
    const PathResult r = m_finder.Find(m_graph, a, b, options);
    if (r.points.empty()) { return false; }
    const std::vector<GridPoint> corners = SmoothPath(m_graph, r.points);
    const float h0 = m_xy ? start.z : start.y, h1 = m_xy ? goal.z : goal.y;
    out.reserve(corners.size());
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const float t = corners.size() > 1 ? float(i) / float(corners.size() - 1) : 0.0f;
        out.push_back(Centre(corners[i], h0 + (h1 - h0) * t));
    }
    out.front() = start; // exact ends (the cells only locate them)
    if (r.found) { out.back() = goal; }
    return r.found;
}

std::optional<Vec3> GridNavigation::NearestWalkable(Vec3 position, float radius) const {
    const GridPoint c = Cell(position);
    if (m_graph.Open(c.x, c.y)) { return position; }
    const int rings = int(std::ceil(radius / m_cell));
    const float height = m_xy ? position.z : position.y;
    std::optional<Vec3> best;
    float bestD = radius * radius;
    for (int r = 1; r <= rings; ++r) { // rings outward; stop after the first ring with a hit beats every further ring
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::abs(dx) != r && std::abs(dy) != r) { continue; }
                if (!m_graph.Open(c.x + dx, c.y + dy)) { continue; }
                const Vec3 p = Centre({c.x + dx, c.y + dy}, height);
                const float d = (p - position).LengthSquared();
                if (d <= bestD) { bestD = d, best = p; }
            }
        }
        if (best && float(r) * m_cell > std::sqrt(bestD) + m_cell) { break; }
    }
    return best;
}

} // namespace macro::ai
