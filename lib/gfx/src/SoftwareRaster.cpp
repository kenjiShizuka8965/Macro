// Software backend, part 2: the triangle rasteriser. Ideas taken from raylib's rlsw (MIT, docs/research/
// SoftwareRasterisers.md), adapted to a multi-threaded 2D pipeline:
//   - Setup once per triangle: attribute plane equations (value = a0 + dx*x + dy*y), a flat colour when all three
//     vertices agree, and the texture filter chosen from the UV derivatives (OpenGL-style min/mag selection).
//   - Variants: the span loop is a template instantiated per state (format, blend, smooth colour, texture, filter),
//     picked through a function pointer per triangle, so the inner loop has no state branches.
//   - Rectangles: two triangles forming an axis-aligned rectangle with affine attributes (sprites, text glyphs)
//     merge into one primitive with no edge maths at all.
//   - Spans with the top-left rule: a pixel is covered when its centre is inside, and centres exactly on an edge go
//     to one side only (x in [left, right), rows in [top, bottom)), so shared edges are drawn exactly once.
//   - Binning: primitives are sorted into 16-row bands once (in submission order, so blending stays ordered);
//     bands run in parallel on the job system and each clears its own rows.
#include <algorithm>
#include <cmath>
#include "FastMath.hpp"
#include "Software.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Simd.hpp"

namespace macro::gfx {

namespace {

constexpr int kBand = 16;
constexpr int kAttrs = 6; // r, g, b, a, u, v

struct Prim;
using SpanFn = void (*)(const Prim&, int y, int xa, int xb, const Buffer* tex, float* row);

struct Prim {
    int y0 = 0, y1 = 0;                      ///< rows [y0, y1)
    bool rect = false;
    float rx0 = 0, rx1 = 0;                  ///< rect: x extent
    float ex[3]{}, ey[3]{}, slope[3]{}, elo[3]{}, ehi[3]{}; ///< triangle edges: x = ex + (yc - ey) * slope for yc in [elo, ehi)
    float a0[kAttrs]{}, adx[kAttrs]{}, ady[kAttrs]{};
    SpanFn span = nullptr;
};

inline int CeilHalf(float v) { return static_cast<int>(std::ceil(v - 0.5f)); } // first pixel whose centre is >= v

// ---- the span loop, one instantiation per state -------------------------------------------------

template <bool Linear>
MACRO_FORCE_INLINE void Texel(const Buffer& t, float u, float v, float* o) {
    const int tw = int(t.desc.width), th = int(t.desc.height);
    if constexpr (!Linear) {
        const int x = std::clamp(int(fm::Floor(u * float(tw))), 0, tw - 1), y = std::clamp(int(fm::Floor(v * float(th))), 0, th - 1);
        const float* p = t.px.data() + (std::size_t(y) * tw + x) * 4;
        o[0] = p[0], o[1] = p[1], o[2] = p[2], o[3] = p[3];
    } else {
        const float fx = u * float(tw) - 0.5f, fy = v * float(th) - 0.5f;
        const float flx = fm::Floor(fx), fly = fm::Floor(fy), ax = fx - flx, ay = fy - fly;
        const int x0 = std::clamp(int(flx), 0, tw - 1), x1 = std::clamp(int(flx) + 1, 0, tw - 1);
        const int y0 = std::clamp(int(fly), 0, th - 1), y1 = std::clamp(int(fly) + 1, 0, th - 1);
        const float* r0 = t.px.data() + std::size_t(y0) * tw * 4;
        const float* r1 = t.px.data() + std::size_t(y1) * tw * 4;
        for (int k = 0; k < 4; ++k) {
            const float top = r0[x0 * 4 + k] + (r0[x1 * 4 + k] - r0[x0 * 4 + k]) * ax;
            const float bot = r1[x0 * 4 + k] + (r1[x1 * 4 + k] - r1[x0 * 4 + k]) * ax;
            o[k] = top + (bot - top) * ay;
        }
    }
}

template <Format F, Blend B, bool Smooth, bool Tex, bool Linear>
MACRO_FORCE_INLINE void SpanBody(const Prim& p, int y, int xa, int xb, const Buffer* tex, float* row) {
    const float xc = float(xa) + 0.5f, yc = float(y) + 0.5f;
    float attr[kAttrs];
    for (int k = 0; k < kAttrs; ++k) { attr[k] = p.a0[k] + p.adx[k] * xc + p.ady[k] * yc; }
    float* d = row + std::size_t(xa) * 4;
    for (int x = xa; x < xb; ++x, d += 4) {
        float c[4] = {attr[0], attr[1], attr[2], attr[3]};
        if constexpr (Tex) {
            float t[4];
            Texel<Linear>(*tex, attr[4], attr[5], t);
            c[0] *= t[0], c[1] *= t[1], c[2] *= t[2], c[3] *= t[3];
        }
        for (int k = 0; k < 4; ++k) {
            float v;
            if constexpr (B == Blend::Opaque) { v = c[k]; }
            else if constexpr (B == Blend::Additive) { v = d[k] + c[k] * c[3]; }
            else if constexpr (B == Blend::Multiply) { v = k < 3 ? c[k] * d[k] + d[k] * (1.0f - c[3]) : c[3] * c[3] + d[3] * (1.0f - c[3]); } // (premultiplied source rgb)
            else { v = c[k] * c[3] + d[k] * (1.0f - c[3]); }
            d[k] = RoundTo<F>(v);
        }
        if constexpr (Smooth) { for (int k = 0; k < 4; ++k) { attr[k] += p.adx[k]; } }
        if constexpr (Tex) { attr[4] += p.adx[4], attr[5] += p.adx[5]; }
    }
}

// Each variant compiled three times: baseline, AVX2+FMA+F16C (half-float rounding in hardware) and AVX-512; picked
// once per CPU.
template <Format F, Blend B, bool S, bool T, bool L>
void SpanBase(const Prim& p, int y, int xa, int xb, const Buffer* tex, float* row) { SpanBody<F, B, S, T, L>(p, y, xa, xb, tex, row); }
template <Format F, Blend B, bool S, bool T, bool L>
MACRO_SIMD_TARGET_AVX2 void SpanAvx2(const Prim& p, int y, int xa, int xb, const Buffer* tex, float* row) { SpanBody<F, B, S, T, L>(p, y, xa, xb, tex, row); }
template <Format F, Blend B, bool S, bool T, bool L>
MACRO_SIMD_TARGET_AVX512 void SpanAvx512(const Prim& p, int y, int xa, int xb, const Buffer* tex, float* row) { SpanBody<F, B, S, T, L>(p, y, xa, xb, tex, row); }
inline bool UseAvx2() {
    static const bool avx2 = ChosenSimd() >= SimdLevel::Avx2;
    return avx2;
}
template <Format F, Blend B, bool S, bool T, bool L>
SpanFn PickIsa() {
    static const bool avx512 = ChosenSimd() >= SimdLevel::Avx512;
    return avx512 ? &SpanAvx512<F, B, S, T, L> : UseAvx2() ? &SpanAvx2<F, B, S, T, L> : &SpanBase<F, B, S, T, L>;
}
template <Format F, Blend B, bool S, bool T>
SpanFn PickFilter(bool linear) { return linear ? PickIsa<F, B, S, T, true>() : PickIsa<F, B, S, T, false>(); }
template <Format F, Blend B, bool S>
SpanFn PickTex(bool tex, bool linear) { return tex ? PickFilter<F, B, S, true>(linear) : PickFilter<F, B, S, false>(false); }
template <Format F, Blend B>
SpanFn PickSmooth(bool smooth, bool tex, bool linear) { return smooth ? PickTex<F, B, true>(tex, linear) : PickTex<F, B, false>(tex, linear); }
template <Format F>
SpanFn PickBlend(Blend b, bool smooth, bool tex, bool linear) {
    switch (b) {
        case Blend::Opaque: return PickSmooth<F, Blend::Opaque>(smooth, tex, linear);
        case Blend::Additive: return PickSmooth<F, Blend::Additive>(smooth, tex, linear);
        case Blend::Multiply: return PickSmooth<F, Blend::Multiply>(smooth, tex, linear);
        case Blend::Alpha: break;
    }
    return PickSmooth<F, Blend::Alpha>(smooth, tex, linear);
}
SpanFn PickSpan(Format f, Blend b, bool smooth, bool tex, bool linear) {
    switch (f) {
        case Format::RGBA8: case Format::SRGBA8: return PickBlend<Format::RGBA8>(b, smooth, tex, linear); // (never an output)
        case Format::RGBA16F: return PickBlend<Format::RGBA16F>(b, smooth, tex, linear);
        case Format::RGBA32F: break;
    }
    return PickBlend<Format::RGBA32F>(b, smooth, tex, linear);
}

// ---- setup ------------------------------------------------------------------------------------

void Attrs(const Vertex& v, float* a) { a[0] = v.r, a[1] = v.g, a[2] = v.b, a[3] = v.a, a[4] = v.u, a[5] = v.v; }

/// Plane equations of all attributes. Returns false for degenerate (zero-area) triangles.
bool Planes(const Vertex& v0, const Vertex& v1, const Vertex& v2, Prim& p) {
    const float e1x = v1.x - v0.x, e1y = v1.y - v0.y, e2x = v2.x - v0.x, e2y = v2.y - v0.y;
    const float det = e1x * e2y - e2x * e1y;
    if (std::fabs(det) < 1e-12f) { return false; }
    const float inv = 1.0f / det;
    float a0[kAttrs], a1[kAttrs], a2[kAttrs];
    Attrs(v0, a0), Attrs(v1, a1), Attrs(v2, a2);
    for (int k = 0; k < kAttrs; ++k) {
        const float d1 = a1[k] - a0[k], d2 = a2[k] - a0[k];
        p.adx[k] = (d1 * e2y - d2 * e1y) * inv;
        p.ady[k] = (d2 * e1x - d1 * e2x) * inv;
        p.a0[k] = a0[k] - p.adx[k] * v0.x - p.ady[k] * v0.y;
    }
    return true;
}

bool SameColour(const Vertex& a, const Vertex& b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

/// Two triangles covering an axis-aligned rectangle (sharing its diagonal) whose attributes lie on one plane.
bool AsRect(const Vertex* t, Prim& p) {
    const Vertex* all[6] = {&t[0], &t[1], &t[2], &t[3], &t[4], &t[5]};
    float xs[2], ys[2];
    int nx = 0, ny = 0;
    for (const Vertex* v : all) {
        if (!std::any_of(xs, xs + nx, [&](float x) { return x == v->x; })) { if (nx == 2) { return false; } xs[nx++] = v->x; }
        if (!std::any_of(ys, ys + ny, [&](float y) { return y == v->y; })) { if (ny == 2) { return false; } ys[ny++] = v->y; }
    }
    if (nx != 2 || ny != 2) { return false; }
    int shared = 0;
    const Vertex* s[2] = {};
    for (int i = 0; i < 3; ++i) {
        for (int j = 3; j < 6; ++j) {
            if (t[i].x == t[j].x && t[i].y == t[j].y && shared < 2) { s[shared++] = &t[i]; break; }
        }
    }
    if (shared != 2 || s[0]->x == s[1]->x || s[0]->y == s[1]->y) { return false; } // must share the diagonal
    if (!Planes(t[0], t[1], t[2], p)) { return false; }
    for (int j = 3; j < 6; ++j) { // the second triangle's vertices must lie on the first one's planes
        float a[kAttrs];
        Attrs(t[j], a);
        for (int k = 0; k < kAttrs; ++k) {
            const float pred = p.a0[k] + p.adx[k] * t[j].x + p.ady[k] * t[j].y;
            if (std::fabs(pred - a[k]) > 1e-5f * (1.0f + std::fabs(a[k]))) { return false; }
        }
    }
    p.rect = true;
    p.rx0 = std::min(xs[0], xs[1]), p.rx1 = std::max(xs[0], xs[1]);
    p.y0 = CeilHalf(std::min(ys[0], ys[1])), p.y1 = CeilHalf(std::max(ys[0], ys[1]));
    return true;
}

bool AsTriangle(const Vertex& v0, const Vertex& v1, const Vertex& v2, Prim& p) {
    if (!Planes(v0, v1, v2, p)) { return false; }
    const Vertex* v[3] = {&v0, &v1, &v2};
    for (int i = 0; i < 3; ++i) {
        const Vertex& a = *v[i];
        const Vertex& b = *v[(i + 1) % 3];
        const bool flat = a.y == b.y;
        p.ex[i] = a.x, p.ey[i] = a.y;
        p.slope[i] = flat ? 0.0f : (b.x - a.x) / (b.y - a.y);
        p.elo[i] = flat ? 1.0f : std::min(a.y, b.y); // a horizontal edge never crosses a row centre: empty range
        p.ehi[i] = flat ? 0.0f : std::max(a.y, b.y);
    }
    p.y0 = CeilHalf(std::min({v0.y, v1.y, v2.y}));
    p.y1 = CeilHalf(std::max({v0.y, v1.y, v2.y}));
    return true;
}

/// Pixel range [xa, xb) of row y.
inline bool RowSpan(const Prim& p, int y, int W, int& xa, int& xb) {
    float l, r;
    if (p.rect) {
        l = p.rx0, r = p.rx1;
    } else {
        const float yc = float(y) + 0.5f;
        float xs[3];
        int n = 0;
        for (int i = 0; i < 3; ++i) {
            if (yc >= p.elo[i] && yc < p.ehi[i]) { xs[n++] = p.ex[i] + (yc - p.ey[i]) * p.slope[i]; }
        }
        if (n < 2) { return false; }
        l = std::min(xs[0], xs[1]), r = std::max(xs[0], xs[1]);
    }
    xa = std::max(CeilHalf(l), 0);
    xb = std::min(CeilHalf(r), W);
    return xa < xb;
}

} // namespace

void Rasterise(const FrameNode& node, const Buffer* texture, Buffer& out, IJobSystem& jobs) {
    const int Wc = int(out.desc.width), Hc = int(out.desc.height);
    const std::array<int, 4> clip = node.Scissored() ? std::array<int, 4>{std::max(node.scissor[0], 0), std::max(node.scissor[1], 0), std::min(node.scissor[2], Wc), std::min(node.scissor[3], Hc)}
                                                     : std::array<int, 4>{0, 0, Wc, Hc};
    if (out.desc.width != node.desc.width || out.desc.height != node.desc.height || out.px.size() != std::size_t(node.desc.width) * node.desc.height * 4) {
        Fill(out, node.desc);
    }
    out.desc = node.desc;
    const int W = int(out.desc.width), H = int(out.desc.height);
    const bool tex = texture && !texture->px.empty();
    const float tw = tex ? float(texture->desc.width) : 1.0f, th = tex ? float(texture->desc.height) : 1.0f;

    // Setup + binning (serial, in submission order).
    const auto& v = node.vertices;
    std::vector<Prim> prims;
    prims.reserve(v.size() / 3);
    for (std::size_t t = 0; t + 2 < v.size();) {
        Prim p;
        bool ok;
        std::size_t used = 3;
        if (t + 5 < v.size() && AsRect(&v[t], p)) {
            ok = true, used = 6;
        } else {
            ok = AsTriangle(v[t], v[t + 1], v[t + 2], p);
        }
        const bool smooth = used == 3 ? !(SameColour(v[t], v[t + 1]) && SameColour(v[t], v[t + 2]))
                                      : !(SameColour(v[t], v[t + 1]) && SameColour(v[t], v[t + 2]) && SameColour(v[t], v[t + 5]));
        t += used;
        p.y0 = std::max(p.y0, 0), p.y1 = std::min(p.y1, H);
        if (!ok || p.y0 >= p.y1) { continue; }
        // OpenGL-style filter choice: texels per pixel from the uv derivatives (squared, no sqrt needed).
        const float du = p.adx[4] * tw, dv = p.adx[5] * th, eu = p.ady[4] * tw, ev = p.ady[5] * th;
        const bool minified = std::max(du * du + eu * eu, dv * dv + ev * ev) > 1.0f;
        const bool linear = (minified ? node.sampler.min : node.sampler.mag) == Filter::Linear;
        p.span = PickSpan(out.desc.format, node.blend, smooth, tex, linear);
        prims.push_back(p);
    }
    const int bands = (H + kBand - 1) / kBand;
    std::vector<std::vector<std::uint32_t>> bins(static_cast<std::size_t>(bands));
    for (std::uint32_t i = 0; i < prims.size(); ++i) {
        for (int b = prims[i].y0 / kBand; b <= (prims[i].y1 - 1) / kBand; ++b) { bins[static_cast<std::size_t>(b)].push_back(i); }
    }

    float clear[4];
    for (int k = 0; k < 4; ++k) { clear[k] = RoundTo(out.desc.format, node.clear[k]); }
    jobs.ParallelFor(static_cast<std::uint32_t>(bands), 1, [&](std::uint32_t b0, std::uint32_t b1, std::uint32_t) {
        for (std::uint32_t band = b0; band < b1; ++band) {
            const int ylo = int(band) * kBand, yhi = std::min(H, ylo + kBand);
            float* first = out.px.data() + std::size_t(ylo) * W * 4;
            for (std::size_t i = 0; i < std::size_t(yhi - ylo) * W; ++i) { std::copy_n(clear, 4, first + i * 4); }
            for (std::uint32_t idx : bins[band]) {
                const Prim& p = prims[idx];
                for (int y = std::max(p.y0, ylo); y < std::min(p.y1, yhi); ++y) {
                    int xa, xb;
                    if (y < clip[1] || y >= clip[3] || !RowSpan(p, y, W, xa, xb)) { continue; }
                    xa = std::max(xa, clip[0]), xb = std::min(xb, clip[2]); // scissor
                    if (xa < xb) { p.span(p, y, xa, xb, texture, out.px.data() + std::size_t(y) * W * 4); }
                }
            }
        }
    });
}

} // namespace macro::gfx
