// Soft body construction (SoftBody.hpp): cloth sheets, hair strands, and the greedy constraint colouring the GPU
// solver needs (each colour: constraints sharing no particle, solved in one parallel step).
#include "macro/core/render/SoftBody.hpp"

#include <algorithm>

namespace macro {

void XpbdBody::Colour() {
    std::vector<std::uint64_t> used(positions.size(), 0);
    std::vector<int> colour(constraints.size(), 0);
    int colours = 0;
    for (std::size_t i = 0; i < constraints.size(); ++i) {
        XpbdConstraint& c = constraints[i];
        if (c.rest <= 0.0f && c.a < positions.size() && c.b < positions.size()) { c.rest = (positions[c.a] - positions[c.b]).Length(); }
        const std::uint64_t taken = (c.a < used.size() ? used[c.a] : 0) | (c.b < used.size() ? used[c.b] : 0);
        int k = 0;
        while (k < 63 && ((taken >> k) & 1u)) { ++k; }
        colour[i] = k, colours = std::max(colours, k + 1);
        if (c.a < used.size()) { used[c.a] |= 1ull << k; }
        if (c.b < used.size()) { used[c.b] |= 1ull << k; }
    }
    std::vector<XpbdConstraint> sorted;
    sorted.reserve(constraints.size());
    colourStart.assign(1, 0);
    for (int k = 0; k < colours; ++k) {
        for (std::size_t i = 0; i < constraints.size(); ++i) {
            if (colour[i] == k) { sorted.push_back(constraints[i]); }
        }
        colourStart.push_back(std::uint32_t(sorted.size()));
    }
    constraints = std::move(sorted);
}

XpbdBody XpbdBody::Cloth(int w, int h, float spacing, float stretchCompliance, float bendCompliance) {
    XpbdBody b;
    w = std::max(w, 2), h = std::max(h, 2);
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) { b.positions.push_back({float(x) * spacing, 0.0f, float(z) * spacing}), b.inverseMass.push_back(1.0f); }
    }
    b.inverseMass[0] = b.inverseMass[std::size_t(w - 1)] = 0.0f;
    auto id = [&](int x, int z) { return std::uint32_t(z * w + x); };
    const float shear = stretchCompliance * 2.0f + 1e-6f;
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            if (x + 1 < w) { b.constraints.push_back({id(x, z), id(x + 1, z), 0.0f, stretchCompliance}); }
            if (z + 1 < h) { b.constraints.push_back({id(x, z), id(x, z + 1), 0.0f, stretchCompliance}); }
            if (x + 1 < w && z + 1 < h) { b.constraints.push_back({id(x, z), id(x + 1, z + 1), 0.0f, shear}), b.constraints.push_back({id(x + 1, z), id(x, z + 1), 0.0f, shear}); }
            if (x + 2 < w) { b.constraints.push_back({id(x, z), id(x + 2, z), 0.0f, bendCompliance}); }
            if (z + 2 < h) { b.constraints.push_back({id(x, z), id(x, z + 2), 0.0f, bendCompliance}); }
        }
    }
    b.gridWidth = w;
    b.Colour();
    return b;
}

XpbdBody XpbdBody::Hair(std::span<const Vec3> roots, std::span<const Vec3> directions, int points, float segment, float bendCompliance) {
    XpbdBody b;
    points = std::max(points, 2);
    for (std::size_t s = 0; s < roots.size(); ++s) {
        const Vec3 d = s < directions.size() ? directions[s].Normalized() : Vec3{0, -1, 0};
        const std::uint32_t first = std::uint32_t(b.positions.size());
        for (int i = 0; i < points; ++i) { b.positions.push_back(roots[s] + d * (segment * float(i))), b.inverseMass.push_back(i == 0 ? 0.0f : 1.0f); }
        for (int i = 0; i + 1 < points; ++i) { b.constraints.push_back({first + std::uint32_t(i), first + std::uint32_t(i + 1), 0.0f, 0.0f}); }
        for (int i = 0; i + 2 < points; ++i) { b.constraints.push_back({first + std::uint32_t(i), first + std::uint32_t(i + 2), 0.0f, bendCompliance}); }
    }
    b.strandPoints = points;
    b.Colour();
    return b;
}

} // namespace macro
