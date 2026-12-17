#pragma once
// The engine's own maths functions, written once for float and for F32x4 (four lanes), branch-free so loops over
// arrays of floats auto-vectorise too (std::sin/exp/pow/floor do not). Replaces libm in hot code.
//
//   simd::Exp(x)            float -> float
//   simd::Exp(F32x4::Load(p)).Store(out)   four at a time
//
// Accuracy (core_tests compares with <cmath> over wide ranges): relative error <= 2e-7 for Exp / Log, absolute
// <= 2e-7 for Sin / Cos with |x| < 1e4; Atan2 <= 3e-7 absolute. Denormals are treated as zero; Pow(negative, y) is
// NaN (as HLSL / Metal leave it undefined).
// Methods: Exp - x = n ln2 + r (Cody-Waite split), degree-6 polynomial, exponent from bits. Log - exponent from
// bits, mantissa folded into [sqrt(1/2), sqrt(2)), atanh series. Sin / Cos - quadrant reduction by pi/2 (Cephes'
// three-part constant), polynomials on [-pi/4, pi/4]. Atan2 - octant folding + Cephes' atanf polynomial.
#include <cstdint>
#include <limits>
#include <type_traits>

#include "macro/core/simd/F32x4.hpp"

namespace macro::simd {

template <typename T> using IntOf = std::conditional_t<std::is_same_v<T, float>, std::int32_t, I32x4>;

template <typename T> inline T Floor(T x) {
    const T t = ToFloat(TruncToInt(x));
    const T f = t - Select(t > x, T(1.0f), T(0.0f));
    return Select(Abs(x) < T(8388608.0f), f, x); // |x| >= 2^23 is already an integer (inf / NaN pass)
}

template <typename T> inline T Round(T x) { return Floor(x + T(0.5f)); }
template <typename T> inline T Fract(T x) { return x - Floor(x); }

template <typename T> inline T Exp(T x) {
    using I = IntOf<T>;
    // One overflow threshold (ln(FLT_MAX) = 88.72) for the clamp and the inf switch: the old 88.37 clamp left the
    // range (88.37, 88.72] returning exp(88.37) - a ~30 % error where the true value is still finite.
    const T c = Min(Max(x, T(-87.33f)), T(88.72f));
    const T n = Round(c * T(1.44269504089f));
    const T r = (c - n * T(0.693359375f)) + n * T(2.12194440e-4f); // c - n ln2, ln2 split in two
    const T p = T(1.0f) + r * (T(1.0f) + r * (T(0.5f) + r * (T(1.0f / 6.0f) + r * (T(1.0f / 24.0f) + r * (T(1.0f / 120.0f) + r * T(1.0f / 720.0f))))));
    const T scale = FromBits((TruncToInt(n) + I(126)) << 23); // 2^(n-1): n may be 128 and 2^128 would overflow the exponent field
    const T v = p * scale * T(2.0f);                          // (an exact extra power of two, so the accuracy holds)
    const T inf(std::numeric_limits<float>::infinity());
    return Select(x > T(88.72f), inf, Select(x < T(-87.33f), T(0.0f), Select(x != x, x, v)));
}

template <typename T> inline T Log(T x) {
    using I = IntOf<T>;
    const I i = BitsOf(x);
    I e = ((i >> 23) & I(0xff)) - I(127);
    T m = FromBits((i & I(0x007fffff)) | I(0x3f800000)); // [1, 2)
    const auto big = m > T(1.41421356f);
    m = Select(big, m * T(0.5f), m);
    e = e + Select(big, I(1), I(0));
    const T f = (m - T(1.0f)) / (m + T(1.0f)), f2 = f * f;
    const T s = f * (T(2.0f) + f2 * (T(2.0f / 3.0f) + f2 * (T(2.0f / 5.0f) + f2 * (T(2.0f / 7.0f) + f2 * T(2.0f / 9.0f)))));
    const T v = ToFloat(e) * T(0.693147181f) + s;
    const T inf(std::numeric_limits<float>::infinity()), nan(std::numeric_limits<float>::quiet_NaN());
    return Select(x > T(1.17549435e-38f), Select(x == inf, inf, v), Select(x >= T(0.0f), -inf, nan));
}

template <typename T> inline T Exp2(T x) { return Exp(x * T(0.693147181f)); }
template <typename T> inline T Log2(T x) { return Log(x) * T(1.44269504f); }
template <typename T> inline T Log10(T x) { return Log(x) * T(0.434294482f); }

template <typename T> inline T Pow(T a, T b) {
    const T v = Exp(b * Log(a));
    const T inf(std::numeric_limits<float>::infinity()), nan(std::numeric_limits<float>::quiet_NaN());
    return Select(a > T(0.0f), v, Select(a == T(0.0f), Select(b > T(0.0f), T(0.0f), Select(b == T(0.0f), T(1.0f), inf)), nan));
}

/// quadrantOffset 0 = sin, 1 = cos (cos x = sin(x + pi/2)).
template <typename T> inline T SinCos(T x, std::int32_t quadrantOffset) {
    using I = IntOf<T>;
    const T k = Round(x * T(0.636619772f));
    T r = x - k * T(1.5703125f);
    r = r - k * T(4.837512969970703e-4f);
    r = r - k * T(7.549789954891882e-8f);
    const I q = TruncToInt(k) + I(quadrantOffset);
    const T r2 = r * r;
    const T s = r + r * r2 * (T(-1.0f / 6.0f) + r2 * (T(1.0f / 120.0f) + r2 * (T(-1.0f / 5040.0f) + r2 * T(1.0f / 362880.0f))));
    const T c = T(1.0f) + r2 * (T(-0.5f) + r2 * (T(1.0f / 24.0f) + r2 * (T(-1.0f / 720.0f) + r2 * T(1.0f / 40320.0f))));
    const T v = Select((q & I(1)) == I(1), c, s);
    return Select((q & I(2)) == I(2), -v, v);
}
template <typename T> inline T Sin(T x) { return SinCos(x, 0); }
template <typename T> inline T Cos(T x) { return SinCos(x, 1); }

/// atan2(y, x) in (-pi, pi]; atan2(0, 0) = 0; infinities are not handled (GPUs leave them loose too).
template <typename T> inline T Atan2(T y, T x) {
    const T ax = Abs(x), ay = Abs(y);
    const T mn = Min(ax, ay), mx = Max(ax, ay);
    const T t = mn / Select(mx > T(0.0f), mx, T(1.0f));
    const auto fold = t > T(0.41421356f);
    const T u = Select(fold, (t - T(1.0f)) / (t + T(1.0f)), t);
    const T z = u * u;
    T r = ((((T(8.05374449538e-2f) * z - T(1.38776856032e-1f)) * z + T(1.99777106478e-1f)) * z - T(3.33329491539e-1f)) * z) * u + u;
    r = r + Select(fold, T(0.785398163f), T(0.0f));
    r = Select(ay > ax, T(1.57079633f) - r, r);
    r = Select(x < T(0.0f), T(3.14159265f) - r, r);
    return Select(y < T(0.0f), -r, r);
}

template <typename T> inline T Rsqrt(T x) { return T(1.0f) / Sqrt(x); }
template <typename T> inline T Clamp(T x, T lo, T hi) { return Min(Max(x, lo), hi); }
template <typename T> inline T Lerp(T a, T b, T t) { return a + (b - a) * t; }
/// tanh, via exp (|error| <= 4e-7); saturates beyond |x| = 9.
template <typename T> inline T Tanh(T x) {
    const T c = Clamp(x, T(-9.0f), T(9.0f));
    const T e = Exp(c * T(2.0f));
    return (e - T(1.0f)) / (e + T(1.0f));
}

} // namespace macro::simd
