#pragma once
// gfx standard library: sampling helpers as kernel-graph builders (see Math.hpp). Sources, all permissive:
//   - Base-2 van der Corput / Hammersley: the standard bit-reversal form (pbrt-v4's lowdiscrepancy, BSD-style; the
//     24-bit precision keeps the value below 1 exactly, like Math.hpp's Random01).
//   - Cosine hemisphere: z = sqrt(1 - u2) with r = sqrt(u2), phi = 2 pi u1 (pbrt-v4 / standard).
//   - GGX VNDF sampling: Heitz 2018 "Sampling the GGX Distribution of Visible Normals" (JCGT), Listing 1 verbatim.
//   - Spherical Fibonacci: Keinert et al. 2015 "Spherical Fibonacci Mapping" (ACM): golden-angle spiral on the sphere.
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// Base-2 van der Corput radical inverse via bit reversal (32-bit rounds, 24 high bits taken as the value, so the
/// result is in [0, 1) and exact at 2^-24 granularity).
inline Expr RadicalInverseVdC(Expr bits) {
    bits = IOr(IShl(bits, Bits(16)), IShr(bits, Bits(16)));
    bits = IOr(IShl(IAnd(bits, Bits(0x55555555u)), Bits(1)), IShr(IAnd(bits, Bits(0xAAAAAAAAu)), Bits(1)));
    bits = IOr(IShl(IAnd(bits, Bits(0x33333333u)), Bits(2)), IShr(IAnd(bits, Bits(0xCCCCCCCCu)), Bits(2)));
    bits = IOr(IShl(IAnd(bits, Bits(0x0F0F0F0Fu)), Bits(4)), IShr(IAnd(bits, Bits(0xF0F0F0F0u)), Bits(4)));
    bits = IOr(IShl(IAnd(bits, Bits(0x00FF00FFu)), Bits(8)), IShr(IAnd(bits, Bits(0xFF00FF00u)), Bits(8)));
    return ToFloat(IShr(bits, Bits(8))) * (1.0f / 16777216.0f);
}

/// The Hammersley (i, N) point as (xi, yi) in the xy of the result: (Phi2(i), i / N).
inline Expr Hammersley2D(Expr i, Expr n) {
    return Combine(RadicalInverseVdC(ToInt(i)), ToFloat(ToInt(i)) / Max(ToFloat(ToInt(n)), Expr(1.0f)), 0, 0);
}

/// A tangent frame around `n` (unit): (tangent, bitangent, n) packed as three float4s. The up vector switches at
/// |n.y| = 1 so the frame exists at the poles.
inline void TangentFrame(Expr n, Expr& t, Expr& b) {
    const Expr up = Select(Abs(n.y()) - 0.999f, Combine(0, 0, 1, 0), Combine(1, 0, 0, 0)); // |n.y| < 0.999 ? z : x
    t = Normalize3(Cross3(up, n));
    b = Cross3(n, t);
}

/// A cosine-weighted hemisphere direction about the unit normal `n` from u = (u1, u2): pdf cos(theta) / pi.
inline Expr CosineHemisphere(Expr n, Expr u) {
    const Expr phi = u.x() * 6.283185307179586f, r = Sqrt(u.y());
    Expr t, b;
    TangentFrame(n, t, b);
    return t * (r * Cos(phi)) + b * (r * Sin(phi)) + n * Sqrt(Max(1.0f - u.y(), Expr(0.0f)));
}

/// A GGX half-vector sampled with the visible-normal distribution (Heitz 2018, Listing 1): Ve the (unit) view
/// direction, alpha the isotropic roughness parameter, u = (U1, U2). Returns the half-vector in world space.
inline Expr SampleGGXVndf(Expr ve, float alpha, Expr u) {
    const Expr vh = Normalize3(Combine(ve.x() * alpha, ve.y() * alpha, ve.z(), 0)); // stretch view
    const float lensq = 0.0f; // (the lensq branch below is branchless: T1 = -Vh.y, Vh.x when len > 0)
    (void)lensq;
    const Expr len = Sqrt(Max(vh.x() * vh.x() + vh.y() * vh.y(), Expr(1e-12f)));
    const Expr t1 = Select(vh.x() * vh.x() + vh.y() * vh.y() - 1e-12f, Combine(-vh.y(), vh.x(), 0, 0) / len, Combine(1, 0, 0, 0));
    const Expr t2 = Cross3(vh, t1);
    const float kPi = 6.283185307179586f;
    const Expr r = Sqrt(u.x()), phi = u.y() * kPi;
    Expr t1v = r * Cos(phi), t2v = r * Sin(phi);
    const float s = 0.5f; // (isotropic: Vh.z is not constant, so s stays per-pixel below)
    const Expr sv = 0.5f * (1.0f + vh.z());
    (void)s;
    t2v = (1.0f - sv) * Sqrt(Max(1.0f - t1v * t1v, Expr(0.0f))) + sv * t2v;
    const Expr nh = t1 * t1v + t2 * t2v + vh * Sqrt(Max(1.0f - t1v * t1v - t2v * t2v, Expr(0.0f)));
    return Normalize3(Combine(nh.x() * alpha, nh.y() * alpha, Max(nh.z(), Expr(0.0f)), 0)); // unstretch
}

/// Direction i of N on the golden-angle spiral (Keinert et al. 2015): z from 1 to -1, radius from the sphere.
inline Expr SphericalFibonacci(Expr i, Expr n) {
    const float kPi = 3.141592653589793f;
    const Expr goldenAngle = kPi * (3.0f - Sqrt(Expr(5.0f)));
    const Expr z = 1.0f - (2.0f * ToFloat(ToInt(i)) + 1.0f) / Max(ToFloat(ToInt(n)), Expr(1.0f));
    const Expr r = Sqrt(Max(1.0f - z * z, Expr(0.0f)));
    const Expr theta = goldenAngle * ToFloat(ToInt(i));
    return Combine(r * Cos(theta), r * Sin(theta), z, 0);
}

} // namespace macro::gfx::lib
