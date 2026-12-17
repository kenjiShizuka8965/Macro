// Froxel fog: see Fog.hpp. Per column: march gridZ slices (quadratic in distance: fine near the camera), each slice
// adds T * L * (1 - exp(-sigma * length)) of light and multiplies T by exp(-sigma * length) (energy-conserving
// integration of a constant-coefficient segment, Hillaire 2015).
#include "macro/gfx/effects/Fog.hpp"
#include "macro/gfx/lib/Math.hpp"

#include <algorithm>
#include <cmath>

namespace macro::gfx {

using lib::Point;

namespace {
std::array<float, 4> Row(const Mat4& m, int r) { return {m.m[0][r], m.m[1][r], m.m[2][r], m.m[3][r]}; }

} // namespace

StorageBuffer BuildFroxels(FrameBuilder& f, std::string_view name, const FogSettings& s, const FroxelView& v) {
    const std::uint32_t gx = std::uint32_t(std::clamp(s.gridX, 1, 256)), gy = std::uint32_t(std::clamp(s.gridY, 1, 256)), gz = std::uint32_t(std::clamp(s.gridZ, 1, 256));
    const std::string label(name);
    const StorageBuffer buffer = f.Storage(label, gx * gy * (gz + 1) * 4);
    const StorageBuffer buffers[] = {buffer};
    const Mat4 inv = v.viewProjection.Inverse();
    const bool shadowed = v.shadowMap.IsValid();
    std::vector<Image> images;
    if (shadowed) { images.push_back(v.shadowMap); }
    const float g = std::clamp(s.anisotropy, -0.95f, 0.95f);
    f.Compute(label + ".integrate", gx, gy, images, buffers, [&](KernelContext& k) {
        const Expr id = k.ThreadId();
        const Expr grid = k.Uniform({float(gx), float(gy), float(gz), s.maxDistance});
        const Expr cam = k.Uniform({v.camera.x, v.camera.y, v.camera.z, 0});
        const Expr i0 = k.Uniform(Row(inv, 0)), i1 = k.Uniform(Row(inv, 1)), i2 = k.Uniform(Row(inv, 2)), i3 = k.Uniform(Row(inv, 3));
        const Expr toSun = k.Uniform({v.toSun.x, v.toSun.y, v.toSun.z, 0});
        const Expr sunLight = k.Uniform({v.sun.x * s.albedo.r, v.sun.y * s.albedo.g, v.sun.z * s.albedo.b, 0});
        const Expr skyLight = k.Uniform({v.sky.x * s.albedo.r * s.ambient, v.sky.y * s.albedo.g * s.ambient, v.sky.z * s.albedo.b * s.ambient, 0});
        const Expr medium = k.Uniform({s.density, s.heightFalloff, s.baseHeight, 0});
        const Expr s0 = k.Uniform(Row(v.shadowViewProjection, 0)), s1 = k.Uniform(Row(v.shadowViewProjection, 1));
        const Expr s2 = k.Uniform(Row(v.shadowViewProjection, 2)), s3 = k.Uniform(Row(v.shadowViewProjection, 3));
        const Expr shadowParams = k.Uniform({v.shadowBias, 0, 0, 0});
        // the column's ray: the far-plane point of its centre, unprojected
        const Expr ndc = Combine((ToFloat(id.x()) + 0.5f) / grid.x() * 2.0f - 1.0f, (ToFloat(id.y()) + 0.5f) / grid.y() * 2.0f - 1.0f, Expr(1.0f), Expr(1.0f));
        const Expr far = Combine(Dot4(i0, ndc), Dot4(i1, ndc), Dot4(i2, ndc), Dot4(i3, ndc));
        const Expr farPoint = far / far.w();
        Expr dir = farPoint - cam;
        dir = Combine(dir.x(), dir.y(), dir.z(), Expr(0.0f));
        dir = dir / Sqrt(Max(Dot3(dir, dir), Expr(1e-12f)));
        // Henyey-Greenstein phase towards the sun (x 4 pi: an even phase gives the plain sun colour)
        const Expr c = Dot3(dir, toSun);
        const Expr denom = Max(Expr(1.0f + g * g) - c * (2.0f * g), Expr(1e-4f));
        const Expr phase = Expr(1.0f - g * g) / (denom * Sqrt(denom));
        const Expr column = IMul(IAdd(id.x(), IMul(id.y(), Bits(gx))), Bits(4)); // word of slice 0
        const Expr sliceWords = Bits(gx * gy * 4);
        k.Store(0, column, Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(1.0f))); // slice 0: no fog yet
        return k.Loop(int(gz), Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(1.0f)), [&](Expr i, Expr acc) {
            const Expr t0 = i / grid.z(), t1 = (i + 1.0f) / grid.z();
            const Expr d0 = t0 * t0 * grid.w(), d1 = t1 * t1 * grid.w();
            const Expr length = d1 - d0, mid = (d0 + d1) * 0.5f;
            const Expr p = cam + dir * mid;
            const Expr sigma = medium.x() * Exp(Max(p.y() - medium.z(), Expr(0.0f)) * -medium.y());
            Expr sunVisible = Expr(1.0f);
            if (shadowed) {
                const Expr hp = Point(p);
                const Expr sc = Combine(Dot4(s0, hp), Dot4(s1, hp), Dot4(s2, hp), Dot4(s3, hp));
                const Expr sp = sc / sc.w();
                const Expr uv = Combine(sp.x() * 0.5f + 0.5f, sp.y() * 0.5f + 0.5f, Expr(0.0f), Expr(0.0f));
                const Expr stored = Dot3(k.SampleNearest(0, uv), Combine(1.0f, 1.0f / 255.0f, 1.0f / 65025.0f, 0.0f));
                const Expr inside = Less(Abs(sp.x()), Expr(1.0f)) * Less(Abs(sp.y()), Expr(1.0f)) * Less(sp.z(), Expr(1.0f));
                sunVisible = Mix(Expr(1.0f), Select(stored - (sp.z() - shadowParams.x()), Expr(1.0f), Expr(0.0f)), inside);
            }
            const Expr light = sunLight * (phase * sunVisible) + skyLight;
            const Expr segment = Exp(sigma * length * -1.0f); // transmittance through this slice
            const Expr scattered = Combine(acc.x(), acc.y(), acc.z(), Expr(0.0f)) + light * (acc.w() * (1.0f - segment));
            const Expr next = Combine(scattered.x(), scattered.y(), scattered.z(), acc.w() * segment);
            k.Store(0, IAdd(column, IMul(ToInt(i + 1.0f), sliceWords)), next);
            return next;
        });
    });
    return buffer;
}

std::array<std::array<float, 4>, 6> FroxelUniforms(const FogSettings& s, const Mat4& vp) {
    return {Row(vp, 0), Row(vp, 1), Row(vp, 2), Row(vp, 3),
            std::array<float, 4>{float(std::clamp(s.gridX, 1, 256)), float(std::clamp(s.gridY, 1, 256)), float(std::clamp(s.gridZ, 1, 256)), s.maxDistance},
            std::array<float, 4>{s.density, s.heightFalloff, s.baseHeight, 0.0f}};
}

Expr ApplyFroxels(KernelContext& k, int buffer, Expr radiance, Expr world, Expr camera, const std::array<Expr, 6>& u) {
    const Expr grid = u[4];
    const Expr hp = Point(world);
    const Expr clip = Combine(Dot4(u[0], hp), Dot4(u[1], hp), Dot4(u[2], hp), Dot4(u[3], hp));
    const Expr ndc = clip / Max(clip.w(), Expr(1e-6f));
    const Expr rel = world - camera;
    const Expr distance = Sqrt(Max(Dot3(rel, rel), Expr(0.0f)));
    // cell coordinates: x / y at cell centres, z on the slice boundaries (z = gridZ * sqrt(d / max))
    const Expr fx = Clamp((ndc.x() * 0.5f + 0.5f) * grid.x() - 0.5f, Expr(0.0f), grid.x() - 1.0f);
    const Expr fy = Clamp((ndc.y() * 0.5f + 0.5f) * grid.y() - 0.5f, Expr(0.0f), grid.y() - 1.0f);
    const Expr fz = Clamp(Sqrt(Min(distance / grid.w(), Expr(1.0f))) * grid.z(), Expr(0.0f), grid.z());
    const Expr x0 = Floor(fx), y0 = Floor(fy), z0 = Floor(fz);
    const Expr wx = fx - x0, wy = fy - y0, wz = fz - z0;
    const Expr x1 = Min(x0 + 1.0f, grid.x() - 1.0f), y1 = Min(y0 + 1.0f, grid.y() - 1.0f), z1 = Min(z0 + 1.0f, grid.z());
    auto cell = [&](Expr x, Expr y, Expr z) { return k.Load(buffer, ToInt(((z * grid.y() + y) * grid.x() + x) * 4.0f)); };
    auto plane = [&](Expr z) { return Mix(Mix(cell(x0, y0, z), cell(x1, y0, z), wx), Mix(cell(x0, y1, z), cell(x1, y1, z), wx), wy); };
    const Expr fog = Mix(plane(z0), plane(z1), wz);
    // Beyond the grid: more fog at the density of the point's height, in the colour the grid's fog has per unit of
    // opacity (so far geometry fades into the haze instead of stopping at maxDistance)
    const Expr beyond = Max(distance - grid.w(), Expr(0.0f));
    const Expr sigma = u[5].x() * Exp(-u[5].y() * Max(world.y() - u[5].z(), Expr(0.0f)));
    const Expr through = Exp(-sigma * beyond);
    const Expr farColour = Combine(fog.x(), fog.y(), fog.z(), Expr(0.0f)) / Max(1.0f - fog.w(), Expr(1e-3f));
    const Expr lit = (radiance * through + farColour * (1.0f - through)) * fog.w() + Combine(fog.x(), fog.y(), fog.z(), Expr(0.0f));
    return Combine(lit.x(), lit.y(), lit.z(), radiance.w());
}

} // namespace macro::gfx
