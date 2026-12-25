#include "macro/core/physics/Rope.hpp"

#include <algorithm>
#include <cmath>

namespace macro::rope {

Rope Rope::Between(Vec3 a, Vec3 b, int segments, float massPerMetre, float slack) {
    Rope r;
    segments = std::max(segments, 1);
    const float gap = (b - a).Length();
    const float length = gap * std::max(slack, 1.0f);
    const float seg = length / float(segments);
    r.m_segmentMass = std::max(massPerMetre * seg, 1e-4f);
    // laid out straight; with slack the extra hangs below the line as a shallow V (it settles in a few steps)
    for (int i = 0; i <= segments; ++i) {
        const float t = float(i) / float(segments);
        Vec3 p = a + (b - a) * t;
        if (slack > 1.0f) { p.y -= std::sqrt(std::max(0.0f, length * length - gap * gap)) * 0.5f * (1.0f - std::fabs(2.0f * t - 1.0f)); }
        r.m_pos.push_back(p);
    }
    const std::size_t n = r.m_pos.size();
    r.m_prev = r.m_pos, r.m_vel.assign(n, Vec3{}), r.m_pinTarget = r.m_pos;
    r.m_invMass.assign(n, 1.0f / r.m_segmentMass);
    r.m_invMass.front() = r.m_invMass.back() = 2.0f / r.m_segmentMass; // (end points carry half a segment)
    r.m_pinned.assign(n, 0);
    for (std::size_t i = 0; i + 1 < n; ++i) { r.m_baseRest.push_back(seg); }
    r.m_rest = r.m_baseRest;
    r.m_tension.assign(n - 1, 0.0f), r.m_cut.assign(n - 1, 0);
    for (std::size_t i = 0; i + 2 < n; ++i) { r.m_bendRest.push_back(2.0f * seg); }
    return r;
}

void Rope::Pin(int index, Vec3 position) {
    const int i = Index(index);
    if (i < 0 || std::size_t(i) >= m_pos.size()) { return; }
    if (!m_pinned[std::size_t(i)]) { m_pos[std::size_t(i)] = m_prev[std::size_t(i)] = position; }
    m_pinned[std::size_t(i)] = 1, m_pinTarget[std::size_t(i)] = position;
}

void Rope::Unpin(int index) {
    const int i = Index(index);
    if (i >= 0 && std::size_t(i) < m_pos.size()) { m_pinned[std::size_t(i)] = 0; }
}

void Rope::AttachBody(int index, float mass) {
    const int i = Index(index);
    if (i < 0 || std::size_t(i) >= m_pos.size()) { return; }
    m_links.push_back({i, std::max(mass, 1e-3f)});
    m_invMass[std::size_t(i)] = 1.0f / (std::max(mass, 1e-3f) + m_segmentMass * 0.5f);
}

void Rope::SetBodyPoint(int index, Vec3 position, Vec3 velocity) {
    const int i = Index(index);
    for (Link& l : m_links) {
        if (l.index != i) { continue; }
        m_pos[std::size_t(i)] = position, m_vel[std::size_t(i)] = velocity, l.velocityBefore = velocity, l.set = true;
    }
}

Vec3 Rope::BodyForce(int index) const {
    const int i = Index(index);
    for (const Link& l : m_links) { if (l.index == i) { return l.force; } }
    return {};
}

void Rope::SetLengthScale(float scale) {
    m_scale = std::max(scale, 0.01f);
    for (std::size_t i = 0; i < m_rest.size(); ++i) { m_rest[i] = m_baseRest[i] * m_scale; }
    for (std::size_t i = 0; i < m_bendRest.size(); ++i) { m_bendRest[i] = (m_baseRest[i] + m_baseRest[i + 1]) * m_scale; }
}

float Rope::RestLength() const {
    float s = 0;
    for (std::size_t i = 0; i < m_rest.size(); ++i) { if (!m_cut[i]) { s += m_rest[i]; } }
    return s;
}

float Rope::Length() const {
    float s = 0;
    for (std::size_t i = 0; i + 1 < m_pos.size(); ++i) { if (!m_cut[i]) { s += (m_pos[i + 1] - m_pos[i]).Length(); } }
    return s;
}

float Rope::MaxTension() const { return m_tension.empty() ? 0.0f : *std::max_element(m_tension.begin(), m_tension.end()); }

void Rope::Step(float dt, std::span<const Collider> colliders) {
    const std::size_t n = m_pos.size();
    if (n < 2 || dt <= 0.0f) { return; }
    const int steps = std::max(1, settings.substeps);
    const float h = dt / float(steps);
    const float stretchAlpha = settings.stretchCompliance / (h * h);
    const float bendAlpha = settings.bendCompliance / (h * h);
    const std::vector<Vec3> startVel = m_vel;
    for (int s = 0; s < steps; ++s) {
        const float damp = std::max(0.0f, 1.0f - settings.damping * h);
        for (std::size_t i = 0; i < n; ++i) {
            const float keep = m_invMass[i] < 0.5f / m_segmentMass ? 1.0f : damp; // (a linked body has its own drag)
            m_prev[i] = m_pos[i];
            if (m_pinned[i]) { m_pos[i] = m_prev[i] + (m_pinTarget[i] - m_prev[i]) * (1.0f / float(steps - s)); continue; } // (a pin glides to its target over the step)
            m_vel[i] = (m_vel[i] + settings.gravity * h) * keep;
            m_pos[i] = m_pos[i] + m_vel[i] * h;
        }
        auto w = [&](std::size_t i) { return m_pinned[i] ? 0.0f : m_invMass[i]; };
        // stretch (one XPBD iteration; lambda starts at zero each substep)
        for (std::size_t i = 0; i + 1 < n; ++i) {
            if (m_cut[i]) { continue; }
            const float w0 = w(i), w1 = w(i + 1), sum = w0 + w1;
            if (sum <= 0.0f) { continue; }
            const Vec3 d = m_pos[i + 1] - m_pos[i];
            const float len = d.Length();
            if (len < 1e-9f) { continue; }
            const float alpha = stretchAlpha * m_rest[i];
            const float lambda = -(len - m_rest[i]) / (sum + alpha);
            const Vec3 g = d * (1.0f / len);
            m_pos[i] = m_pos[i] - g * (lambda * w0);
            m_pos[i + 1] = m_pos[i + 1] + g * (lambda * w1);
        }
        // bending: a soft distance between every second point (only resisting folding, not stretching beyond rest)
        if (settings.bendCompliance < 1e6f) {
            for (std::size_t i = 0; i + 2 < n; ++i) {
                if (m_cut[i] || m_cut[i + 1]) { continue; }
                const float w0 = w(i), w2 = w(i + 2), sum = w0 + w2;
                if (sum <= 0.0f) { continue; }
                const Vec3 d = m_pos[i + 2] - m_pos[i];
                const float len = d.Length();
                if (len < 1e-9f || len >= m_bendRest[i]) { continue; }
                const float lambda = -(len - m_bendRest[i]) / (sum + bendAlpha);
                const Vec3 g = d * (1.0f / len);
                m_pos[i] = m_pos[i] - g * (lambda * w0);
                m_pos[i + 2] = m_pos[i + 2] + g * (lambda * w2);
            }
        }
        // tethers (long-range attachments), after the distance pass (whose lambdas measure the tension): no point may be farther from a pin than the rope between them allows.
        // Cheap, and it stops a heavy load stretching a light rope, which plain Gauss-Seidel passes do.
        if (settings.stretchCompliance <= 0.0f) {
            for (std::size_t pin = 0; pin < n; pin += n - 1) {
                if (!m_pinned[pin]) { if (n == 1) { break; } continue; }
                float along = 0.0f;
                for (std::size_t k = 1; k < n; ++k) {
                    const std::size_t i = pin == 0 ? k : n - 1 - k, prevSeg = pin == 0 ? i - 1 : i;
                    if (m_cut[prevSeg]) { break; }
                    along += m_rest[prevSeg];
                    if (m_pinned[i]) { continue; }
                    const Vec3 d = m_pos[i] - m_pos[pin];
                    const float len = d.Length();
                    if (len > along) { m_pos[i] = m_pos[pin] + d * (along / len); }
                }
                if (n - 1 == 0) { break; }
            }
        }
        // collisions with friction
        const float rr = settings.radius;
        for (std::size_t i = 0; i < n; ++i) {
            if (m_pinned[i]) { continue; }
            auto pushOut = [&](Vec3 closest, float radius) {
                const Vec3 d = m_pos[i] - closest;
                const float len = d.Length(), want = radius + rr;
                if (len >= want || len < 1e-9f) { return; }
                const Vec3 normal = d * (1.0f / len);
                m_pos[i] = closest + normal * want;
                Vec3 move = m_pos[i] - m_prev[i];
                const Vec3 tangent = move - normal * Dot(move, normal);
                m_pos[i] = m_pos[i] - tangent * settings.friction;
            };
            for (const Collider& c : colliders) {
                if (c.shape == Collider::Shape::Sphere) { pushOut(c.a, c.radius); continue; }
                const Vec3 ab = c.b - c.a;
                const float t = std::clamp(Dot(m_pos[i] - c.a, ab) / std::max(Dot(ab, ab), 1e-12f), 0.0f, 1.0f);
                pushOut(c.a + ab * t, c.radius);
            }
            if (m_pos[i].y < settings.groundY + rr) {
                m_pos[i].y = settings.groundY + rr;
                Vec3 move = m_pos[i] - m_prev[i];
                m_pos[i].x -= move.x * settings.friction, m_pos[i].z -= move.z * settings.friction;
            }
        }
        for (std::size_t i = 0; i < n; ++i) { if (!m_pinned[i]) { m_vel[i] = (m_pos[i] - m_prev[i]) * (1.0f / h); } }
    }
    // tension, from what each part of the rope needs to move as it did (Newton on the piece beyond the segment):
    // summed from a free end inwards; a rope pinned at both ends takes the mean of the two sides
    std::vector<Vec3> need(n);
    for (std::size_t i = 0; i < n; ++i) {
        need[i] = m_pinned[i] ? Vec3{} : ((m_vel[i] - startVel[i]) * (1.0f / dt) - settings.gravity) * (1.0f / m_invMass[i]);
    }
    std::vector<float> fromEnd(n - 1, 0.0f), fromStart(n - 1, 0.0f);
    Vec3 sum{};
    for (std::size_t k = n - 1; k-- > 0;) {
        sum = sum + need[k + 1];
        if (m_cut[k]) { sum = {}; continue; }
        fromEnd[k] = std::max(0.0f, Dot(sum, (m_pos[k] - m_pos[k + 1]).Normalized()));
    }
    sum = {};
    for (std::size_t k = 0; k + 1 < n; ++k) {
        sum = sum + need[k];
        if (m_cut[k]) { sum = {}; continue; }
        fromStart[k] = std::max(0.0f, Dot(sum, (m_pos[k + 1] - m_pos[k]).Normalized()));
    }
    const bool startFree = !m_pinned.front(), endFree = !m_pinned.back();
    for (std::size_t k = 0; k + 1 < n; ++k) {
        m_tension[k] = endFree && !startFree ? fromEnd[k] : startFree && !endFree ? fromStart[k] : 0.5f * (fromEnd[k] + fromStart[k]);
    }
    // snapping
    for (std::size_t i = 0; i < m_tension.size(); ++i) {
        if (!m_cut[i] && m_tension[i] > settings.breakTension) { m_cut[i] = 1; if (m_brokenAt < 0) { m_brokenAt = int(i); } }
    }
    // what the rope did to linked bodies: their particle's change in velocity, less gravity's share
    for (Link& l : m_links) {
        if (!l.set) { l.force = {}; continue; }
        const Vec3 dv = m_vel[std::size_t(l.index)] - l.velocityBefore;
        l.force = (dv * (1.0f / dt) - settings.gravity) * l.mass;
        l.set = false;
    }
}

} // namespace macro::rope
