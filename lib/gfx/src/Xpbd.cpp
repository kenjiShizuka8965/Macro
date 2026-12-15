// Small-steps XPBD on the GPU (Xpbd.hpp). Per substep: predict (gravity, air drag), place pinned particles, one XPBD
// pass over each constraint colour, then collisions and the velocity update.
#include "macro/gfx/Xpbd.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace macro::gfx {

namespace {
constexpr std::uint32_t kWords = 12;
Expr V3(Vec3 v) { return Combine(Expr(v.x), Expr(v.y), Expr(v.z), Expr(0.0f)); }
Expr Xyz(Expr v) { return Combine(v.x(), v.y(), v.z(), Expr(0.0f)); }
Expr Length3(Expr v) { return Sqrt(Max(Dot3(v, v), Expr(1e-20f))); }
} // namespace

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
    b.Colour();
    return b;
}

StorageBuffer SimulateXpbd(FrameBuilder& f, XpbdState& st, const XpbdBody& body, const XpbdSettings& s, float dt,
                           std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders) {
    const std::uint32_t n = std::uint32_t(body.positions.size()), m = std::uint32_t(body.constraints.size());
    // Static data, uploaded once (version 1): the particles' start state and the constraints.
    static thread_local std::vector<std::uint32_t> init, cons, pinWords;
    init.assign(std::size_t(n) * kWords, 0);
    if (st.frames == 0) {
        for (std::uint32_t i = 0; i < n; ++i) {
            const Vec3 p = body.positions[i];
            const float w = i < body.inverseMass.size() ? body.inverseMass[i] : 1.0f;
            const float v[12] = {p.x, p.y, p.z, w, 0, 0, 0, 0, p.x, p.y, p.z, 0};
            for (int k = 0; k < 12; ++k) { init[std::size_t(i) * kWords + std::size_t(k)] = std::bit_cast<std::uint32_t>(v[k]); }
        }
    }
    cons.assign(std::size_t(std::max(m, 1u)) * 4, 0);
    for (std::uint32_t i = 0; i < m; ++i) {
        const XpbdConstraint& c = body.constraints[i];
        cons[std::size_t(i) * 4] = c.a, cons[std::size_t(i) * 4 + 1] = c.b;
        cons[std::size_t(i) * 4 + 2] = std::bit_cast<std::uint32_t>(c.rest), cons[std::size_t(i) * 4 + 3] = std::bit_cast<std::uint32_t>(c.compliance);
    }
    const StorageBuffer particles = f.Storage(s.name + ".particles", n * kWords, st.frames == 0 ? std::span<const std::uint32_t>(init) : std::span<const std::uint32_t>{}, 1);
    const StorageBuffer constraints = f.Storage(s.name + ".constraints", std::max(m, 1u) * 4, cons, 1);
    pinWords.assign(std::max<std::size_t>(pins.size(), 1) * 4, 0xffffffffu); // (index ~0: out of range, skipped)
    for (std::size_t i = 0; i < pins.size(); ++i) {
        pinWords[i * 4] = pins[i].first;
        pinWords[i * 4 + 1] = std::bit_cast<std::uint32_t>(pins[i].second.x), pinWords[i * 4 + 2] = std::bit_cast<std::uint32_t>(pins[i].second.y);
        pinWords[i * 4 + 3] = std::bit_cast<std::uint32_t>(pins[i].second.z);
    }
    const StorageBuffer pinBuffer = f.Storage(s.name + ".pins", std::uint32_t(pinWords.size()), pinWords, st.frames + 1);
    ++st.frames, st.particles = n, st.constraintCount = m, st.colourStart = body.colourStart;
    if (n == 0) { return particles; }

    const int substeps = std::clamp(s.substeps, 1, 64);
    const float h = std::clamp(dt, 0.0f, 1.0f / 15.0f) / float(substeps);
    if (h <= 0.0f) { return particles; }
    const StorageBuffer pb[] = {particles}, cb[] = {particles, constraints}, pinb[] = {particles, pinBuffer};
    auto grid = [](std::uint32_t count) { return std::pair{std::min<std::uint32_t>(std::max(count, 1u), 256u), (std::max(count, 1u) + 255u) / 256u}; };
    const std::size_t nc = std::min<std::size_t>(colliders.size(), 16);
    for (int sub = 0; sub < substeps; ++sub) {
        // 1. Predict: air drag towards the wind, gravity, speed clamp; remember where the substep started.
        auto [px, py] = grid(n);
        f.Compute(s.name + ".predict", px, py, {}, pb, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadIndex(), Bits(kWords));
            const Expr p = k.Load(0, at), v = k.Load(0, IAdd(at, Bits(4)));
            const Expr hh = k.Uniform(h);
            Expr vel = Xyz(v) + (k.Uniform({s.gravity.x, s.gravity.y, s.gravity.z, 0.0f}) + (k.Uniform({s.wind.x, s.wind.y, s.wind.z, 0.0f}) - Xyz(v)) * s.drag) * hh;
            const Expr speed = Length3(vel);
            vel = vel * Min(Expr(1.0f), Expr(s.maxSpeed) / speed);
            vel = Select(p.w(), vel, Expr(0.0f)); // pinned (w = 0): still
            const Expr x = Xyz(p) + vel * hh;
            k.Store(0, IAdd(at, Bits(8)), Combine(p.x(), p.y(), p.z(), Expr(0.0f)));
            k.Store(0, IAdd(at, Bits(4)), vel);
            return k.Store(0, at, Combine(x.x(), x.y(), x.z(), p.w()));
        });
        // 2. Pins: pinned particles to this frame's targets.
        if (!pins.empty()) {
            auto [qx, qy] = grid(std::uint32_t(pins.size()));
            f.Compute(s.name + ".pins", qx, qy, {}, pinb, [&](KernelContext& k) {
                const Expr pin = k.Load(1, IMul(k.ThreadIndex(), Bits(4)));
                const Expr at = IMul(pin.x(), Bits(kWords));
                const Expr w = k.Load(0, at).w();
                return k.Store(0, at, Combine(pin.y(), pin.z(), pin.w(), w));
            });
        }
        // 3. One XPBD iteration, colour by colour (no two constraints of a colour share a particle).
        for (std::size_t c = 0; c + 1 < body.colourStart.size(); ++c) {
            const std::uint32_t first = body.colourStart[c], count = body.colourStart[c + 1] - first;
            if (count == 0) { continue; }
            auto [cx, cy] = grid(count);
            f.Compute(s.name + ".solve", cx, cy, {}, cb, [&](KernelContext& k) {
                const Expr range = k.Uniform({float(first), float(count), h * h, 0.0f});
                const Expr local = k.ThreadIndex();
                const Expr active = Less(ToFloat(local), range.y());
                const Expr con = k.Load(1, IMul(IAdd(local, ToInt(range.x())), Bits(4)));
                const Expr none = Bits(0x0fffffffu); // inactive lanes read and write out of range (skipped)
                const Expr ia = Select(active, con.x(), none), ib = Select(active, con.y(), none);
                const Expr atA = IMul(ia, Bits(kWords)), atB = IMul(ib, Bits(kWords));
                const Expr pa = k.Load(0, atA), pbv = k.Load(0, atB);
                const Expr d = Xyz(pa) - Xyz(pbv);
                const Expr len = Length3(d);
                const Expr w = pa.w() + pbv.w();
                const Expr constraint = len - con.z();
                const Expr dl = -constraint / Max(w + con.w() / range.z(), Expr(1e-12f));
                const Expr dir = d / len;
                const Expr na = Xyz(pa) + dir * (pa.w() * dl), nb = Xyz(pbv) - dir * (pbv.w() * dl);
                k.Store(0, atA, Combine(na.x(), na.y(), na.z(), pa.w()));
                return k.Store(0, atB, Combine(nb.x(), nb.y(), nb.z(), pbv.w()));
            });
        }
        // 4. Collisions (spheres, capsules, ground: pushed out, then friction) and the new velocity.
        f.Compute(s.name + ".collide", px, py, {}, pb, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadIndex(), Bits(kWords));
            const Expr p = k.Load(0, at), start = k.Load(0, IAdd(at, Bits(8)));
            Expr x = Xyz(p);
            Expr hit = Expr(0.0f);
            for (std::size_t i = 0; i < nc; ++i) {
                const XpbdCollider& c = colliders[i];
                const Expr a = k.Uniform({c.a.x, c.a.y, c.a.z, c.radius});
                Expr centre = Xyz(a);
                if (c.shape == XpbdCollider::Shape::Capsule) {
                    const Expr b = k.Uniform({c.b.x, c.b.y, c.b.z, 0.0f});
                    const Expr ab = Xyz(b) - centre;
                    const Expr t = Saturate(Dot3(x - centre, ab) / Max(Dot3(ab, ab), Expr(1e-12f)));
                    centre = centre + ab * t;
                }
                const Expr d = x - centre;
                const Expr dist = Length3(d);
                const Expr inside = Less(dist, a.w());
                x = Select(inside, centre + d * (a.w() / dist), x);
                hit = Max(hit, inside);
            }
            const Expr below = Less(x.y(), Expr(s.groundY));
            x = Combine(x.x(), Max(x.y(), Expr(s.groundY)), x.z(), Expr(0.0f));
            hit = Max(hit, below);
            Expr vel = (x - Xyz(start)) * (1.0f / h);
            vel = vel * (1.0f - hit * s.friction);
            vel = Select(p.w(), vel, Expr(0.0f));
            x = Select(p.w(), x, Xyz(p));
            k.Store(0, IAdd(at, Bits(4)), vel);
            return k.Store(0, at, Combine(x.x(), x.y(), x.z(), p.w()));
        });
    }
    return particles;
}

} // namespace macro::gfx
