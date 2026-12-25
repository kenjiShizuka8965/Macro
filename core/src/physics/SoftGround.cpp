#include "macro/core/physics/SoftGround.hpp"

#include <cmath>

namespace macro::ground {

Material Material::Snow() { return {25000.0f, 0.3f, 0.8f, 0.45f, 0.28f, 0.15f, 0.03f, 0.7f}; }
Material Material::Sand() { return {100000.0f, 0.12f, 0.3f, 0.6f, 0.65f, 0.10f, 0.05f, 0.6f}; }
Material Material::Mud() { return {40000.0f, 0.25f, 0.5f, 0.35f, 0.4f, 0.20f, 0.08f, 0.35f}; }
Material Material::Dirt() { return {400000.0f, 0.06f, 0.4f, 0.8f, 0.85f, 0.04f, 0.02f, 0.75f}; }

SoftGround::SoftGround(int width, int depth, float cellSize, Vec2 origin, float baseHeight, float layer, Material mat)
    : material(mat), m_w(std::max(width, 2)), m_d(std::max(depth, 2)), m_cell(std::max(cellSize, 1e-3f)), m_base(baseHeight), m_origin(origin) {
    const std::size_t n = std::size_t(m_w) * std::size_t(m_d);
    m_height.assign(n, baseHeight + std::max(layer, 0.0f));
    m_top = m_height;
    m_pack.assign(n, 0.0f);
}

void SoftGround::Mark(int x, int z) {
    if (m_dirty.x1 < m_dirty.x0) { m_dirty = {x, z, x, z}; return; }
    m_dirty.x0 = std::min(m_dirty.x0, x), m_dirty.z0 = std::min(m_dirty.z0, z), m_dirty.x1 = std::max(m_dirty.x1, x), m_dirty.z1 = std::max(m_dirty.z1, z);
}

SoftGround::Region SoftGround::TakeDirty() { const Region r = m_dirty; m_dirty = {}; return r; }

template <typename Fn> void SoftGround::ForDisc(Vec2 c, float radius, Fn&& fn) {
    radius = std::max(radius, m_cell * 0.5f);
    const int x0 = std::max(0, int(std::floor((c.x - radius - m_origin.x) / m_cell))), x1 = std::min(m_w - 1, int(std::ceil((c.x + radius - m_origin.x) / m_cell)));
    const int z0 = std::max(0, int(std::floor((c.y - radius - m_origin.y) / m_cell))), z1 = std::min(m_d - 1, int(std::ceil((c.y + radius - m_origin.y) / m_cell)));
    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            const Vec2 p{m_origin.x + float(x) * m_cell, m_origin.y + float(z) * m_cell};
            const float d = (p - c).Length() / radius;
            if (d >= 1.0f) { continue; }
            const float w = 1.0f - d * d * (3.0f - 2.0f * d); // smooth falloff to the rim
            fn(x, z, std::max(w, 0.0f));
        }
    }
}

float SoftGround::HeightAt(float x, float z) const {
    const float fx = (x - m_origin.x) / m_cell, fz = (z - m_origin.y) / m_cell;
    const int ix = int(std::floor(fx)), iz = int(std::floor(fz));
    const float tx = std::clamp(fx - float(ix), 0.0f, 1.0f), tz = std::clamp(fz - float(iz), 0.0f, 1.0f);
    const float a = m_height[Idx(ix, iz)], b = m_height[Idx(ix + 1, iz)], c = m_height[Idx(ix, iz + 1)], d = m_height[Idx(ix + 1, iz + 1)];
    return (a + (b - a) * tx) * (1.0f - tz) + (c + (d - c) * tx) * tz;
}

Vec3 SoftGround::NormalAt(float x, float z) const {
    const float e = m_cell;
    const float dx = HeightAt(x + e, z) - HeightAt(x - e, z), dz = HeightAt(x, z + e) - HeightAt(x, z - e);
    return Vec3{-dx, 2.0f * e, -dz}.Normalized();
}

float SoftGround::CompactionAt(float x, float z) const {
    return m_pack[Idx(int(std::lround((x - m_origin.x) / m_cell)), int(std::lround((z - m_origin.y) / m_cell)))];
}
float SoftGround::GripAt(float x, float z) const { const float p = CompactionAt(x, z); return material.looseGrip + (material.packedGrip - material.looseGrip) * p; }
float SoftGround::ResistanceAt(float x, float z) const { const float p = CompactionAt(x, z); return material.looseResistance + (material.packedResistance - material.looseResistance) * p; }

float SoftGround::Press(Vec2 centre, float radius, float force) {
    const float area = 3.14159265f * std::max(radius, m_cell * 0.5f) * std::max(radius, m_cell * 0.5f);
    const float pressure = std::max(force, 0.0f) / area;
    float centreSink = 0.0f;
    ForDisc(centre, radius, [&](int x, int z, float w) {
        const std::size_t i = Idx(x, z);
        const float stiff = material.stiffness * (1.0f + 4.0f * m_pack[i]); // packed ground is stiffer
        const float want = std::min(material.maxSinkage, pressure * w / stiff); // the depth this pressure reaches
        const float pressed = m_top[i] - m_height[i];
        if (want > pressed) {
            const float target = std::max(m_base, m_top[i] - want);
            if (target < m_height[i]) { m_height[i] = target, Mark(x, z); }
            m_pack[i] = std::max(m_pack[i], std::min(1.0f, material.compaction * want / std::max(material.maxSinkage, 1e-4f)));
        }
        centreSink = std::max(centreSink, (m_top[i] - m_height[i]) * w);
    });
    return centreSink;
}

float SoftGround::Dig(Vec2 centre, float radius, float depth) {
    float volume = 0.0f;
    ForDisc(centre, radius, [&](int x, int z, float w) {
        const std::size_t i = Idx(x, z);
        const float take = std::min(std::max(depth, 0.0f) * w, m_height[i] - m_base);
        if (take <= 0.0f) { return; }
        m_height[i] -= take, m_top[i] = std::max(m_height[i], m_top[i] - take);
        volume += take * m_cell * m_cell;
        Mark(x, z);
    });
    return volume;
}

void SoftGround::Deposit(Vec2 centre, float radius, float volume) {
    float total = 0.0f;
    ForDisc(centre, radius, [&](int, int, float w) { total += w; });
    if (total <= 0.0f || volume <= 0.0f) { return; }
    const float perWeight = volume / (total * m_cell * m_cell);
    ForDisc(centre, radius, [&](int x, int z, float w) {
        const std::size_t i = Idx(x, z);
        const float add = perWeight * w;
        m_height[i] += add, m_top[i] = m_height[i];
        m_pack[i] *= std::max(0.0f, 1.0f - add / 0.05f); // (fresh material on top is loose)
        Mark(x, z);
    });
}

float SoftGround::Relax(float rate) {
    const float limit = std::tan(material.reposeAngle) * m_cell;
    std::vector<float> delta(m_height.size(), 0.0f);
    float moved = 0.0f;
    for (int z = 0; z < m_d; ++z) {
        for (int x = 0; x < m_w; ++x) {
            const std::size_t i = Idx(x, z);
            const int nx[4] = {x + 1, x - 1, x, x}, nz[4] = {z, z, z + 1, z - 1};
            for (int k = 0; k < 4; ++k) {
                if (nx[k] < 0 || nz[k] < 0 || nx[k] >= m_w || nz[k] >= m_d) { continue; }
                const std::size_t j = Idx(nx[k], nz[k]);
                const float excess = (m_height[i] - m_height[j]) - limit;
                if (excess <= 0.0f) { continue; }
                const float amount = std::min(excess * 0.5f * rate * 0.25f, (m_height[i] - m_base) * 0.25f);
                if (amount <= 0.0f) { continue; }
                delta[i] -= amount, delta[j] += amount, moved += amount * m_cell * m_cell;
            }
        }
    }
    for (int z = 0; z < m_d; ++z) {
        for (int x = 0; x < m_w; ++x) {
            const std::size_t i = Idx(x, z);
            if (delta[i] == 0.0f) { continue; }
            m_height[i] += delta[i];
            m_top[i] = std::max(m_top[i] + std::min(delta[i], 0.0f), m_height[i]);
            Mark(x, z);
        }
    }
    return moved;
}

float SoftGround::Volume() const {
    double v = 0;
    for (float h : m_height) { v += double(h - m_base); }
    return float(v) * m_cell * m_cell;
}

SoftGround::Contact SoftGround::Touch(Vec3 position, float radius, float load) {
    Contact c;
    c.sinkage = Press({position.x, position.z}, radius, load);
    c.height = HeightAt(position.x, position.z);
    c.normal = NormalAt(position.x, position.z);
    c.grip = GripAt(position.x, position.z);
    c.resistance = ResistanceAt(position.x, position.z);
    return c;
}

bool SoftGround::Raycast(Vec3 from, Vec3 dir, float length, float& distance, Vec3& normal, float& grip) const {
    const float step = m_cell * 0.5f;
    float prev = 0.0f;
    if (from.y < HeightAt(from.x, from.z)) { distance = 0.0f, normal = NormalAt(from.x, from.z), grip = GripAt(from.x, from.z); return true; }
    for (float t = step; t <= length + step; t += step) {
        const float tt = std::min(t, length);
        const Vec3 p = from + dir * tt;
        if (p.y <= HeightAt(p.x, p.z)) {
            float lo = prev, hi = tt; // refine
            for (int k = 0; k < 16; ++k) {
                const float mid = 0.5f * (lo + hi);
                const Vec3 q = from + dir * mid;
                (q.y <= HeightAt(q.x, q.z) ? hi : lo) = mid;
            }
            const Vec3 hit = from + dir * hi;
            distance = hi, normal = NormalAt(hit.x, hit.z), grip = GripAt(hit.x, hit.z);
            return true;
        }
        prev = tt;
        if (tt >= length) { break; }
    }
    return false;
}

} // namespace macro::ground
