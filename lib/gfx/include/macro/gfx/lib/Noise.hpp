#pragma once
// gfx standard library: noise for shaders and CPU-side effects, as kernel-graph builders (see Math.hpp for the
// arithmetic style). Sources, all permissive:
//   - Value noise: hashed lattice + the quintic fade (Perlin's improved-noise fade, standard maths).
//   - Simplex: Ashima Arts / Stefan Gustavson "webgl-noise" (MIT), the table-free formulation - the same skewed
//     simplex domain and constants as OpenSimplex2 (Kurt Spencer, CC0); the seed mixes into the permutation in
//     place of a perm table.
//   - Worley F1: jittered feature point per cell, 3x3 search (Worley 1996, ACM - re-derived from the geometry).
//   - Fractal sum: successive octaves by lacunarity / gain (FastNoiseLite's fractal shape, MIT).
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// The quintic fade t^3(t(6t-15)+10) (C2-continuous; Perlin's improved noise).
inline Expr Fade(Expr t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

/// A hash of a 2D lattice point (or any two ints) with a salt (Math.hpp's Hash).
inline Expr Hash2(Expr a, Expr b, std::uint32_t salt = 0) { return Hash(IXor(ToInt(a), IMul(ToInt(b), Bits(0x9e3779b9u))), salt); }

/// Value noise 2D in [-1, 1]: the four lattice corners hashed to [-1, 1], bilinear with the fade.
inline Expr ValueNoise2D(Expr x, Expr y, std::uint32_t salt = 0) {
    const Expr xi = Floor(x), yi = Floor(y);
    const Expr u = Fade(x - xi), v = Fade(y - yi);
    auto corner = [&](Expr dx, Expr dy) { return Random01(Hash2(xi + dx, yi + dy, salt), salt) * 2.0f - 1.0f; };
    return Mix(Mix(corner(0, 0), corner(1, 0), u), Mix(corner(0, 1), corner(1, 1), u), v);
}

/// mod289, componentwise (Ashima webgl-noise, MIT): x - 289 * floor(x / 289).
inline Expr Mod289(Expr x) { return x - Floor(x * (1.0f / 289.0f)) * 289.0f; }
/// Ashima's permute(x) = mod289(x^2 * 34 + x).
inline Expr Permute(Expr x) { return Mod289((x * 34.0f + 1.0f) * x); }
/// Ashima's taylorInvSqrt.
inline Expr TaylorInvSqrt(Expr r) { return Expr(1.79284291400159f) - r * 0.85373472095314f; }

/// Simplex noise 2D in [-1, 1] (Ashima webgl-noise snoise, MIT; the seed rides along in the permutation).
inline Expr Simplex2D(Expr x, Expr y, std::uint32_t salt = 0) {
    constexpr float kC0 = 0.211324865405187f;  // C.x = (sqrt(3) - 1) / 2
    constexpr float kC1 = 0.366025403784439f;  // C.y = (sqrt(3) - 1) / 6... (the skew constant)
    constexpr float kC2 = -0.577350269189626f; // C.z = -1 + 2 * C.x
    constexpr float kC3 = 0.024390243902439f;  // C.w = 1 / 41
    const Expr skew = (x + y) * kC1;
    const Expr i = Combine(Floor(x + skew), Floor(y + skew), 0, 0);
    const Expr t = (i.x() + i.y()) * kC0;
    const Expr x0 = Combine(x - i.x() + t, y - i.y() + t, 0, 0); // the first corner, unskewed
    const Expr greater = Step(x0.y(), x0.x());                   // x0.x >= x0.y ? 1 : 0
    const Expr i1 = Combine(greater, 1.0f - greater, 0, 0);      // the second corner's lattice offset
    const Expr x1 = Combine(x0.x() + kC0 - i1.x(), x0.y() + kC0 - i1.y(), 0, 0);
    const Expr x2 = Combine(x0.x() + kC2, x0.y() + kC2, 0, 0);
    Expr p = Permute(i.y() + Combine(0.0f, i1.y(), 1.0f, 0));
    p = Permute(p + i.x() + Combine(0.0f, i1.x(), 1.0f, 0) + ToFloat(Bits(salt))); // (float: exact for salt < 2^24)
    const Expr d0 = x0.x() * x0.x() + x0.y() * x0.y(), d1 = x1.x() * x1.x() + x1.y() * x1.y(), d2 = x2.x() * x2.x() + x2.y() * x2.y();
    const Expr mRaw = Max(0.5f - Combine(d0, d1, d2, 0), Expr(0.0f));
    const Expr m = mRaw * mRaw * mRaw * mRaw; // m^4
    const Expr g = 2.0f * Fract(p * kC3) - 1.0f; // a pseudo-gradient per corner
    const Expr h = Abs(g) - 0.5f;
    const Expr a0 = g - Floor(g + 0.5f);         // g - round(g)
    const Expr w = TaylorInvSqrt(a0 * a0 + h * h); // the radius correction
    const Expr n0 = w.x() * (a0.x() * x0.x() + h.x() * x0.y());
    const Expr n1 = w.y() * (a0.y() * x1.x() + h.y() * x1.y());
    const Expr n2 = w.z() * (a0.z() * x2.x() + h.z() * x2.y());
    return (m.x() * n0 + m.y() * n1 + m.z() * n2) * 130.0f;
}

/// Simplex noise 3D in [-1, 1] (Ashima webgl-noise snoise, MIT; the seed rides along in the permutation).
inline Expr Simplex3D(Expr v, std::uint32_t salt = 0) {
    constexpr float kCx = 1.0f / 6.0f;   // C.x
    constexpr float kCy = -1.0f / 3.0f;  // C.y (= -1 + 3 * C.x)
    const Expr one = Combine(1, 1, 1, 0);
    const Expr half = Combine(0.5f, 0.5f, 0.5f, 0);
    // first corner
    const Expr s = Dot3(v, Combine(kCy, kCy, kCy, 0));
    const Expr i = Floor(v + one * s.x());
    const Expr t = Dot3(i, Combine(kCx, kCx, kCx, 0));
    const Expr x0 = v - i + one * t;
    // the other corners (Ashima's step trick)
    const Expr g = Step(x0.Swz(1, 2, 0, 3), x0.Swz(0, 1, 2, 3)); // g = step(x0.yzx, x0.xyz)
    const Expr l = 1.0f - g;
    const Expr i1 = Min(g.Swz(0, 1, 2, 3), l.Swz(2, 0, 1, 3)); // min(g.xyz, l.zxy)
    const Expr i2 = Max(g.Swz(0, 1, 2, 3), l.Swz(2, 0, 1, 3)); // max(g.xyz, l.zxy)
    const Expr x1 = x0 - i1 + one * kCx;
    const Expr x2 = x0 - i2 + one * kCx * 2.0f;
    const Expr x3 = x0 - half;
    // permutation (the seed rides along in i.x's term)
    Expr p = Permute(i.Swz(2, 2, 2, 2) + Combine(0.0f, i1.z(), i2.z(), 1.0f));
    p = Permute(p + i.Swz(1, 1, 1, 1) + Combine(0.0f, i1.y(), i2.y(), 1.0f));
    p = Permute(p + i.Swz(0, 0, 0, 0) + Combine(0.0f, i1.x(), i2.x(), 1.0f) + ToFloat(Bits(salt)));
    // gradients: a 7x7 grid mapped onto an octahedron (Ashima's ns / j / a0 machinery)
    const Expr ns = Combine(0.2857142857142857f, -0.9285714285714286f, 0.14285714285714285f, 0); // (2/7, 0.5/7 - 1, 1/7)
    const Expr j = p - Floor(p * (ns.z() * ns.z())) * 49.0f; // mod(p, 49)
    const Expr xg = Floor(j * ns.z());
    const Expr yg = Floor(j - xg * 7.0f);
    const Expr gx = xg * ns.x() + ns.y();
    const Expr gy = yg * ns.x() + ns.y();
    const Expr h = 1.0f - Abs(gx) - Abs(gy);
    const Expr b0 = Combine(gx.x(), gx.y(), gy.x(), gy.y());
    const Expr b1 = Combine(gx.z(), gx.w(), gy.z(), gy.w());
    const Expr s0 = Floor(b0) * 2.0f + 1.0f;
    const Expr s1 = Floor(b1) * 2.0f + 1.0f;
    const Expr sh = Step(h, Expr(0.0f)) * -1.0f;             // -step(h, 0): -1 where h <= 0
    const Expr a0 = b0.Swz(0, 3, 1, 2) + s0.Swz(0, 3, 1, 2) * sh.Swz(0, 0, 1, 1); // b0.xzyw + s0.xzyw * sh.xxyy
    const Expr a1 = b1.Swz(0, 3, 1, 2) + s1.Swz(0, 3, 1, 2) * sh.Swz(2, 2, 3, 3); // b1.xzyw + s1.xzyw * sh.zzww
    Expr p0 = Combine(a0.x(), a0.y(), h.x(), 0);
    Expr p1 = Combine(a0.z(), a0.w(), h.y(), 0);
    Expr p2 = Combine(a1.x(), a1.y(), h.z(), 0);
    Expr p3 = Combine(a1.z(), a1.w(), h.w(), 0);
    // normalise the gradients, then the per-corner contributions
    const Expr norm = TaylorInvSqrt(Combine(Dot3(p0, p0), Dot3(p1, p1), Dot3(p2, p2), Dot3(p3, p3)));
    p0 = p0 * norm.x(), p1 = p1 * norm.y(), p2 = p2 * norm.z(), p3 = p3 * norm.w();
    const Expr mRaw = Max(0.6f - Combine(Dot3(x0, x0), Dot3(x1, x1), Dot3(x2, x2), Dot3(x3, x3)), Expr(0.0f));
    const Expr m = mRaw * mRaw;
    return (m.x() * Dot3(p0, x0) + m.y() * Dot3(p1, x1) + m.z() * Dot3(p2, x2) + m.w() * Dot3(p3, x3)) * 42.0f;
}

/// Worley (cellular) noise 2D, F1: the distance to the nearest jittered feature point of the 3x3 neighbourhood,
/// squared metric (so [0, ~1.2]; scale by Sqrt for the true distance) (Worley 1996, re-derived).
inline Expr Worley2D(Expr x, Expr y, std::uint32_t salt = 0) {
    const Expr xi = Floor(x), yi = Floor(y);
    Expr best = Expr(8.0f);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const Expr jx = Random01(Hash2(xi + Expr(float(dx)), yi + Expr(float(dy)), salt), salt + 1u);
            const Expr jy = Random01(Hash2(xi + Expr(float(dx)), yi + Expr(float(dy)), salt + 2u), salt + 3u);
            const Expr ddx = x - (xi + Expr(float(dx)) + jx), ddy = y - (yi + Expr(float(dy)) + jy);
            best = Min(best, ddx * ddx + ddy * ddy);
        }
    }
    return best;
}

/// Fractal (fBm) sum of `noise(i * freq)` over `octaves` octaves: sum += amplitude * noise(...), amplitude *= gain,
/// freq *= lacunarity. The kernel's float4 accumulator carries (sum, amplitude, freq, -), so it needs a
/// KernelContext (a plain Expr builder has no loops).
template <typename Noise>
Expr FractalSum(KernelContext& k, Noise noise, Expr x, Expr y, int octaves, float lacunarity = 2.0f, float gain = 0.5f) {
    Expr acc = Combine(Expr(0.0f), Expr(1.0f), Expr(1.0f), Expr(0.0f));
    return k.Loop(octaves, acc, [&](Expr, Expr a) {
        const Expr n = noise(x * a.z(), y * a.z());
        return Combine(a.x() + a.y() * n, a.y() * gain, a.z() * lacunarity, 0.0f);
    }).x();
}

} // namespace macro::gfx::lib
