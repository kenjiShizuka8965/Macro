#include "macro/core/ai/Pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "macro/core/Tilemap.hpp"

namespace macro::ai {
namespace {

constexpr float kSqrt2 = 1.41421356f;
constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, kDy[8] = {0, 0, 1, -1, 1, -1, 1, -1};

float Octile(int dx, int dy) {
    dx = std::abs(dx), dy = std::abs(dy);
    return float(std::max(dx, dy) - std::min(dx, dy)) + kSqrt2 * float(std::min(dx, dy));
}
/// A legal step from (x, y) by (dx, dy): the target open, and for a diagonal both orthogonal cells open too.
bool CanStep(const GridGraph& g, int x, int y, int dx, int dy) {
    if (!g.Open(x + dx, y + dy)) { return false; }
    return dx == 0 || dy == 0 || (g.Open(x + dx, y) && g.Open(x, y + dy));
}
int Sign(int v) { return (v > 0) - (v < 0); }

} // namespace

bool GridGraph::Uniform() const {
    for (std::uint8_t c : cost) { if (c > 1) { return false; } }
    return true;
}

GridGraph GridFromTilemap(const tiles::Tilemap& map, int x0, int y0, int width, int height, std::uint8_t blockMask) {
    GridGraph g(width, height, 1);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) { if (map.FlagsAt(x0 + x, y0 + y) & blockMask) { g.Set(x, y, 0); } }
    }
    return g;
}

// --- A* / JPS ---------------------------------------------------------------------------------------------------------
void Pathfinder::Reset(const GridGraph& graph) {
    const std::size_t n = std::size_t(graph.width) * std::size_t(graph.height);
    if (m_nodes.size() < n) { m_nodes.resize(n); }
    m_width = graph.width, m_height = graph.height;
    if (++m_stamp == 0) { for (Node& node : m_nodes) { node.stamp = 0; } m_stamp = 1; } // (wrapped: one real clear in 4 billion)
    m_heap.clear();
}

void Pathfinder::Push(std::int32_t index, float f) {
    m_heap.push_back({f, index});
    std::push_heap(m_heap.begin(), m_heap.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
}

std::int32_t Pathfinder::Pop() {
    std::pop_heap(m_heap.begin(), m_heap.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    const std::int32_t i = m_heap.back().second;
    m_heap.pop_back();
    return i;
}

PathResult Pathfinder::Find(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& options) {
    if (!graph.Open(start.x, start.y) || !graph.Inside(goal.x, goal.y)) { return {}; }
    if (start == goal) { PathResult r; r.points = {start}, r.found = true; return r; }
    // (partial results want every reachable cell considered: plain A*, whose closed set is all of them)
    const bool jps = options.search == Search::JumpPoint || (options.search == Search::Auto && graph.diagonal && !options.partial && graph.Uniform());
    return jps && graph.diagonal ? Jps(graph, start, goal, options) : AStar(graph, start, goal, options);
}

PathResult Pathfinder::Build(const GridGraph& graph, std::int32_t end, GridPoint start, bool expandJumps) {
    PathResult r;
    std::vector<GridPoint> rev;
    for (std::int32_t i = end; i >= 0; i = m_nodes[std::size_t(i)].parent) {
        rev.push_back({i % graph.width, i / graph.width});
        if (rev.back() == start) { break; }
    }
    std::reverse(rev.begin(), rev.end());
    if (!expandJumps) { r.points = std::move(rev); }
    else {
        for (std::size_t k = 0; k < rev.size(); ++k) {
            if (k == 0) { r.points.push_back(rev[0]); continue; }
            GridPoint p = rev[k - 1];
            const int dx = Sign(rev[k].x - p.x), dy = Sign(rev[k].y - p.y);
            while (!(p == rev[k])) { p.x += dx, p.y += dy, r.points.push_back(p); }
        }
    }
    for (std::size_t k = 1; k < r.points.size(); ++k) {
        const GridPoint a = r.points[k - 1], b = r.points[k];
        r.cost += float(graph.At(b.x, b.y)) * ((a.x != b.x && a.y != b.y) ? kSqrt2 : 1.0f);
    }
    return r;
}

PathResult Pathfinder::AStar(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& o) {
    Reset(graph);
    const int w = graph.width;
    auto index = [w](int x, int y) { return std::int32_t(y * w + x); };
    auto h = [&](int x, int y) { return (graph.diagonal ? Octile(goal.x - x, goal.y - y) : float(std::abs(goal.x - x) + std::abs(goal.y - y))) * o.heuristicWeight; };
    const std::int32_t s = index(start.x, start.y), target = index(goal.x, goal.y);
    m_nodes[std::size_t(s)] = {0.0f, h(start.x, start.y), -1, m_stamp, false};
    Push(s, m_nodes[std::size_t(s)].f);
    std::int32_t best = s;
    float bestH = h(start.x, start.y);
    int expanded = 0;
    const int dirs = graph.diagonal ? 8 : 4;
    while (!m_heap.empty()) {
        const std::int32_t cur = Pop();
        Node& n = m_nodes[std::size_t(cur)];
        if (n.closed) { continue; }
        n.closed = true;
        ++expanded;
        const int x = cur % w, y = cur / w;
        if (const float hh = h(x, y); hh < bestH) { bestH = hh, best = cur; }
        if (cur == target) { PathResult r = Build(graph, cur, start, false); r.found = true, r.expanded = expanded; return r; }
        if (o.maxExpanded > 0 && expanded >= o.maxExpanded) { break; }
        for (int d = 0; d < dirs; ++d) {
            if (!CanStep(graph, x, y, kDx[d], kDy[d])) { continue; }
            const int nx = x + kDx[d], ny = y + kDy[d];
            const std::int32_t ni = index(nx, ny);
            Node& m = m_nodes[std::size_t(ni)];
            const float g = n.g + float(graph.At(nx, ny)) * (d >= 4 ? kSqrt2 : 1.0f);
            if (m.stamp == m_stamp && (m.closed || g >= m.g)) { continue; }
            m = {g, g + h(nx, ny), cur, m_stamp, false};
            Push(ni, m.f);
        }
    }
    PathResult r;
    r.expanded = expanded;
    if (o.partial && best != s) { r = Build(graph, best, start, false), r.partial = true, r.expanded = expanded; }
    return r;
}

// Jump Point Search for 8-neighbour grids without corner cutting (Harabor & Grastien; the "diagonal only when both
// orthogonal cells are open" rules). Iterative, so a long corridor does not recurse.
bool Pathfinder::Jump(const GridGraph& g, int x, int y, int dx, int dy, GridPoint goal, GridPoint& out) const {
    // (x, y) is the cell we step from; returns the next jump point in direction (dx, dy)
    auto straight = [&](int cx, int cy, int sx, int sy, GridPoint& found) {
        for (;;) {
            cx += sx, cy += sy;
            if (!g.Open(cx, cy)) { return false; }
            if (cx == goal.x && cy == goal.y) { found = {cx, cy}; return true; }
            if (sx != 0) {
                if ((g.Open(cx, cy - 1) && !g.Open(cx - sx, cy - 1)) || (g.Open(cx, cy + 1) && !g.Open(cx - sx, cy + 1))) { found = {cx, cy}; return true; }
            } else {
                if ((g.Open(cx - 1, cy) && !g.Open(cx - 1, cy - sy)) || (g.Open(cx + 1, cy) && !g.Open(cx + 1, cy - sy))) { found = {cx, cy}; return true; }
            }
        }
    };
    if (dx == 0 || dy == 0) { return straight(x, y, dx, dy, out); }
    for (;;) {
        if (!CanStep(g, x, y, dx, dy)) { return false; }
        x += dx, y += dy;
        if (x == goal.x && y == goal.y) { out = {x, y}; return true; }
        GridPoint unused;
        if (straight(x, y, dx, 0, unused) || straight(x, y, 0, dy, unused)) { out = {x, y}; return true; }
    }
}

PathResult Pathfinder::Jps(const GridGraph& graph, GridPoint start, GridPoint goal, const Options& o) {
    Reset(graph);
    const int w = graph.width;
    auto index = [w](int x, int y) { return std::int32_t(y * w + x); };
    auto h = [&](int x, int y) { return Octile(goal.x - x, goal.y - y) * o.heuristicWeight; };
    const std::int32_t s = index(start.x, start.y), target = index(goal.x, goal.y);
    m_nodes[std::size_t(s)] = {0.0f, h(start.x, start.y), -1, m_stamp, false};
    Push(s, m_nodes[std::size_t(s)].f);
    std::int32_t best = s;
    float bestH = h(start.x, start.y);
    int expanded = 0;
    int ndx[8], ndy[8];
    while (!m_heap.empty()) {
        const std::int32_t cur = Pop();
        Node& n = m_nodes[std::size_t(cur)];
        if (n.closed) { continue; }
        n.closed = true;
        ++expanded;
        const int x = cur % w, y = cur / w;
        if (const float hh = h(x, y); hh < bestH) { bestH = hh, best = cur; }
        if (cur == target) { PathResult r = Build(graph, cur, start, true); r.found = true, r.expanded = expanded; return r; }
        if (o.maxExpanded > 0 && expanded >= o.maxExpanded) { break; }
        // pruned neighbour directions
        int count = 0;
        auto add = [&](int dx, int dy) { ndx[count] = dx, ndy[count] = dy, ++count; };
        if (n.parent < 0) {
            for (int d = 0; d < 8; ++d) { if (CanStep(graph, x, y, kDx[d], kDy[d])) { add(kDx[d], kDy[d]); } }
        } else {
            const int px = n.parent % w, py = n.parent / w;
            const int dx = Sign(x - px), dy = Sign(y - py);
            if (dx != 0 && dy != 0) {
                const bool v = graph.Open(x, y + dy), hz = graph.Open(x + dx, y);
                if (v) { add(0, dy); }
                if (hz) { add(dx, 0); }
                if (v && hz && graph.Open(x + dx, y + dy)) { add(dx, dy); }
            } else if (dx != 0) {
                const bool next = graph.Open(x + dx, y), up = graph.Open(x, y + 1), down = graph.Open(x, y - 1);
                if (next) {
                    add(dx, 0);
                    if (up && graph.Open(x + dx, y + 1)) { add(dx, 1); }
                    if (down && graph.Open(x + dx, y - 1)) { add(dx, -1); }
                }
                if (up) { add(0, 1); }
                if (down) { add(0, -1); }
            } else {
                const bool next = graph.Open(x, y + dy), right = graph.Open(x + 1, y), left = graph.Open(x - 1, y);
                if (next) {
                    add(0, dy);
                    if (right && graph.Open(x + 1, y + dy)) { add(1, dy); }
                    if (left && graph.Open(x - 1, y + dy)) { add(-1, dy); }
                }
                if (right) { add(1, 0); }
                if (left) { add(-1, 0); }
            }
        }
        for (int k = 0; k < count; ++k) {
            GridPoint jp;
            if (!Jump(graph, x, y, ndx[k], ndy[k], goal, jp)) { continue; }
            const std::int32_t ni = index(jp.x, jp.y);
            Node& m = m_nodes[std::size_t(ni)];
            const float g = n.g + Octile(jp.x - x, jp.y - y);
            if (m.stamp == m_stamp && (m.closed || g >= m.g)) { continue; }
            m = {g, g + h(jp.x, jp.y), cur, m_stamp, false};
            Push(ni, m.f);
        }
    }
    PathResult r;
    r.expanded = expanded;
    if (o.partial && best != s) { r = Build(graph, best, start, true), r.partial = true, r.expanded = expanded; }
    return r;
}

// --- smoothing ------------------------------------------------------------------------------------------------------
bool LineOfSight(const GridGraph& g, GridPoint a, GridPoint b) {
    // grid traversal between cell centres; exactly through a corner needs both cells beside it open
    int x = a.x, y = a.y;
    const int dx = b.x - a.x, dy = b.y - a.y, sx = Sign(dx), sy = Sign(dy);
    const int nx = std::abs(dx), ny = std::abs(dy);
    if (!g.Open(x, y)) { return false; }
    for (int ix = 0, iy = 0; ix < nx || iy < ny;) {
        // compare (ix + 0.5) / nx with (iy + 0.5) / ny without division
        const long long lhs = (2LL * ix + 1) * ny, rhs = (2LL * iy + 1) * nx;
        if (lhs == rhs) { // the line passes exactly through a corner
            if (!g.Open(x + sx, y) || !g.Open(x, y + sy)) { return false; }
            x += sx, y += sy, ++ix, ++iy;
        } else if (lhs < rhs) { x += sx, ++ix; }
        else { y += sy, ++iy; }
        if (!g.Open(x, y)) { return false; }
    }
    return true;
}

std::vector<GridPoint> SmoothPath(const GridGraph& graph, std::span<const GridPoint> path) {
    std::vector<GridPoint> out;
    if (path.empty()) { return out; }
    out.push_back(path[0]);
    std::size_t anchor = 0;
    for (std::size_t i = 2; i < path.size(); ++i) {
        if (!LineOfSight(graph, path[anchor], path[i])) { out.push_back(path[i - 1]), anchor = i - 1; }
    }
    if (path.size() > 1) { out.push_back(path.back()); }
    return out;
}

// --- flow fields ----------------------------------------------------------------------------------------------------
void FlowField::Build(const GridGraph& graph, std::span<const GridPoint> goals) {
    m_width = graph.width, m_height = graph.height;
    const std::size_t n = std::size_t(m_width) * std::size_t(m_height);
    m_distance.assign(n, kInf), m_direction.assign(n, Vec2{0, 0});
    std::vector<std::pair<float, std::int32_t>> heap;
    auto cmp = [](const auto& a, const auto& b) { return a.first > b.first; };
    for (const GridPoint& goal : goals) {
        if (!graph.Open(goal.x, goal.y)) { continue; }
        const std::int32_t i = goal.y * m_width + goal.x;
        m_distance[std::size_t(i)] = 0.0f;
        heap.push_back({0.0f, i});
    }
    std::make_heap(heap.begin(), heap.end(), cmp);
    const int dirs = graph.diagonal ? 8 : 4;
    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), cmp);
        const auto [d, i] = heap.back();
        heap.pop_back();
        if (d > m_distance[std::size_t(i)]) { continue; }
        const int x = i % m_width, y = i / m_width;
        for (int k = 0; k < dirs; ++k) {
            // the reverse step (neighbour -> this cell) costs this cell's cost: walking downhill pays for where it goes
            if (!CanStep(graph, x, y, kDx[k], kDy[k])) { continue; }
            const int nx = x + kDx[k], ny = y + kDy[k];
            const float nd = d + float(graph.At(x, y)) * (k >= 4 ? kSqrt2 : 1.0f);
            float& slot = m_distance[std::size_t(ny * m_width + nx)];
            if (nd < slot) { slot = nd, heap.push_back({nd, ny * m_width + nx}), std::push_heap(heap.begin(), heap.end(), cmp); }
        }
    }
    for (int y = 0; y < m_height; ++y) {
        for (int x = 0; x < m_width; ++x) {
            const float here = m_distance[std::size_t(y * m_width + x)];
            if (!(here < kInf) || here == 0.0f) { continue; }
            float best = here;
            int bx = 0, by = 0;
            for (int k = 0; k < dirs; ++k) {
                if (!CanStep(graph, x, y, kDx[k], kDy[k])) { continue; }
                const float d = m_distance[std::size_t((y + kDy[k]) * m_width + x + kDx[k])];
                if (d < best) { best = d, bx = kDx[k], by = kDy[k]; }
            }
            const float len = std::sqrt(float(bx * bx + by * by));
            if (len > 0) { m_direction[std::size_t(y * m_width + x)] = {float(bx) / len, float(by) / len}; }
        }
    }
}

float FlowField::Distance(int x, int y) const {
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) { return kInf; }
    return m_distance[std::size_t(y * m_width + x)];
}

Vec2 FlowField::Direction(int x, int y) const {
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) { return {0, 0}; }
    return m_direction[std::size_t(y * m_width + x)];
}

Vec2 FlowField::Sample(Vec2 p) const {
    // bilinear between the four nearest cell centres, unreachable cells left out
    const float fx = p.x - 0.5f, fy = p.y - 0.5f;
    const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
    const float tx = fx - float(x0), ty = fy - float(y0);
    Vec2 sum{0, 0};
    float weight = 0.0f;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const int x = x0 + i, y = y0 + j;
            if (!(Distance(x, y) < kInf)) { continue; }
            const float w = (i ? tx : 1.0f - tx) * (j ? ty : 1.0f - ty);
            sum = sum + Direction(x, y) * w, weight += w;
        }
    }
    if (weight <= 0.0f) { return Direction(int(std::floor(p.x)), int(std::floor(p.y))); }
    const float len = std::sqrt(sum.x * sum.x + sum.y * sum.y);
    return len > 1e-6f ? Vec2{sum.x / len, sum.y / len} : Direction(int(std::floor(p.x)), int(std::floor(p.y)));
}

} // namespace macro::ai
