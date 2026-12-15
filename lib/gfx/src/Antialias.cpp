// SMAA 1x and FXAA as gfx kernels (see Antialias.hpp). The SMAA passes follow SMAA.hlsl (iryoku/smaa, MIT) function
// by function - names in the comments - with SMAA's y axis = our row index (the algorithm is symmetric, and the
// lookup textures are read in their own row order). Lookup textures: vendor/smaa (MIT).
#include "macro/gfx/Antialias.hpp"

#include <array>
#include <cstdint>
#include <vector>

#include "AreaTex.h"
#include "SearchTex.h"

namespace macro::gfx {

namespace {

Expr PerceptualLuma(Expr c) { return Dot3(Sqrt(Max(c, Expr(0.0f))), Combine(Expr(0.2126f), Expr(0.7152f), Expr(0.0722f), Expr(0.0f))); } // perceptual: ~gamma 2
Expr Step(Expr edge, Expr x) { return 1.0f - Less(x, edge); }                                     // x >= edge
Expr Round(Expr x) { return Floor(x + 0.5f); }

/// The reference lookup textures as RGBA8 words (area: RG = the two areas; search: R).
const std::vector<std::uint32_t>& AreaWords() {
    static const std::vector<std::uint32_t> w = [] {
        std::vector<std::uint32_t> v(std::size_t(AREATEX_WIDTH) * AREATEX_HEIGHT);
        for (std::size_t i = 0; i < v.size(); ++i) { v[i] = std::uint32_t(areaTexBytes[i * 2]) | std::uint32_t(areaTexBytes[i * 2 + 1]) << 8 | 0xff000000u; }
        return v;
    }();
    return w;
}
const std::vector<std::uint32_t>& SearchWords() {
    static const std::vector<std::uint32_t> w = [] {
        std::vector<std::uint32_t> v(std::size_t(SEARCHTEX_WIDTH) * SEARCHTEX_HEIGHT);
        for (std::size_t i = 0; i < v.size(); ++i) { v[i] = std::uint32_t(searchTexBytes[i]) | 0xff000000u; }
        return v;
    }();
    return w;
}

} // namespace

Image Smaa(FrameBuilder& f, Image colour, const SmaaSettings& s) {
    const ImageDesc desc = colour.desc;
    const float W = float(desc.width), H = float(desc.height), rx = 1.0f / W, ry = 1.0f / H;
    const float threshold = s.threshold;
    const int steps = std::max(1, std::min(s.maxSearchSteps, 32));

    // 1. SMAALumaEdgeDetectionPS: r = edge on the left, g = edge on the "top" (row - 1), with local contrast adaptation.
    const Image edges = f.Kernel(s.name + ".edges", {colour}, {desc.width, desc.height, Format::RGBA8}, [&](KernelContext& k) {
        const Expr L = PerceptualLuma(k.Sample(0)), left = PerceptualLuma(k.Sample(0, -1, 0)), top = PerceptualLuma(k.Sample(0, 0, -1));
        const Expr right = PerceptualLuma(k.Sample(0, 1, 0)), bottom = PerceptualLuma(k.Sample(0, 0, 1));
        const Expr leftLeft = PerceptualLuma(k.Sample(0, -2, 0)), topTop = PerceptualLuma(k.Sample(0, 0, -2));
        const Expr dLeft = Abs(L - left), dTop = Abs(L - top);
        const Expr maxDelta = Max(Max(Max(dLeft, dTop), Max(Abs(L - right), Abs(L - bottom))), Max(Abs(left - leftLeft), Abs(top - topTop)));
        const Expr e0 = Step(Expr(threshold), dLeft) * Step(maxDelta, dLeft * 2.0f), e1 = Step(Expr(threshold), dTop) * Step(maxDelta, dTop * 2.0f);
        return Combine(e0, e1, 0.0f, 0.0f);
    });

    // 2. SMAABlendingWeightCalculationPS (no diagonals, no corners): rg = weights of the edge above, ba = on the left.
    const Image area = f.Texture("smaa.area", {AREATEX_WIDTH, AREATEX_HEIGHT, Format::RGBA8}, AreaWords(), 1);
    const Image search = f.Texture("smaa.search", {SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, Format::RGBA8}, SearchWords(), 1);
    const Image weights = f.Kernel(s.name + ".weights", {edges, area, search}, {desc.width, desc.height, Format::RGBA8}, [&](KernelContext& k) {
        const Expr p = k.Pixel(); // (x + 0.5, y + 0.5): SMAA's pixcoord
        const Expr u = p.x() * rx, v = p.y() * ry;
        const Expr e = k.Sample(0);
        const float reach = 2.0f * float(steps);
        // SMAASearchLength: how far the edge really goes past the last 2-pixel step (search texture, point sampled).
        auto searchLength = [&](Expr ex, Expr ey, float offset) {
            const float sx = (66.0f * 0.5f - 1.0f) / 64.0f, sy = (-33.0f + 1.0f) / 16.0f;
            const float bx = (66.0f * offset + 0.5f) / 64.0f, by = (33.0f - 0.5f) / 16.0f;
            return k.SampleNearest(2, Combine(ex * sx + bx, ey * sy + by, 0.0f, 0.0f)).x();
        };
        // SMAASearchXLeft / XRight: march 2 pixels per step on bilinear fetches (each reads two edges) while the edge
        // continues; acc = (x, y, e.r, e.g), starting with e = (0, 1).
        auto searchX = [&](Expr x, Expr y, Expr end, float dir) {
            const Expr r = k.LoopWhile(steps + 1, Combine(x, y, Expr(0.0f), Expr(1.0f)), [&](Expr, Expr acc) {
                const Expr ee = k.SampleUV(0, Combine(acc.x(), acc.y(), 0.0f, 0.0f));
                const Expr nx = acc.x() + dir * 2.0f * rx;
                const Expr inRange = dir < 0 ? Less(end, nx) : Less(nx, end);
                const Expr go = inRange * Less(Expr(0.8281f), ee.y()) * Less(ee.x(), Expr(1e-4f));
                return std::pair{Combine(nx, acc.y(), ee.x(), ee.y()), go - 0.5f};
            });
            const Expr offset = searchLength(r.z(), r.w(), dir < 0 ? 0.0f : 0.5f) * (-255.0f / 127.0f) + 3.25f;
            return r.x() - dir * rx * offset;
        };
        // SMAASearchYUp / YDown: the same down a column, e starting (1, 0), the search texture read with e.gr.
        auto searchY = [&](Expr x, Expr y, Expr end, float dir) {
            const Expr r = k.LoopWhile(steps + 1, Combine(x, y, Expr(1.0f), Expr(0.0f)), [&](Expr, Expr acc) {
                const Expr ee = k.SampleUV(0, Combine(acc.x(), acc.y(), 0.0f, 0.0f));
                const Expr ny = acc.y() + dir * 2.0f * ry;
                const Expr inRange = dir < 0 ? Less(end, ny) : Less(ny, end);
                const Expr go = inRange * Less(Expr(0.8281f), ee.x()) * Less(ee.y(), Expr(1e-4f));
                return std::pair{Combine(acc.x(), ny, ee.x(), ee.y()), go - 0.5f};
            });
            const Expr offset = searchLength(r.w(), r.z(), dir < 0 ? 0.0f : 0.5f) * (-255.0f / 127.0f) + 3.25f;
            return r.y() - dir * ry * offset;
        };
        // SMAAArea: coverage for the distances to both ends (sqrt-packed) and the crossing edges' shapes e1, e2.
        auto areaOf = [&](Expr d0, Expr d1, Expr e1, Expr e2) {
            const Expr tx = (Round(e1 * 4.0f) * 16.0f + Sqrt(d0) + 0.5f) * (1.0f / float(AREATEX_WIDTH));
            const Expr ty = (Round(e2 * 4.0f) * 16.0f + Sqrt(d1) + 0.5f) * (1.0f / float(AREATEX_HEIGHT));
            return k.SampleUV(1, Combine(tx, ty, 0.0f, 0.0f));
        };
        // Edge on top (e.g): along the row, offsets as SMAABlendingWeightCalculationVS.
        const Expr ty = v - 0.125f * ry;
        const Expr leftX = searchX(u - 0.25f * rx, ty, u - 0.25f * rx - reach * rx, -1.0f);
        const Expr rightX = searchX(u + 1.25f * rx, ty, u + 1.25f * rx + reach * rx, 1.0f);
        const Expr top1 = k.SampleUV(0, Combine(leftX, v - 0.25f * ry, 0.0f, 0.0f)).x();
        const Expr top2 = k.SampleUV(0, Combine(rightX + rx, v - 0.25f * ry, 0.0f, 0.0f)).x();
        const Expr topArea = areaOf(Abs(Round(leftX * W - p.x())), Abs(Round(rightX * W - p.x())), top1, top2);
        // Edge on the left (e.r): along the column.
        const Expr lx = u - 0.125f * rx;
        const Expr upY = searchY(lx, v - 0.25f * ry, v - 0.25f * ry - reach * ry, -1.0f);
        const Expr downY = searchY(lx, v + 1.25f * ry, v + 1.25f * ry + reach * ry, 1.0f);
        const Expr left1 = k.SampleUV(0, Combine(u - 0.25f * rx, upY, 0.0f, 0.0f)).y();
        const Expr left2 = k.SampleUV(0, Combine(u - 0.25f * rx, downY + ry, 0.0f, 0.0f)).y();
        const Expr leftArea = areaOf(Abs(Round(upY * H - p.y())), Abs(Round(downY * H - p.y())), left1, left2);
        const Expr rg = Select(e.y(), topArea, Expr(0.0f)), ba = Select(e.x(), leftArea, Expr(0.0f));
        return Combine(rg.x(), rg.y(), ba.x(), ba.y());
    });

    // 3. SMAANeighborhoodBlendingPS: each pixel blends towards the neighbour across its strongest edge.
    return f.Kernel(s.name, {colour, weights}, desc, [&](KernelContext& k) {
        const Expr p = k.Pixel();
        const Expr uv = Combine(p.x() * rx, p.y() * ry, 0.0f, 0.0f);
        const Expr here = k.Sample(1);
        const Expr a = Combine(k.Sample(1, 1, 0).w(), k.Sample(1, 0, 1).y(), here.z(), here.x()); // right.a, bottom.g, (left) z, (top) x
        const Expr c = k.Sample(0);
        const Expr horizontal = Less(Max(a.y(), a.w()), Max(a.x(), a.z())); // max(horizontal) > max(vertical)
        // h: offsets (a.x, 0) / (-a.z, 0) along x, else (0, a.y) / (0, -a.w) along y; weights the same pair.
        const Expr w0 = Select(horizontal, a.x(), a.y()), w1 = Select(horizontal, a.z(), a.w());
        const Expr sum = Max(w0 + w1, Expr(1e-6f));
        const Expr o0 = Select(horizontal, Combine(a.x() * rx, 0.0f, 0.0f, 0.0f), Combine(0.0f, a.y() * ry, 0.0f, 0.0f));
        const Expr o1 = Select(horizontal, Combine(-a.z() * rx, 0.0f, 0.0f, 0.0f), Combine(0.0f, -a.w() * ry, 0.0f, 0.0f));
        const Expr blended = k.SampleUV(0, uv + o0) * (w0 / sum) + k.SampleUV(0, uv + o1) * (w1 / sum);
        return Select(Less(Dot4(a, Expr(1.0f)), Expr(1e-5f)), c, blended);
    });
}

Image Fxaa(FrameBuilder& f, Image colour, const FxaaSettings& s) {
    const ImageDesc desc = colour.desc;
    const float rx = 1.0f / float(desc.width), ry = 1.0f / float(desc.height);
    return f.Kernel(s.name, {colour}, desc, [&](KernelContext& k) {
        const Expr p = k.Pixel();
        const Expr uv = Combine(p.x() * rx, p.y() * ry, 0.0f, 0.0f);
        auto at = [&](float dx, float dy) { return k.SampleUV(0, uv + Combine(Expr(dx * rx), Expr(dy * ry), Expr(0.0f), Expr(0.0f))); };
        const Expr m = k.Sample(0);
        const Expr lumaM = PerceptualLuma(m), lumaNw = PerceptualLuma(at(-0.5f, -0.5f)), lumaSw = PerceptualLuma(at(-0.5f, 0.5f));
        const Expr lumaNe = PerceptualLuma(at(0.5f, -0.5f)) + 1.0f / 384.0f, lumaSe = PerceptualLuma(at(0.5f, 0.5f));
        const Expr lumaMax = Max(Max(lumaNe, lumaSe), Max(lumaNw, lumaSw)), lumaMin = Min(Min(lumaNe, lumaSe), Min(lumaNw, lumaSw));
        const Expr range = Max(lumaMax, lumaM) - Min(lumaMin, lumaM);
        const Expr limit = Max(Expr(s.edgeThresholdMin), lumaMax * s.edgeThreshold);
        const Expr swMinusNe = lumaSw - lumaNe, seMinusNw = lumaSe - lumaNw;
        Expr dir = Combine(swMinusNe + seMinusNw, swMinusNe - seMinusNw, 0.0f, 0.0f);
        dir = dir / Sqrt(Max(Dot3(dir, dir), Expr(1e-12f)));
        const Expr d1 = Combine(dir.x() * 0.5f * rx, dir.y() * 0.5f * ry, 0.0f, 0.0f);
        const Expr n1 = k.SampleUV(0, uv - d1), p1 = k.SampleUV(0, uv + d1);
        const Expr dirAbsMin = Min(Abs(dir.x()), Abs(dir.y())) * s.edgeSharpness;
        const Expr dir2 = Clamp(dir / Max(dirAbsMin, Expr(1e-6f)), Expr(-2.0f), Expr(2.0f));
        const Expr d2 = Combine(dir2.x() * 2.0f * rx, dir2.y() * 2.0f * ry, 0.0f, 0.0f);
        const Expr n2 = k.SampleUV(0, uv - d2), p2 = k.SampleUV(0, uv + d2);
        const Expr a = n1 + p1, b = (n2 + p2) * 0.25f + a * 0.25f;
        const Expr lumaB = PerceptualLuma(b);
        const Expr twoTap = Less(lumaB, lumaMin) + Less(lumaMax, lumaB); // outside the local range: the 2 near taps
        const Expr filtered = Select(twoTap, a * 0.5f, b);
        return Select(Less(range, limit), m, Combine(filtered.x(), filtered.y(), filtered.z(), m.w()));
    });
}

} // namespace macro::gfx
