#pragma once
// Live visualiser: world-space lines queued by any module during a frame (physics shapes, AI paths, triggers) and
// drawn on top by the render module while it is on (Ctrl+Shift+V). The engine clears it at the start of each frame;
// producers check `enabled` first so it costs nothing when off.
#include <cmath>
#include <span>
#include <vector>

#include "macro/core/Math.hpp"

namespace macro {

class DebugDraw {
public:
    struct Line { Vec2 a, b; Color color; };

    bool enabled = false;

    void AddLine(Vec2 a, Vec2 b, Color color) { if (enabled) { m_lines.push_back({a, b, color}); } }
    void AddCircle(Vec2 center, float radius, Color color, int segments = 20) {
        if (!enabled) { return; }
        for (int i = 0; i < segments; ++i) {
            const float t0 = 6.2831853f * float(i) / float(segments), t1 = 6.2831853f * float(i + 1) / float(segments);
            m_lines.push_back({center + Vec2{std::cos(t0), std::sin(t0)} * radius, center + Vec2{std::cos(t1), std::sin(t1)} * radius, color});
        }
    }
    /// Closed outline through `points` (or open with loop = false).
    void AddPolygon(std::span<const Vec2> points, Color color, bool loop = true) {
        if (!enabled || points.size() < 2) { return; }
        for (std::size_t i = 0; i + 1 < points.size(); ++i) { m_lines.push_back({points[i], points[i + 1], color}); }
        if (loop) { m_lines.push_back({points.back(), points.front(), color}); }
    }
    void AddBox(Vec2 min, Vec2 max, Color color) {
        const Vec2 p[4] = {min, {max.x, min.y}, max, {min.x, max.y}};
        AddPolygon(p, color);
    }

    std::span<const Line> Lines() const noexcept { return m_lines; }
    void Clear() noexcept { m_lines.clear(); }

private:
    std::vector<Line> m_lines;
};

} // namespace macro
