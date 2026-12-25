#include "macro/core/ai/Steering.hpp"

#include <algorithm>
#include <cmath>

namespace macro::ai {
namespace {

constexpr float kEps = 1e-5f;
float Det(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
constexpr float kReaction = 0.1f; // seconds to reach the desired velocity (then limited by maxForce)
Vec2 Desired(const Mover& m, Vec2 direction, float speed) { return ((direction.Normalized() * speed - m.velocity) / kReaction).ClampedLength(m.maxForce); }

} // namespace

Vec2 Seek(const Mover& m, Vec2 target) { return Desired(m, target - m.position, m.maxSpeed); }

Vec2 Flee(const Mover& m, Vec2 threat, float panicDistance) {
    const Vec2 away = m.position - threat;
    if (away.LengthSq() > panicDistance * panicDistance) { return {}; }
    return Desired(m, away, m.maxSpeed);
}

Vec2 Arrive(const Mover& m, Vec2 target, float slowRadius) {
    const Vec2 to = target - m.position;
    const float d = to.Length();
    // the speed that still stops in time under maxForce, capped by the slow-down ramp: no overshoot
    const float braking = std::sqrt(2.0f * m.maxForce * 0.8f * d);
    const float speed = std::min({m.maxSpeed, slowRadius > 0 ? m.maxSpeed * d / slowRadius : m.maxSpeed, braking});
    if (d < 1e-4f) { return (-m.velocity / kReaction).ClampedLength(m.maxForce); }
    return Desired(m, to, speed);
}

Vec2 Pursue(const Mover& m, const Mover& quarry, float maxPrediction) {
    const Vec2 to = quarry.position - m.position;
    const float speed = std::max(m.velocity.Length(), m.maxSpeed * 0.5f);
    const float t = std::min(to.Length() / std::max(speed, kEps), maxPrediction);
    return Seek(m, quarry.position + quarry.velocity * t);
}

Vec2 Evade(const Mover& m, const Mover& threat, float maxPrediction) {
    const Vec2 to = threat.position - m.position;
    const float t = std::min(to.Length() / std::max(threat.maxSpeed, kEps), maxPrediction);
    return Flee(m, threat.position + threat.velocity * t);
}

Vec2 Wander(const Mover& m, WanderState& s, float dt, float distance, float radius, float jitter) {
    s.seed ^= s.seed << 13, s.seed ^= s.seed >> 17, s.seed ^= s.seed << 5;
    const float r = float(s.seed & 0xffffff) / float(0xffffff) * 2.0f - 1.0f;
    s.angle = std::clamp(s.angle + r * jitter * dt, -3.14159265f, 3.14159265f);
    const Vec2 heading = m.velocity.LengthSq() > 1e-6f ? m.velocity.Normalized() : Vec2{1, 0};
    const Vec2 target = m.position + heading * distance + Vec2::FromAngle(heading.Angle() + s.angle) * radius;
    return Seek(m, target);
}

Vec2 FollowPath(const Mover& m, std::span<const Vec2> path, PathFollow& s, float reachRadius, float slowRadius) {
    if (path.empty()) { s.finished = true; return Arrive(m, m.position, 1.0f); }
    if (s.next >= path.size()) { s.next = s.loop ? 0 : path.size() - 1; }
    const bool last = !s.loop && s.next == path.size() - 1;
    if (!last && Vec2::DistanceSq(m.position, path[s.next]) < reachRadius * reachRadius) {
        s.next = s.next + 1 < path.size() ? s.next + 1 : 0;
    }
    if (!s.loop && s.next == path.size() - 1) {
        s.finished = Vec2::DistanceSq(m.position, path.back()) < 0.05f * 0.05f && m.velocity.LengthSq() < 0.01f;
        return Arrive(m, path.back(), slowRadius);
    }
    return Seek(m, path[s.next]);
}

Vec2 AvoidObstacles(const Mover& m, std::span<const Circle> obstacles, float lookAhead) {
    const float speed = m.velocity.Length();
    if (speed < kEps) { return {}; }
    const Vec2 heading = m.velocity / speed, side = heading.Perp();
    const float reach = speed * lookAhead + m.radius;
    float nearest = reach;
    Vec2 force{};
    for (const Circle& c : obstacles) { // touching already: straight out, whatever the heading
        const Vec2 out = m.position - c.centre;
        const float gap = out.Length() - c.radius - m.radius;
        if (gap < 0.1f) { return (out.Normalized() * m.maxForce).ClampedLength(m.maxForce); }
    }
    for (const Circle& c : obstacles) {
        const Vec2 rel = c.centre - m.position;
        const float ahead = rel.Dot(heading);
        if (ahead < 0 || ahead > nearest + c.radius) { continue; }
        const float lateral = rel.Dot(side), clearance = c.radius + m.radius;
        if (std::fabs(lateral) >= clearance) { continue; }
        // the closer and more central, the harder it pushes sideways (and brakes a little)
        nearest = ahead;
        const float urgency = std::clamp((reach - ahead) / reach * 2.0f, 0.3f, 1.0f);
        force = side * ((lateral > 0 ? -1.0f : 1.0f) * m.maxForce * urgency) - heading * (m.maxForce * 0.3f * urgency);
    }
    return force.ClampedLength(m.maxForce);
}

Vec2 AvoidWalls(const Mover& m, std::span<const Segment> walls, float lookAhead) {
    const float speed = m.velocity.Length();
    if (speed < kEps) { return {}; }
    const Vec2 heading = m.velocity / speed;
    const float len = speed * lookAhead + m.radius;
    const Vec2 feelers[3] = {heading * len, heading.Rotated(0.6f) * (len * 0.6f), heading.Rotated(-0.6f) * (len * 0.6f)};
    Vec2 force{};
    for (const Vec2& f : feelers) {
        const Vec2 tip = m.position + f;
        float bestT = 2.0f;
        Vec2 normal{};
        for (const Segment& w : walls) {
            const Vec2 e = w.b - w.a, d = tip - m.position;
            const float denom = Det(d, e);
            if (std::fabs(denom) < kEps) { continue; }
            const float t = Det(w.a - m.position, e) / denom, u = Det(w.a - m.position, d) / denom;
            if (t < 0 || t > 1 || u < 0 || u > 1 || t >= bestT) { continue; }
            bestT = t;
            normal = e.Perp().Normalized();
            if (normal.Dot(d) > 0) { normal = -normal; }
        }
        if (bestT <= 1.0f) { force = force + normal * (m.maxForce * (1.0f - bestT) * 1.5f); }
    }
    return force.ClampedLength(m.maxForce);
}

Vec2 Separation(const Mover& m, std::span<const Mover> neighbours, float radius) {
    Vec2 push{};
    for (const Mover& o : neighbours) {
        const Vec2 away = m.position - o.position;
        const float d2 = away.LengthSq();
        if (d2 < 1e-10f || d2 > radius * radius) { continue; } // (itself, or out of range)
        push = push + away / d2; // 1/d falloff
    }
    return push.LengthSq() > 0 ? Desired(m, push, m.maxSpeed) : Vec2{};
}

Vec2 Alignment(const Mover& m, std::span<const Mover> neighbours, float radius) {
    Vec2 sum{};
    int n = 0;
    for (const Mover& o : neighbours) {
        const float d2 = Vec2::DistanceSq(m.position, o.position);
        if (d2 < 1e-10f || d2 > radius * radius) { continue; }
        sum = sum + o.velocity, ++n;
    }
    return n ? Desired(m, sum, m.maxSpeed) : Vec2{};
}

Vec2 Cohesion(const Mover& m, std::span<const Mover> neighbours, float radius) {
    Vec2 sum{};
    int n = 0;
    for (const Mover& o : neighbours) {
        const float d2 = Vec2::DistanceSq(m.position, o.position);
        if (d2 < 1e-10f || d2 > radius * radius) { continue; }
        sum = sum + o.position, ++n;
    }
    return n ? Seek(m, sum / float(n)) : Vec2{};
}

Vec2 SteeringBlend::Weighted(float maxForce) const {
    Vec2 sum{};
    for (const Item& i : m_items) { sum = sum + i.force; }
    return sum.ClampedLength(maxForce);
}

Vec2 SteeringBlend::Prioritised(float maxForce) const {
    std::vector<Item> items = m_items;
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.priority > b.priority; });
    Vec2 total{};
    float left = maxForce;
    for (std::size_t i = 0; i < items.size() && left > kEps;) {
        Vec2 group{}; // one priority level together
        const int p = items[i].priority;
        for (; i < items.size() && items[i].priority == p; ++i) { group = group + items[i].force; }
        const float len = group.Length();
        if (len <= left) { total = total + group, left -= len; }
        else { total = total + group * (left / len), left = 0; }
    }
    return total;
}

void Integrate(Mover& m, Vec2 force, float dt) {
    m.velocity = (m.velocity + force.ClampedLength(m.maxForce) * dt).ClampedLength(m.maxSpeed);
    m.position = m.position + m.velocity * dt;
}

// --- neighbour grid -------------------------------------------------------------------------------------------------
std::uint32_t NeighbourGrid::Bucket(int cx, int cy) const {
    return (std::uint32_t(cx) * 73856093u ^ std::uint32_t(cy) * 19349663u) & m_mask;
}

void NeighbourGrid::Build(std::span<const Vec2> positions, float cellSize) {
    m_cell = std::max(cellSize, 1e-3f);
    std::uint32_t size = 16;
    while (size < positions.size() * 2) { size <<= 1; }
    m_mask = size - 1;
    m_head.assign(size, 0xffffffffu);
    m_next.resize(positions.size());
    m_positions.assign(positions.begin(), positions.end());
    for (std::uint32_t i = 0; i < positions.size(); ++i) {
        const std::uint32_t b = Bucket(int(std::floor(positions[i].x / m_cell)), int(std::floor(positions[i].y / m_cell)));
        m_next[i] = m_head[b], m_head[b] = i;
    }
}

void NeighbourGrid::Query(Vec2 p, float radius, std::size_t max, std::size_t skip, std::vector<std::uint32_t>& out) const {
    out.clear();
    if (m_positions.empty() || max == 0) { return; }
    const int x0 = int(std::floor((p.x - radius) / m_cell)), x1 = int(std::floor((p.x + radius) / m_cell));
    const int y0 = int(std::floor((p.y - radius) / m_cell)), y1 = int(std::floor((p.y + radius) / m_cell));
    const float r2 = radius * radius;
    for (int cy = y0; cy <= y1; ++cy) {
        for (int cx = x0; cx <= x1; ++cx) {
            for (std::uint32_t i = m_head[Bucket(cx, cy)]; i != 0xffffffffu; i = m_next[i]) {
                if (i == skip) { continue; }
                const Vec2 q = m_positions[i];
                if (int(std::floor(q.x / m_cell)) != cx || int(std::floor(q.y / m_cell)) != cy) { continue; } // (hash collision)
                if (Vec2::DistanceSq(p, q) <= r2) { out.push_back(i); }
            }
        }
    }
    if (out.size() > max) {
        std::nth_element(out.begin(), out.begin() + std::ptrdiff_t(max), out.end(), [&](std::uint32_t a, std::uint32_t b) {
            return Vec2::DistanceSq(p, m_positions[a]) < Vec2::DistanceSq(p, m_positions[b]);
        });
        out.resize(max);
    }
}

// --- ORCA (after RVO2, van den Berg et al.) --------------------------------------------------------------------------
namespace {

struct Line { Vec2 point, direction; };

bool LinearProgram1(std::span<const Line> lines, std::size_t lineNo, float radius, Vec2 optVelocity, bool directionOpt, Vec2& result) {
    const Line& L = lines[lineNo];
    const float dot = L.point.Dot(L.direction);
    const float disc = dot * dot + radius * radius - L.point.LengthSq();
    if (disc < 0.0f) { return false; } // the max-speed circle misses this line
    const float s = std::sqrt(disc);
    float tLeft = -dot - s, tRight = -dot + s;
    for (std::size_t i = 0; i < lineNo; ++i) {
        const float denominator = Det(L.direction, lines[i].direction);
        const float numerator = Det(lines[i].direction, L.point - lines[i].point);
        if (std::fabs(denominator) <= kEps) {
            if (numerator < 0.0f) { return false; }
            continue;
        }
        const float t = numerator / denominator;
        if (denominator >= 0.0f) { tRight = std::min(tRight, t); } else { tLeft = std::max(tLeft, t); }
        if (tLeft > tRight) { return false; }
    }
    if (directionOpt) {
        result = optVelocity.Dot(L.direction) > 0.0f ? L.point + L.direction * tRight : L.point + L.direction * tLeft;
    } else {
        const float t = L.direction.Dot(optVelocity - L.point);
        result = L.point + L.direction * std::clamp(t, tLeft, tRight);
    }
    return true;
}

std::size_t LinearProgram2(std::span<const Line> lines, float radius, Vec2 optVelocity, bool directionOpt, Vec2& result) {
    if (directionOpt) { result = optVelocity * radius; }
    else if (optVelocity.LengthSq() > radius * radius) { result = optVelocity.Normalized() * radius; }
    else { result = optVelocity; }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (Det(lines[i].direction, lines[i].point - result) > 0.0f) { // the result breaks constraint i
            const Vec2 before = result;
            if (!LinearProgram1(lines, i, radius, optVelocity, directionOpt, result)) { result = before; return i; }
        }
    }
    return lines.size();
}

void LinearProgram3(std::span<const Line> lines, std::size_t beginLine, float radius, Vec2& result) {
    // infeasible: minimise the largest violation instead (the least-bad velocity)
    float distance = 0.0f;
    std::vector<Line> projected;
    for (std::size_t i = beginLine; i < lines.size(); ++i) {
        if (Det(lines[i].direction, lines[i].point - result) <= distance) { continue; }
        projected.clear();
        for (std::size_t j = 0; j < i; ++j) {
            Line line;
            const float determinant = Det(lines[i].direction, lines[j].direction);
            if (std::fabs(determinant) <= kEps) {
                if (lines[i].direction.Dot(lines[j].direction) > 0.0f) { continue; } // same direction
                line.point = (lines[i].point + lines[j].point) * 0.5f;
            } else {
                line.point = lines[i].point + lines[i].direction * (Det(lines[j].direction, lines[i].point - lines[j].point) / determinant);
            }
            line.direction = (lines[j].direction - lines[i].direction).Normalized();
            projected.push_back(line);
        }
        const Vec2 before = result;
        if (LinearProgram2(projected, radius, Vec2{-lines[i].direction.y, lines[i].direction.x}, true, result) < projected.size()) { result = before; }
        distance = Det(lines[i].direction, lines[i].point - result);
    }
}

} // namespace

Vec2 OrcaVelocity(const CrowdAgent& self, std::span<const CrowdAgent> all, std::span<const std::uint32_t> neighbours, float timeHorizon, float dt) {
    std::vector<Line> lines;
    lines.reserve(neighbours.size());
    const float invTimeHorizon = 1.0f / std::max(timeHorizon, kEps);
    for (std::uint32_t k : neighbours) {
        const CrowdAgent& other = all[k];
        const Vec2 relPos = other.position - self.position, relVel = self.velocity - other.velocity;
        const float distSq = relPos.LengthSq(), r = self.radius + other.radius, rSq = r * r;
        Line line;
        Vec2 u;
        if (distSq > rSq) { // apart: the velocity obstacle is a truncated cone
            const Vec2 w = relVel - relPos * invTimeHorizon;
            const float wLengthSq = w.LengthSq(), dot1 = w.Dot(relPos);
            if (dot1 < 0.0f && dot1 * dot1 > rSq * wLengthSq) { // nearest to the cut-off circle
                const float wLength = std::sqrt(wLengthSq);
                const Vec2 unitW = w / wLength;
                line.direction = {unitW.y, -unitW.x};
                u = unitW * (r * invTimeHorizon - wLength);
            } else { // nearest to a leg
                const float leg = std::sqrt(distSq - rSq);
                if (Det(relPos, w) > 0.0f) { line.direction = Vec2{relPos.x * leg - relPos.y * r, relPos.x * r + relPos.y * leg} / distSq; }
                else { line.direction = -(Vec2{relPos.x * leg + relPos.y * r, -relPos.x * r + relPos.y * leg} / distSq); }
                u = line.direction * relVel.Dot(line.direction) - relVel;
            }
        } else { // already overlapping: push apart within this step
            const float invDt = 1.0f / std::max(dt, kEps);
            const Vec2 w = relVel - relPos * invDt;
            const float wLength = w.Length();
            const Vec2 unitW = wLength > kEps ? w / wLength : Vec2{1, 0};
            line.direction = {unitW.y, -unitW.x};
            u = unitW * (r * invDt - wLength);
        }
        line.point = self.velocity + u * 0.5f; // reciprocal: half the change each
        lines.push_back(line);
    }
    Vec2 result;
    const std::size_t fail = LinearProgram2(lines, self.maxSpeed, self.preferred, false, result);
    if (fail < lines.size()) { LinearProgram3(lines, fail, self.maxSpeed, result); }
    return result;
}

void Crowd::Step(float dt) {
    m_positions.resize(agents.size());
    float maxRadius = 0.1f;
    for (std::size_t i = 0; i < agents.size(); ++i) { m_positions[i] = agents[i].position, maxRadius = std::max(maxRadius, agents[i].radius); }
    m_grid.Build(m_positions, std::max(neighbourDistance, maxRadius * 2.0f));
    m_newVelocity.resize(agents.size());
    for (std::size_t i = 0; i < agents.size(); ++i) {
        m_grid.Query(agents[i].position, neighbourDistance, maxNeighbours, i, m_near);
        CrowdAgent a = agents[i];
        if (symmetryBreak > 0.0f) { // a tiny deterministic nudge: perfectly mirrored crowds would otherwise deadlock
            m_seed = m_seed * 1664525u + 1013904223u;
            a.preferred = a.preferred + Vec2::FromAngle(float(m_seed >> 8) * (6.2831853f / 16777216.0f)) * (symmetryBreak * std::max(a.preferred.Length(), 1e-3f));
        }
        m_newVelocity[i] = OrcaVelocity(a, agents, m_near, timeHorizon, dt);
    }
    for (std::size_t i = 0; i < agents.size(); ++i) {
        agents[i].velocity = m_newVelocity[i];
        agents[i].position = agents[i].position + agents[i].velocity * dt;
    }
}

} // namespace macro::ai
