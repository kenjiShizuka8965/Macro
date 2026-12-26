// Small-steps XPBD on the GPU (Xpbd.hpp). Per substep: predict (gravity, air drag), place pinned particles, one XPBD
// pass over each constraint colour, then collisions and the velocity update.
#include <unordered_map>
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/sim/Xpbd.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace macro::gfx {

using namespace lib; // (gfx standard library helpers)

namespace {
constexpr std::uint32_t kWords = 12;
} // namespace

StorageBuffer SimulateXpbd(FrameBuilder& f, XpbdState& st, const XpbdBody& body, const XpbdSettings& s, float dt,
                           std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders) {
    const std::uint32_t n = std::uint32_t(body.positions.size()), m = std::uint32_t(body.constraints.size());
    // Static data, uploaded once (version 1): the particles' start state and the constraints.
    std::vector<std::uint32_t>&init = st.init, &cons = st.cons, &pinWords = st.pinWords; // (per body: two bodies in one frame must not share them)
    if (st.frames == 0) { // (later frames pass no data: the GPU copies are kept)
        init.assign(std::size_t(n) * kWords, 0);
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
    const StorageBuffer constraints = f.Storage(s.name + ".constraints", std::max(m, 1u) * 4, st.frames == 0 ? std::span<const std::uint32_t>(cons) : std::span<const std::uint32_t>{}, 1); // (constraint edits: ResetSimulation)
    // One pin per vertex (the last given wins): the pin step's threads each write their own particle (the memory
    // checker cannot see a list's contents, so this is what makes that step race-free)
    std::vector<std::pair<std::uint32_t, Vec3>> unique;
    {
        std::unordered_map<std::uint32_t, std::size_t> at;
        for (const auto& p : pins) {
            const auto [it, added] = at.try_emplace(p.first, unique.size());
            if (added) { unique.push_back(p); } else { unique[it->second] = p; }
        }
    }
    pins = unique;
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
            vel = vel * Min(Expr(1.0f), Expr(std::max(s.maxSpeed, 1e-3f)) / Max(speed, Expr(1e-6f)));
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
                k.DisjointWrites(0); // (one pin per vertex: deduplicated above)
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
                k.DisjointWrites(0); // (one colour: no two of its constraints share a particle - XpbdBody's colouring)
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
                const Expr dir = d / Max(len, Expr(1e-6f)); // (coincident ends: a zero direction, not NaN)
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
