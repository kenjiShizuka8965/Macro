#pragma once
// gfx standard library: small kernel-graph helpers every effect and renderer shares (header-only; plain Expr
// arithmetic, so all backends and the interpreter agree). Add a helper here as soon as a second file needs it.
#include <cstdint>

#include "macro/core/Math3D.hpp"
#include "macro/core/gfx/Kernel.hpp"

namespace macro::gfx::lib {

// ---- vectors (xyz in a float4; w as noted)
inline Expr Vec(Vec3 v, float w = 0.0f) { return Combine(Expr(v.x), Expr(v.y), Expr(v.z), Expr(w)); }
inline Expr Xyz(Expr v) { return Combine(v.x(), v.y(), v.z(), Expr(0.0f)); }       ///< w = 0 (a direction)
inline Expr Point(Expr v) { return Combine(v.x(), v.y(), v.z(), Expr(1.0f)); }     ///< w = 1 (a position)
inline Expr Cross3(Expr a, Expr b) { return a.Swz(1, 2, 0, 3) * b.Swz(2, 0, 1, 3) - a.Swz(2, 0, 1, 3) * b.Swz(1, 2, 0, 3); }
inline Expr Length3(Expr v) { return Sqrt(Max(Dot3(v, v), Expr(1e-30f))); }       ///< (never 0: safe to divide by)
inline Expr Normalize3(Expr v) { return v / Sqrt(Max(Dot3(v, v), Expr(1e-12f))); }
/// row-major matrix rows as four uniforms: M * p (p a float4)
inline Expr MulRows(Expr r0, Expr r1, Expr r2, Expr r3, Expr p) { return Combine(Dot4(r0, p), Dot4(r1, p), Dot4(r2, p), Dot4(r3, p)); }

// ---- scalar functions
inline Expr Step(Expr edge, Expr x) { return 1.0f - Less(x, edge); } ///< x >= edge ? 1 : 0
inline Expr Round(Expr x) { return Floor(x + 0.5f); }
inline Expr Sigmoid(Expr x) { return Expr(1.0f) / (Exp(Clamp(x, Expr(-60.0f), Expr(60.0f)) * -1.0f) + 1.0f); }
inline Expr Tanh(Expr x) { const Expr e = Exp(Clamp(x, Expr(-15.0f), Expr(15.0f)) * 2.0f); return Expr(1.0f) - Expr(2.0f) / (e + 1.0f); }
inline Expr Erf(Expr x) { // Abramowitz & Stegun 7.1.26 (|error| < 1.5e-7)
    const Expr a = Abs(x), t = Expr(1.0f) / (a * 0.3275911f + 1.0f);
    const Expr poly = ((((t * 1.061405429f - 1.453152027f) * t + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t;
    const Expr y = Expr(1.0f) - poly * Exp(a * a * -1.0f);
    return Select(x, y, y * -1.0f);
}

// ---- neural-network activations
inline Expr Silu(Expr x) { return x * Sigmoid(x); }
inline Expr Gelu(Expr x) { return x * 0.5f * (Erf(x * 0.70710678f) + 1.0f); } ///< exact (erf) GELU, as PyTorch's default
inline Expr Relu(Expr x) { return Max(x, Expr(0.0f)); }
inline Expr SoftClip(Expr x, float limit) { return Tanh(x / limit) * limit; }

// ---- colour
inline Expr PerceptualLuma(Expr c) { return gfx::Luma(Sqrt(Max(c, Expr(0.0f)))); } ///< ~gamma 2 (gfx::Luma: linear Rec.709)

// ---- hashing / random
/// Integer hash (murmur-style finaliser) of `bits` with a salt for independent streams.
inline Expr Hash(Expr bits, std::uint32_t salt = 0) {
    Expr h = IMul(IXor(bits, Bits(salt)), Bits(0x9e3779b9u));
    h = IMul(IXor(h, IShr(h, Bits(15))), Bits(0x85ebca6bu));
    return IXor(h, IShr(h, Bits(13)));
}
/// A float in [0, 1) from an integer.
inline Expr Random01(Expr bits, std::uint32_t salt = 0) { return ToFloat(IShr(Hash(bits, salt), Bits(8))) * (1.0f / 16777216.0f); }

} // namespace macro::gfx::lib
