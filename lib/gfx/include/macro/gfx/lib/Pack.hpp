#pragma once
// gfx standard library: packing helpers as kernel-graph builders (see Math.hpp). Sources, all permissive:
//   - Octahedral normals: Cigolle, Donow, Evangelakos, Mara, Meyer, Su "A Survey of Efficient Representations for
//     Minimal Unit Vectors" (JCGT 2014) - the 8-bit-style octahedral map (encode / decode with the fold).
//   - RGBM: three.js r128 encodings chunk (MIT), maxRange a parameter (the convention mismatch is the known pitfall).
//   - int8 unpack: four bytes of a word through the xor-0x80 bias (the sign trick: our IShr is logical, so the
//     arithmetic (w << 24) >> 24 sign-extension is unusable; ToFloat(IXor(b, 0x80)) - 128 is exact, |x| <= 127).
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// Ceil via Floor (the IR has Floor): -floor(-x).
inline Expr Ceil(Expr x) { return -Floor(-x); }
/// signNotZero: -1 or 1, never 0 (JCGT 2014 octahedral survey; exactly 0 maps to 1).
inline Expr SignNotZero(Expr v) { return Select(Less(v, Expr(0.0f)), Expr(-1.0f), Expr(1.0f)); }
/// True where x < 0 (a 0/1 mask splatted, for Select).
inline Expr BelowZero(Expr x) { return 1.0f - Step(Expr(0.0f), x); }

/// A unit vector -> the octahedral map in [-1, 1]^2 (xy of the result; z < 0 folds to the centre).
inline Expr OctahedralEncode(Expr v) {
    const Expr absSum = Abs(v.x()) + Abs(v.y()) + Abs(v.z());
    const Expr p = Combine(v.x(), v.y(), 0, 0) / Max(absSum, Expr(1e-12f));
    const Expr folded = (1.0f - Abs(p.Swz(1, 0, 1, 0))) * SignNotZero(p); // (1 - |p.yx|) * signNotZero(p)
    return Select(BelowZero(v.z()), folded, p);                           // z < 0 ? folded : p
}

/// The octahedral map -> the unit vector (renormalised; the fold re-applied where z < 0).
inline Expr OctahedralDecode(Expr e) {
    Expr v = Combine(e.x(), e.y(), 1.0f - Abs(e.x()) - Abs(e.y()), 0);
    const Expr folded = (1.0f - Abs(v.Swz(1, 0, 1, 0))) * SignNotZero(v); // (1 - |v.yx|) * signNotZero(v)
    v = Select(BelowZero(v.z()), Combine(folded.x(), folded.y(), v.z(), 0), v); // z < 0: xy unfolded, z kept
    return Normalize3(v);
}

/// HDR RGB -> RGBM with `maxRange` (three.js r128): M = ceil(clamp(maxRGB / maxRange) * 255) / 255,
/// rgb = value / (M * maxRange). The w channel carries M.
inline Expr RgbmEncode(Expr hdr, float maxRange) {
    const Expr m = Ceil(Saturate(Max(hdr.x(), Max(hdr.y(), hdr.z())) / maxRange) * 255.0f) / 255.0f;
    return Combine(hdr.x(), hdr.y(), hdr.z(), 0) / Max(m * maxRange, Expr(1e-6f)) + Combine(Expr(0), Expr(0), Expr(0), m);
}
/// RGBM -> HDR (the inverse; same maxRange or the values explode - the known convention pitfall).
inline Expr RgbmDecode(Expr rgbm, float maxRange) { return Combine(rgbm.x(), rgbm.y(), rgbm.z(), 0) * (rgbm.w() * maxRange); }

/// The four int8s of a word as floats in [-128, 127], through the xor-0x80 sign trick (exact; see the header note).
inline Expr UnpackInt8(Expr word) {
    const Expr b0 = IAnd(word, Bits(0xFFu)), b1 = IAnd(IShr(word, Bits(8)), Bits(0xFFu));
    const Expr b2 = IAnd(IShr(word, Bits(16)), Bits(0xFFu)), b3 = IAnd(IShr(word, Bits(24)), Bits(0xFFu));
    return Combine(ToFloat(IXor(b0, Bits(0x80u))) - 128.0f, ToFloat(IXor(b1, Bits(0x80u))) - 128.0f,
                   ToFloat(IXor(b2, Bits(0x80u))) - 128.0f, ToFloat(IXor(b3, Bits(0x80u))) - 128.0f);
}

/// The four int8s as floats in [-1, 1) with a uniform scale s: value = byte / s (Pack.hpp's quantised form).
inline Expr UnpackInt8Normalized(Expr word, float scale = 127.0f) { return UnpackInt8(word) / scale; }

/// A half-float pair in a word -> two floats (IR-level: UnpackHalf2 from Kernel.hpp, named here for completeness).
inline Expr UnpackHalfPair(Expr word) { return UnpackHalf2(word); }

} // namespace macro::gfx::lib
