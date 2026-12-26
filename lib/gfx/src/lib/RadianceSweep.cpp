#include "macro/gfx/lib/RadianceSweep.hpp"

#include <algorithm>
#include <cmath>

namespace macro::gfx::lib {

const std::array<std::array<float, 3>, kSweepDirections>& SweepDirections() {
    // S6 level-symmetric quadrature: per octant the 6 points with cosines from {mu1, mu2, mu3}, equal weights (4 pi / 48).
    static const std::array<std::array<float, 3>, kSweepDirections> dirs = [] {
        const float m1 = 0.2666355f, m2 = 0.6815076f, m3 = 0.9261808f;
        std::array<std::array<float, 3>, kSweepDirections> d{};
        std::size_t i = 0;
        for (int oct = 0; oct < 8; ++oct) {
            const float sx = (oct & 1) ? -1.0f : 1.0f, sy = (oct & 2) ? -1.0f : 1.0f, sz = (oct & 4) ? -1.0f : 1.0f;
            const std::array<float, 3> perms[6] = {{m3, m1, m1}, {m1, m3, m1}, {m1, m1, m3}, {m1, m2, m2}, {m2, m1, m2}, {m2, m2, m1}};
            for (const auto& p : perms) { d[i++] = {sx * p[0], sy * p[1], sz * p[2]}; }
        }
        return d;
    }();
    return dirs;
}

void RadianceCells::AddLight(std::array<float, 3> position, std::array<float, 3> rgb, float radius) {
    const float h = grid.cell, r = std::max(radius, 1.5f * h);
    const float volume = 4.18879f * r * r * r;
    // emission per unit volume per steradian: a source of intensity J (irradiance J / r^2) spread over the sphere
    const int x0 = std::max(0, int(std::floor((position[0] - r - grid.origin[0]) / h))), x1 = std::min(int(grid.nx) - 1, int(std::floor((position[0] + r - grid.origin[0]) / h)));
    const int y0 = std::max(0, int(std::floor((position[1] - r - grid.origin[1]) / h))), y1 = std::min(int(grid.ny) - 1, int(std::floor((position[1] + r - grid.origin[1]) / h)));
    const int z0 = std::max(0, int(std::floor((position[2] - r - grid.origin[2]) / h))), z1 = std::min(int(grid.nz) - 1, int(std::floor((position[2] + r - grid.origin[2]) / h)));
    // weights: the cell centres inside the sphere, normalised so the total is exact even when few cells are inside
    float total = 0.0f;
    std::vector<std::pair<std::size_t, float>> hits;
    for (int z = z0; z <= z1; ++z) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float cx = grid.origin[0] + (float(x) + 0.5f) * h - position[0], cy = grid.origin[1] + (float(y) + 0.5f) * h - position[1], cz = grid.origin[2] + (float(z) + 0.5f) * h - position[2];
                const float d2 = cx * cx + cy * cy + cz * cz;
                if (d2 > r * r) { continue; }
                const float w = 1.0f - d2 / (r * r); // (soft edge)
                hits.push_back({(std::size_t(z) * grid.ny + std::size_t(y)) * grid.nx + std::size_t(x), w}), total += w;
            }
        }
    }
    if (total <= 0.0f) { return; }
    const float cellVolume = h * h * h;
    for (const auto& [cell, w] : hits) {
        const float s = w / total / cellVolume; // (this cell's share of the source, per unit volume)
        for (int c = 0; c < 3; ++c) { data[cell * 4 + std::size_t(c)] += rgb[std::size_t(c)] * s; }
    }
    (void)volume;
}

void RadianceCells::AddBox(std::array<float, 3> mn, std::array<float, 3> mx, float extinction, std::array<float, 3> colour) {
    const float h = grid.cell;
    const std::uint32_t n[3] = {grid.nx, grid.ny, grid.nz};
    int lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        lo[a] = std::max(0, int(std::floor((mn[std::size_t(a)] - grid.origin[std::size_t(a)]) / h)));
        hi[a] = std::min(int(n[a]) - 1, int(std::floor((mx[std::size_t(a)] - grid.origin[std::size_t(a)]) / h)));
        if (hi[a] < lo[a]) { return; }
    }
    for (int z = lo[2]; z <= hi[2]; ++z) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int x = lo[0]; x <= hi[0]; ++x) {
                const int c[3] = {x, y, z};
                float cover = 1.0f; // the fraction of the cell inside the box
                for (int a = 0; a < 3; ++a) {
                    const float c0 = grid.origin[std::size_t(a)] + float(c[a]) * h, c1 = c0 + h;
                    cover *= std::max(0.0f, std::min(c1, mx[std::size_t(a)]) - std::max(c0, mn[std::size_t(a)])) / h;
                }
                const std::size_t cell = (std::size_t(z) * grid.ny + std::size_t(y)) * grid.nx + std::size_t(x);
                data[cell * 4 + 3] += extinction * cover;
                float* a = &albedo[cell * 4]; // (running average weighted by cover)
                const float total = a[3] + cover;
                if (total > 0.0f) { for (int c = 0; c < 3; ++c) { a[c] = (a[c] * a[3] + colour[std::size_t(c)] * cover) / total; } }
                a[3] = std::min(total, 1.0f);
            }
        }
    }
}


namespace {
// Akenine-Moller's triangle / box overlap (separating axes: the box's 3, the triangle's normal, the 9 edge crosses).
bool TriangleBox(const float centre[3], float half, const float tv[3][3]) {
    float v[3][3];
    for (int i = 0; i < 3; ++i) { for (int a = 0; a < 3; ++a) { v[i][a] = tv[i][a] - centre[a]; } }
    const float e[3][3] = {{v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]}, {v[2][0] - v[1][0], v[2][1] - v[1][1], v[2][2] - v[1][2]}, {v[0][0] - v[2][0], v[0][1] - v[2][1], v[0][2] - v[2][2]}};
    for (int i = 0; i < 3; ++i) { // the 9 cross axes
        for (int a = 0; a < 3; ++a) {
            const float ax[3] = {a == 0 ? 0.0f : (a == 1 ? e[i][2] : -e[i][1]), a == 1 ? 0.0f : (a == 0 ? -e[i][2] : e[i][0]), a == 2 ? 0.0f : (a == 0 ? e[i][1] : -e[i][0])};
            float lo = 1e30f, hi = -1e30f;
            for (int k = 0; k < 3; ++k) { const float p = v[k][0] * ax[0] + v[k][1] * ax[1] + v[k][2] * ax[2]; lo = std::min(lo, p), hi = std::max(hi, p); }
            const float r = half * (std::fabs(ax[0]) + std::fabs(ax[1]) + std::fabs(ax[2]));
            if (lo > r || hi < -r) { return false; }
        }
    }
    for (int a = 0; a < 3; ++a) { // the box's axes
        const float lo = std::min({v[0][a], v[1][a], v[2][a]}), hi = std::max({v[0][a], v[1][a], v[2][a]});
        if (lo > half || hi < -half) { return false; }
    }
    const float n[3] = {e[0][1] * e[1][2] - e[0][2] * e[1][1], e[0][2] * e[1][0] - e[0][0] * e[1][2], e[0][0] * e[1][1] - e[0][1] * e[1][0]};
    const float d = n[0] * v[0][0] + n[1] * v[0][1] + n[2] * v[0][2];
    const float r = half * (std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]));
    return std::fabs(d) <= r;
}
} // namespace

void RadianceCells::TriangleCells(std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c, std::vector<std::uint32_t>& out) const {
    const float h = grid.cell;
    const std::uint32_t n[3] = {grid.nx, grid.ny, grid.nz};
    int lo[3], hi[3];
    const float tv[3][3] = {{a[0], a[1], a[2]}, {b[0], b[1], b[2]}, {c[0], c[1], c[2]}};
    for (int k = 0; k < 3; ++k) {
        const float mn = std::min({a[std::size_t(k)], b[std::size_t(k)], c[std::size_t(k)]}), mx = std::max({a[std::size_t(k)], b[std::size_t(k)], c[std::size_t(k)]});
        lo[k] = std::max(0, int(std::floor((mn - grid.origin[std::size_t(k)]) / h))), hi[k] = std::min(int(n[k]) - 1, int(std::floor((mx - grid.origin[std::size_t(k)]) / h)));
        if (hi[k] < lo[k]) { return; }
    }
    for (int z = lo[2]; z <= hi[2]; ++z) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int x = lo[0]; x <= hi[0]; ++x) {
                const float centre[3] = {grid.origin[0] + (float(x) + 0.5f) * h, grid.origin[1] + (float(y) + 0.5f) * h, grid.origin[2] + (float(z) + 0.5f) * h};
                if (TriangleBox(centre, h * 0.5f, tv)) { out.push_back((std::uint32_t(z) * grid.ny + std::uint32_t(y)) * grid.nx + std::uint32_t(x)); }
            }
        }
    }
}

void RadianceCells::SetSolid(std::uint32_t cell, float extinction, std::array<float, 3> colour) {
    if (std::size_t(cell) * 4 + 3 >= data.size()) { return; }
    data[std::size_t(cell) * 4 + 3] = std::max(data[std::size_t(cell) * 4 + 3], extinction);
    float* al = &albedo[std::size_t(cell) * 4];
    if (al[3] <= 0.0f) { al[0] = colour[0], al[1] = colour[1], al[2] = colour[2], al[3] = 1.0f; }
    else { for (int k = 0; k < 3; ++k) { al[k] = (al[k] + colour[std::size_t(k)]) * 0.5f; } }
}

std::size_t RadianceCells::AddTriangle(std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c, float extinction, std::array<float, 3> colour) {
    std::vector<std::uint32_t> cells;
    TriangleCells(a, b, c, cells);
    for (std::uint32_t cell : cells) { SetSolid(cell, extinction, colour); }
    return cells.size();
}

namespace {
/// `normals` (optional, 4 words per cell: outward normal xyz, w > 0 = directional): a cell with a normal emits its rgb
/// x max(0, d . n) along direction d (a lit surface, Lambertian) instead of the same in every direction.
Image SweepOnce(FrameBuilder& f, const std::string& name, const RadianceGrid& grid, StorageBuffer cells, StorageBuffer normals = {}) {
    const std::uint32_t nx = grid.nx, ny = grid.ny, nz = grid.nz, slots = ny * nz, cellsCount = grid.Cells();
    const std::uint32_t perThread = (slots + 63) / 64, planes = nx + ny + nz - 2;
    const float h = grid.cell;
    const StorageBuffer out = f.Storage(name + " directions", kSweepDirections * cellsCount * 2); // fp16 rgb per direction per cell
    const bool directional = normals.IsValid();
    const StorageBuffer bufsPlain[] = {cells, out}, bufsDirectional[] = {cells, out, normals};
    const std::span<const StorageBuffer> bufs = directional ? std::span<const StorageBuffer>(bufsDirectional) : std::span<const StorageBuffer>(bufsPlain);
    const auto& dirs = SweepDirections();
    // 1. The sweep: group g = direction g.
    f.Compute(name + ".sweep", kSweepDirections * 64, 1, {}, bufs, [&](KernelContext& k) {
        const int sh = KernelContext::kShared;
        k.Shared(4 * slots); // two planes x slots x 2 words (fp16 rgb)
        k.DisjointWrites(1); // (each group writes its own direction's region, each cell once: the plane x + y + z = k holds a cell once)
        const Expr tid = k.ThreadId().x(), lane = IAnd(tid, Bits(63u)), g = IShr(tid, Bits(6u));
        // this group's direction: a table of the 24 as uniforms, picked by the group
        Expr d = Expr(0.0f);
        for (std::uint32_t i = 0; i < kSweepDirections; ++i) {
            const Expr is = Less(Abs(ToFloat(g) - float(i)), Expr(0.5f));
            d = d + Combine(Expr(dirs[i][0]), Expr(dirs[i][1]), Expr(dirs[i][2]), Expr(0.0f)) * is;
        }
        const Expr ax = Abs(d.x()), ay = Abs(d.y()), az = Abs(d.z()), sum = ax + ay + az;
        const Expr flipX = Less(d.x(), Expr(0.0f)), flipY = Less(d.y(), Expr(0.0f)), flipZ = Less(d.z(), Expr(0.0f));
        const Expr outBase = IMul(g, Bits(cellsCount * 2));
        // clear both planes (the boundary: no light flows in from outside the grid)
        for (std::uint32_t j = 0; j < perThread * 2; ++j) {
            const Expr s = IAdd(lane, Bits(64u * j));
            k.StoreWord(sh, IMul(s, Bits(2u)), PackHalf2(Expr(0.0f))), k.StoreWord(sh, IAdd(IMul(s, Bits(2u)), Bits(1u)), PackHalf2(Expr(0.0f)));
        }
        return k.Loop(int(planes), Expr(0.0f), [&](Expr kk, Expr acc) {
            const Expr kp = ToInt(kk);
            const Expr parity = IAnd(kp, Bits(1u));
            const Expr cur = IMul(parity, Bits(slots * 2)), prev = IMul(ISub(Bits(1u), parity), Bits(slots * 2));
            Expr last = Expr(0.0f);
            for (std::uint32_t j = 0; j < perThread; ++j) {
                const Expr s = IAdd(lane, Bits(64u * j));
                const Expr inSlots = Less(ToFloat(s), Expr(float(slots)));
                const Expr yp = IDiv(s, Bits(nz)), zp = IMod(s, Bits(nz)); // (the direction's own order)
                const Expr xpf = ToFloat(kp) - ToFloat(yp) - ToFloat(zp);
                const Expr valid = inSlots * (1.0f - Less(xpf, Expr(0.0f))) * Less(xpf, Expr(float(nx)));
                const Expr xp = ToInt(Max(xpf, Expr(0.0f)));
                // real coordinates (flipped where the direction runs backwards)
                const Expr x = ToInt(Select(flipX, Expr(float(nx - 1)) - ToFloat(xp), ToFloat(xp)));
                const Expr y = ToInt(Select(flipY, Expr(float(ny - 1)) - ToFloat(yp), ToFloat(yp)));
                const Expr z = ToInt(Select(flipZ, Expr(float(nz - 1)) - ToFloat(zp), ToFloat(zp)));
                const Expr cell = IAdd(x, IMul(IAdd(y, IMul(z, Bits(ny))), Bits(nx)));
                const Expr cin = k.Load(0, IMul(Select(valid, cell, Bits(0u)), Bits(4u)));
                auto read = [&](Expr slot, Expr ok) { // previous plane, fp16 rgb; outside: 0
                    const Expr at = IAdd(prev, IMul(slot, Bits(2u)));
                    const Expr rg = UnpackHalf2(k.LoadWord(sh, at)), b = UnpackHalf2(k.LoadWord(sh, IAdd(at, Bits(1u))));
                    return Select(ok, Combine(rg.x(), rg.y(), b.x(), Expr(0.0f)), Expr(0.0f)); // (Select: never NaN * 0)
                };
                const Expr ix = read(s, Less(Expr(0.5f), xpf));                                           // (x' - 1, same y', z')
                const Expr iy = read(ISub(s, Bits(nz)), Less(Expr(0.5f), ToFloat(yp)));                    // (y' - 1)
                const Expr iz = read(ISub(s, Bits(1u)), Less(Expr(0.5f), ToFloat(zp)));                    // (z' - 1)
                Expr src = Combine(cin.x(), cin.y(), cin.z(), Expr(0.0f));
                if (directional) {
                    const Expr nrm = k.Load(2, IMul(Select(valid, cell, Bits(0u)), Bits(4u)));
                    src = src * Select(nrm.w(), Max(Expr(0.0f), d.x() * nrm.x() + d.y() * nrm.y() + d.z() * nrm.z()), Expr(1.0f));
                }
                const Expr radiance = Select(valid, (src * h + ix * ax + iy * ay + iz * az) / (cin.w() * h + sum), Expr(0.0f));
                const Expr at = IAdd(cur, IMul(s, Bits(2u)));
                const Expr to = Select(inSlots, at, Bits(4096u)); // (past the slots: dropped)
                k.StoreWord(sh, to, PackHalf2(Combine(radiance.x(), radiance.y(), Expr(0.0f), Expr(0.0f))));
                k.StoreWord(sh, IAdd(to, Bits(1u)), PackHalf2(Combine(radiance.z(), Expr(0.0f), Expr(0.0f), Expr(0.0f))));
                const Expr o = Select(valid, IAdd(outBase, IMul(cell, Bits(2u))), Bits(0x0FFFFFF0u));
                k.StoreWord(1, o, PackHalf2(Combine(radiance.x(), radiance.y(), Expr(0.0f), Expr(0.0f))));
                last = k.StoreWord(1, IAdd(o, Bits(1u)), PackHalf2(Combine(radiance.z(), Expr(0.0f), Expr(0.0f), Expr(0.0f))));
            }
            return acc + last;
        });
    });
    // 2. Resolve: per cell and face, the light arriving at a surface with that normal (directions running into it).
    const ImageDesc atlas{nx, nz * ny * 6, Format::RGBA16F};
    const StorageBuffer resolveBufs[] = {out, cells};
    (void)bufs;
    return f.Kernel(name + ".resolve", {}, resolveBufs, atlas, [&](KernelContext& k) {
        const Expr px = k.Pixel();
        const Expr x = Floor(px.x()), row = Floor(px.y());
        const Expr face = Floor(row / float(ny * nz)), rem = row - face * float(ny * nz), y = Floor(rem / float(nz)), z = rem - y * float(nz);
        const Expr axis = Floor(face * 0.5f), negative = face - axis * 2.0f; // (0 +x, 1 -x, ...)
        const Expr nx3 = Combine(Less(Abs(axis - 0.0f), Expr(0.5f)), Less(Abs(axis - 1.0f), Expr(0.5f)), Less(Abs(axis - 2.0f), Expr(0.5f)), Expr(0.0f)) * (1.0f - 2.0f * negative);
        // a solid cell holds what reaches its surface: the light in the open neighbour its face looks into (a floor's
        // cells answer with the air above them, so surfaces lying inside their own voxels are lit)
        const Expr own = ToInt(x + (y + z * float(ny)) * float(nx));
        const Expr solid = Less(Expr(1.0f / h), k.Load(1, IMul(own, Bits(4u))).w());
        const Expr qx = Clamp(x + nx3.x(), Expr(0.0f), Expr(float(nx - 1))), qy = Clamp(y + nx3.y(), Expr(0.0f), Expr(float(ny - 1))), qz = Clamp(z + nx3.z(), Expr(0.0f), Expr(float(nz - 1)));
        const Expr cell = Select(solid, ToInt(qx + (qy + qz * float(ny)) * float(nx)), own);
        Expr sum = Expr(0.0f);
        for (std::uint32_t i = 0; i < kSweepDirections; ++i) {
            const Expr at = IAdd(Bits(i * cellsCount * 2), IMul(cell, Bits(2u)));
            const Expr rg = UnpackHalf2(k.LoadWord(0, at)), b = UnpackHalf2(k.LoadWord(0, IAdd(at, Bits(1u))));
            const Expr facing = Max(Expr(0.0f), -(nx3.x() * dirs[i][0] + nx3.y() * dirs[i][1] + nx3.z() * dirs[i][2]));
            sum = sum + Combine(rg.x(), rg.y(), b.x(), Expr(0.0f)) * (facing * (12.566371f / float(kSweepDirections)));
        }
        return Combine(sum.x(), sum.y(), sum.z(), Expr(1.0f));
    });
}

} // namespace

Image SweepRadiance(FrameBuilder& f, const std::string& name, const RadianceGrid& grid, StorageBuffer cells, StorageBuffer albedo, int bounces) {
    Image total = SweepOnce(f, name, grid, cells);
    if (!albedo.IsValid()) { return total; }
    const std::uint32_t nx = grid.nx, ny = grid.ny, nz = grid.nz, cellsCount = grid.Cells();
    const float h = grid.cell;
    Image last = total;
    for (int b = 0; b < std::clamp(bounces, 0, 2); ++b) {
        // the bounce's sources: each open cell takes, from each solid neighbour, its colour x the irradiance on the
        // face turned towards this cell / (2 pi h) (a surface's exitance as an isotropic source, half lost into the wall)
        const std::string tag = name + " bounce " + std::to_string(b + 1);
        const StorageBuffer next = f.Storage(tag + " cells", cellsCount * 4), nextNormals = f.Storage(tag + " normals", cellsCount * 4);
        const StorageBuffer bufs[] = {cells, albedo, next, nextNormals};
        const Image ins[] = {last};
        f.Compute(tag + ".sources", cellsCount, 1, ins, bufs, [&](KernelContext& k) {
            const Expr cell = k.ThreadIndex();
            const Expr cf = ToFloat(cell);
            const Expr z = Floor(cf / float(nx * ny)), rem = cf - z * float(nx * ny), y = Floor(rem / float(nx)), x = rem - y * float(nx);
            const Expr own = k.Load(0, IMul(cell, Bits(4u)));
            Expr src = Expr(0.0f), normal = Expr(0.0f);
            for (int a = 0; a < 6; ++a) { // neighbour on side a (0 -x ... ) - the face of this cell looking at it
                const int axis = a / 2;
                const float step = (a % 2 == 0) ? -1.0f : 1.0f;
                const Expr nxp = x + (axis == 0 ? step : 0.0f), nyp = y + (axis == 1 ? step : 0.0f), nzp = z + (axis == 2 ? step : 0.0f);
                const Expr inside = (1.0f - Less(nxp, Expr(0.0f))) * Less(nxp, Expr(float(nx))) * (1.0f - Less(nyp, Expr(0.0f))) * Less(nyp, Expr(float(ny))) *
                                    (1.0f - Less(nzp, Expr(0.0f))) * Less(nzp, Expr(float(nz)));
                const Expr ncell = ToInt(Select(inside, nxp + (nyp + nzp * float(ny)) * float(nx), Expr(0.0f)));
                const Expr alb = k.Load(1, IMul(ncell, Bits(4u)));
                // the neighbour's surface faces this cell: normal = -(direction to the neighbour) -> face index
                const int face = axis * 2 + ((a % 2 == 0) ? 0 : 1); // (neighbour at -x: its face +x (0) ...)
                const Expr row = (Expr(float(face * int(ny))) + y) * float(nz) + z;
                const Expr e = k.Texel(0, Combine(x, row, Expr(0.0f), Expr(0.0f)));
                const Expr m = Combine(alb.x() * e.x(), alb.y() * e.y(), alb.z() * e.z(), Expr(0.0f)) * (alb.w() * inside);
                src = src + m;
                const float out[3] = {axis == 0 ? -step : 0.0f, axis == 1 ? -step : 0.0f, axis == 2 ? -step : 0.0f}; // (the surface faces this cell)
                normal = normal + Combine(Expr(out[0]), Expr(out[1]), Expr(out[2]), Expr(0.0f)) * (m.x() + m.y() + m.z());
            }
            const Expr open = Saturate(1.0f - own.w() * h * 0.25f); // (cells mostly solid emit nothing)
            // exitance M = colour x irradiance, sent out Lambertian: radiance M / pi along each direction x cos, per cell depth
            const Expr s = src * (open / (3.14159265f * h));
            const Expr len = Sqrt(Max(Dot3(normal, normal), Expr(1e-20f)));
            k.Store(3, IMul(cell, Bits(4u)), Combine(normal.x() / len, normal.y() / len, normal.z() / len, Less(Expr(1e-12f), len)));
            return k.Store(2, IMul(cell, Bits(4u)), Combine(s.x(), s.y(), s.z(), own.w()));
        });
        last = SweepOnce(f, tag, grid, next, nextNormals);
        const Image sum[] = {total, last};
        total = f.Kernel(tag + ".add", sum, total.desc, [](KernelContext& k) { return k.Sample(0) + k.Sample(1); });
    }
    return total;
}

Expr SampleRadiance(KernelContext& k, int input, const RadianceGrid& grid, Expr p, Expr n) {
    const float nx = float(grid.nx), ny = float(grid.ny), nz = float(grid.nz), h = grid.cell;
    const Expr g = (p - Combine(Expr(grid.origin[0]), Expr(grid.origin[1]), Expr(grid.origin[2]), Expr(0.0f))) * (1.0f / h) - 0.5f; // (cell centres at integers)
    const Expr gx = Clamp(g.x(), Expr(0.0f), Expr(nx - 1.0f)), gy = Clamp(g.y(), Expr(0.0f), Expr(ny - 1.0f)), gz = Clamp(g.z(), Expr(0.0f), Expr(nz - 1.0f));
    const Expr y0 = Floor(gy), fy = gy - y0, y1 = Min(y0 + 1.0f, Expr(ny - 1.0f));
    const float H = nz * ny * 6.0f;
    auto faceAt = [&](float faceIndex, Expr y) { // bilinear in x, z inside one layer of one face
        const Expr v = (Expr(faceIndex * ny * nz) + y * nz + gz + 0.5f) / H, u = (gx + 0.5f) / nx;
        return k.SampleUV(input, Combine(u, v, Expr(0.0f), Expr(0.0f)));
    };
    auto face = [&](float faceIndex) { return faceAt(faceIndex, y0) * (1.0f - fy) + faceAt(faceIndex, y1) * fy; };
    const Expr n2 = n * n;
    const Expr ex = Select(n.x(), face(0), face(1)), ey = Select(n.y(), face(2), face(3)), ez = Select(n.z(), face(4), face(5));
    return ex * n2.x() + ey * n2.y() + ez * n2.z();
}

} // namespace macro::gfx::lib
