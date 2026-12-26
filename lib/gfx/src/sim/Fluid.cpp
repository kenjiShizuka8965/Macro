// Position Based Fluids on the GPU (Fluid.hpp). Buffers: main (8 words: position, 0; velocity, 1e9 - the particle
// layout), aux (8 words: predicted position, lambda; corrected position, 0), grid (32 words per cell: count, then up to
// 31 particle indices). Per substep: predict, clear + fill the grid, `iterations` x (lambda, correction, copy), then
// velocities with XSPH viscosity.
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/sim/Fluid.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>

namespace macro::gfx {

using namespace lib; // (gfx standard library helpers)

namespace {

constexpr float kPi = 3.14159265f;
constexpr int kSlots = 31;                // particles a cell holds (cell = h: ~8 at rest density, more when compressed)
constexpr std::uint32_t kCellWords = 32;  // count + slots

struct Grid {
    int nx, ny, nz;
    std::uint32_t cells;
    float cell; ///< cell size: the kernel radius, larger when the box would need more than 64 cells on an axis
};

Grid GridOf(const FluidSettings& s) {
    const Vec3 e = s.boxMax - s.boxMin;
    const float cell = std::max(s.radius, std::max({e.x, e.y, e.z}) / 64.0f); // (64 cells per axis at most: no particle is dropped)
    auto n = [&](float lo, float hi) { return std::clamp(int(std::ceil((hi - lo) / cell)), 1, 64); };
    Grid g{n(s.boxMin.x, s.boxMax.x), n(s.boxMin.y, s.boxMax.y), n(s.boxMin.z, s.boxMax.z), 0, cell};
    g.cells = std::uint32_t(g.nx * g.ny * g.nz);
    return g;
}

/// The cell coordinates (floats) of p, clamped to the grid.
Expr CellOf(Expr p, const FluidSettings& s, const Grid& g) {
    const Expr c = Floor((Xyz(p) - Combine(Expr(s.boxMin.x), Expr(s.boxMin.y), Expr(s.boxMin.z), Expr(0.0f))) * (1.0f / g.cell));
    return Combine(Clamp(c.x(), Expr(0.0f), Expr(float(g.nx - 1))), Clamp(c.y(), Expr(0.0f), Expr(float(g.ny - 1))), Clamp(c.z(), Expr(0.0f), Expr(float(g.nz - 1))), Expr(0.0f));
}
Expr CellIndex(Expr c, const Grid& g) { return c.x() + c.y() * float(g.nx) + c.z() * float(g.nx * g.ny); }

/// Sums fn(neighbour index bits, its aux words 0-3, valid) over the particles in the 27 cells around `xi`.
Expr Neighbours(KernelContext& k, int grid, int aux, Expr xi, const FluidSettings& s, const Grid& g, Expr init,
                const std::function<Expr(Expr, Expr, Expr, Expr)>& fn) {
    const Expr home = CellOf(xi, s, g);
    return k.Loop(27, init, [&](Expr i, Expr acc) {
        const Expr oz = Floor(i * (1.0f / 9.0f)), rem = i - oz * 9.0f, oy = Floor(rem * (1.0f / 3.0f)), ox = rem - oy * 3.0f;
        const Expr c = home + Combine(ox - 1.0f, oy - 1.0f, oz - 1.0f, Expr(0.0f));
        const Expr inside = (1.0f - Less(c.x(), Expr(0.0f))) * Less(c.x(), Expr(float(g.nx))) * (1.0f - Less(c.y(), Expr(0.0f))) * Less(c.y(), Expr(float(g.ny))) *
                            (1.0f - Less(c.z(), Expr(0.0f))) * Less(c.z(), Expr(float(g.nz)));
        const Expr at = IMul(ToInt(Max(CellIndex(c, g), Expr(0.0f))), Bits(kCellWords));
        std::vector<Expr> words; // count, then the slots
        for (std::uint32_t w = 0; w < kCellWords; w += 4) {
            const Expr q = k.Load(grid, IAdd(at, Bits(w)));
            words.insert(words.end(), {q.x(), q.y(), q.z(), q.w()});
        }
        const Expr count = ToFloat(words[0]) * inside;
        const Expr* slots = words.data() + 1;
        Expr sum = acc;
        for (int j = 0; j < kSlots; ++j) {
            const Expr valid = Less(Expr(float(j)), count);
            const Expr idx = Select(valid, slots[j], Bits(0x0fffffffu));
            const Expr xj = k.Load(aux, IMul(idx, Bits(8)));
            sum = fn(idx, xj, valid, sum);
        }
        return sum;
    });
}

} // namespace

StorageBuffer SimulateFluid(FrameBuilder& f, FluidState& st, const FluidSettings& s, std::span<const Vec3> start, float dt) {
    const std::uint32_t n = st.frames == 0 ? std::uint32_t(start.size()) : st.particles;
    const Grid g = GridOf(s);
    std::vector<std::uint32_t>& init = st.init; // (per state: two fluids in one frame must not share the words)
    init.clear();
    if (st.frames == 0) {
        for (const Vec3& p : start) {
            const float v[8] = {p.x, p.y, p.z, 0.0f, 0.0f, 0.0f, 0.0f, 1e9f};
            for (float x : v) { init.push_back(std::bit_cast<std::uint32_t>(x)); }
        }
    }
    const StorageBuffer main = f.Storage(s.name + ".particles", std::max(n, 1u) * 8, init, 1);
    const StorageBuffer aux = f.Storage(s.name + ".aux", std::max(n, 1u) * 8);
    const StorageBuffer grid = f.Storage(s.name + ".grid", g.cells * kCellWords);
    st.particles = n, ++st.frames;
    if (n == 0) { return main; }
    const int substeps = std::clamp(s.substeps, 1, 16), iterations = std::clamp(s.iterations, 1, 8);
    const float h = std::clamp(dt, 0.0f, 1.0f / 30.0f) / float(substeps);
    if (h <= 0.0f) { return main; }
    const float H = s.radius, H2 = H * H;
    const float spacing = H * 0.5f, mass = s.restDensity * spacing * spacing * spacing;
    const float poly6 = 315.0f / (64.0f * kPi * std::pow(H, 9.0f)), spiky = -45.0f / (kPi * std::pow(H, 6.0f));
    auto W = [&](Expr r2) { const Expr d = Max(Expr(H2) - r2, Expr(0.0f)); return d * d * d * poly6; };
    auto gradW = [&](Expr d, Expr r) { // spiky gradient (vector) for offset d of length r
        const Expr q = Max(Expr(H) - r, Expr(0.0f));
        return d * (spiky * q * q / Max(r, Expr(1e-6f)));
    };
    const Vec3 lo = s.boxMin + Vec3{spacing, spacing, spacing} * 0.25f, hi = s.boxMax - Vec3{spacing, spacing, spacing} * 0.25f;
    auto clampBox = [&](Expr p) {
        return Combine(Clamp(p.x(), Expr(lo.x), Expr(hi.x)), Clamp(p.y(), Expr(lo.y), Expr(hi.y)), Clamp(p.z(), Expr(lo.z), Expr(hi.z)), p.w());
    };
    const std::uint32_t width = std::min<std::uint32_t>(n, 256u), rows = (n + width - 1) / width;
    const std::uint32_t gw = std::min<std::uint32_t>(g.cells, 256u), gr = (g.cells + gw - 1) / gw;
    const StorageBuffer ma[] = {main, aux}, gb[] = {grid}, gma[] = {grid, main, aux};
    for (int sub = 0; sub < substeps; ++sub) {
        // 1. Predict (gravity), into aux.
        f.Compute(s.name + ".predict", width, rows, {}, ma, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadIndex(), Bits(8));
            const Expr p = k.Load(0, at), v = k.Load(0, IAdd(at, Bits(4)));
            const Expr vel = Xyz(v) + Combine(Expr(s.gravity.x), Expr(s.gravity.y), Expr(s.gravity.z), Expr(0.0f)) * k.Uniform(h);
            const Expr pred = clampBox(Xyz(p) + vel * k.Uniform(h));
            return k.Store(1, at, Combine(pred.x(), pred.y(), pred.z(), Expr(0.0f)));
        });
        // 2. The grid: cleared, then each particle appends itself to its cell (atomic count; 7 slots).
        f.Compute(s.name + ".clear", gw, gr, {}, gb, [&](KernelContext& k) { return k.StoreWord(0, IMul(k.ThreadIndex(), Bits(kCellWords)), Bits(0)); });
        f.Compute(s.name + ".insert", width, rows, {}, gma, [&](KernelContext& k) {
            const Expr idx = k.ThreadIndex();
            const Expr p = k.Load(2, IMul(idx, Bits(8)));
            const Expr live = Less(ToFloat(idx), Expr(float(n))); // (the grid's spare lanes must not count)
            const Expr cell = Select(live, IMul(ToInt(CellIndex(CellOf(p, s, g), g)), Bits(kCellWords)), Bits(0x0fffffffu));
            k.DisjointWrites(0); // (each thread writes the slot the atomic counter gave it alone)
            const Expr slot = k.Atomic(AtomicOp::Add, 0, cell, Bits(1));
            const Expr target = Select(Less(ToFloat(slot), Expr(float(kSlots))), IAdd(cell, IAdd(slot, Bits(1))), Bits(0x0fffffffu));
            return k.StoreWord(0, target, idx);
        });
        for (int it = 0; it < iterations; ++it) {
            // 3a. Lambda: -C / (sum of squared constraint gradients + relaxation), C = density / rest - 1.
            f.Compute(s.name + ".lambda", width, rows, {}, gma, [&](KernelContext& k) {
                const Expr at = IMul(k.ThreadIndex(), Bits(8));
                const Expr xi = k.Load(2, at);
                const Expr sums = Neighbours(k, 0, 2, xi, s, g, Expr(0.0f), [&](Expr, Expr xj, Expr valid, Expr acc) {
                    const Expr d = Xyz(xi) - Xyz(xj);
                    const Expr r2 = Dot3(d, d), r = Sqrt(Max(r2, Expr(1e-12f)));
                    const Expr gw = gradW(d, r) * (mass / s.restDensity);
                    const Expr self = Less(r2, Expr(1e-12f)); // (the particle itself: density only)
                    return acc + Combine(W(r2) * mass, Dot3(gw, gw) * (1.0f - self), gw.x(), gw.y()) * valid;
                });
                const Expr gz = Neighbours(k, 0, 2, xi, s, g, Expr(0.0f), [&](Expr, Expr xj, Expr valid, Expr acc) {
                    const Expr d = Xyz(xi) - Xyz(xj);
                    const Expr r = Sqrt(Max(Dot3(d, d), Expr(1e-12f)));
                    return acc + Combine(gradW(d, r).z() * (mass / s.restDensity), Expr(0.0f), Expr(0.0f), Expr(0.0f)) * valid;
                });
                const Expr constraint = Max(sums.x() / s.restDensity - 1.0f, Expr(0.0f)); // (pressure pushes only: no clumping)
                const Expr gi2 = sums.z() * sums.z() + sums.w() * sums.w() + gz.x() * gz.x();
                const Expr lambda = -constraint / (sums.y() + gi2 + 10.0f); // (relaxation: ~5% of the gradient sum at rest)
                // (lambda in word 7, not 3: the neighbours read words 0-3 of this record in this same step)
                return k.StoreWord(2, IAdd(at, Bits(7)), lambda);
            });
            // 3b. Position correction, into aux words 4-7.
            f.Compute(s.name + ".correct", width, rows, {}, gma, [&](KernelContext& k) {
                const Expr at = IMul(k.ThreadIndex(), Bits(8));
                const Expr xi = k.Load(2, at), li = k.LoadWord(2, IAdd(at, Bits(7))).x();
                const Expr dp = Neighbours(k, 0, 2, xi, s, g, Expr(0.0f), [&](Expr j, Expr xj, Expr valid, Expr acc) {
                    const Expr d = Xyz(xi) - Xyz(xj);
                    const Expr r2 = Dot3(d, d), r = Sqrt(Max(r2, Expr(1e-12f)));
                    const Expr lj = k.LoadWord(2, IAdd(IMul(j, Bits(8)), Bits(7))).x();
                    // (no tensile s_corr term: the one-sided constraint (C >= 0) already keeps particles from clumping, and
                    // s_corr at these units would dwarf lambda)
                    return acc + gradW(d, r) * ((li + lj) * (mass / s.restDensity)) * valid;
                });
                const Expr np = clampBox(Xyz(xi) + Xyz(dp));
                // words 4-6 only: word 7 holds the lambdas the neighbours read in this step
                k.StoreWord(2, IAdd(at, Bits(4)), np.x()), k.StoreWord(2, IAdd(at, Bits(5)), np.y());
                return k.StoreWord(2, IAdd(at, Bits(6)), np.z());
            });
            f.Compute(s.name + ".copy", width, rows, {}, ma, [&](KernelContext& k) {
                const Expr at = IMul(k.ThreadIndex(), Bits(8));
                const Expr np = k.Load(1, IAdd(at, Bits(4))), old = k.Load(1, at);
                return k.Store(1, at, Combine(np.x(), np.y(), np.z(), old.w()));
            });
        }
        // 4. Velocities from the move, XSPH viscosity (towards the neighbours' mean), positions committed.
        f.Compute(s.name + ".finish", width, rows, {}, gma, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadIndex(), Bits(8));
            const Expr x = k.Load(1, at), pred = k.Load(2, at);
            const Expr vi = (Xyz(pred) - Xyz(x)) * (1.0f / h);
            const Expr visc = Neighbours(k, 0, 2, pred, s, g, Expr(0.0f), [&](Expr idx, Expr xj, Expr valid, Expr acc) {
                const Expr xold = k.Load(1, IMul(idx, Bits(8)));
                const Expr vj = (Xyz(xj) - Xyz(xold)) * (1.0f / h);
                const Expr d = Xyz(pred) - Xyz(xj);
                const Expr w = W(Dot3(d, d)) * (mass / s.restDensity);
                return acc + Combine((vj - vi).x() * w, (vj - vi).y() * w, (vj - vi).z() * w, w) * valid;
            });
            const Expr v = vi + Xyz(visc) * s.viscosity;
            return k.Store(1, IAdd(at, Bits(4)), Combine(v.x(), v.y(), v.z(), Expr(1e9f)));
        });
        // 5. Positions committed in a step of their own: the viscosity above reads the neighbours' old positions, which
        // a thread overwriting its own in that same step could change under them (found by the memory checker).
        f.Compute(s.name + ".commit", width, rows, {}, gma, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadIndex(), Bits(8));
            const Expr pred = k.Load(2, at);
            return k.Store(1, at, Combine(pred.x(), pred.y(), pred.z(), Expr(0.0f)));
        });
    }
    return main;
}

} // namespace macro::gfx
