// Macro mod SDK for C++ (header only, freestanding: no standard library needed in the wasm module).
//   zig c++ -target wasm32-freestanding -O2 -nostdlib -fno-exceptions -fno-rtti -Wl,--no-entry -I sdk/mods/include mod.cpp -o mod.wasm
// On top of macro_mod.h (the host calls) it gives mods the engine's everyday maths, compiled into the mod:
//   - deterministic float maths (Sqrt, Sin, Cos, Atan2, Exp, Log, Pow ...): the same bits on every machine, because
//     the mod computes them itself instead of asking each host's C library (which differ in the last bits)
//   - Vec2 / Vec3 / Vec4 / Quat / Mat4 with the engine's conventions (y up, -z forward, column vectors)
//   - Rng (PCG32), value and gradient noise with fractal sums, colour (HSV, sRGB <-> linear)
//   - Log / Time / Frame / Random / ModId wrappers
// Everything also compiles natively (the engine's tests check this header against its own maths).
#ifndef MACRO_MOD_HPP
#define MACRO_MOD_HPP

#include <stdint.h>

#if defined(__wasm__)
#include "macro_mod.h"
#endif
// Parts: a game's generated macro_mod.h may limit them (ModProfile::sdkParts / zig build -Dmod-sdk-parts=...).
// Scalar maths is always there; without a choice (or natively) every part is.
#if !defined(MACRO_MOD_PARTS)
#define MACRO_MOD_PART_VEC 1
#define MACRO_MOD_PART_NOISE 1
#define MACRO_MOD_PART_COLOR 1
#endif

namespace macro::mod {

// ---- host calls ----------------------------------------------------------------------------------------------------
#if defined(__wasm__) && defined(MACRO_MOD_CAP_CORE)
inline int32_t Length(const char* s) { int32_t n = 0; while (s[n]) { ++n; } return n; }
inline void Log(const char* text) { macro_log(text, Length(text)); }
inline void Log(const char* text, int32_t length) { macro_log(text, length); }
inline double Time() { return macro_time(); }
inline int64_t Frame() { return macro_frame(); }
inline uint32_t Random() { return macro_random(); }
inline float RandomFloat() { return float(macro_random() >> 8) * (1.0f / 16777216.0f); } ///< 0 <= x < 1
#endif

// ---- deterministic scalar maths --------------------------------------------------------------------------------------
constexpr float kPi = 3.14159265358979f;
inline float Abs(float x) { return __builtin_fabsf(x); }
inline float Sqrt(float x) { return __builtin_sqrtf(x); } ///< (IEEE: exact everywhere)
inline float Floor(float x) { return __builtin_floorf(x); }
inline float Ceil(float x) { return __builtin_ceilf(x); }
inline float Min(float a, float b) { return a < b ? a : b; }
inline float Max(float a, float b) { return a > b ? a : b; }
inline float Clamp(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float SmoothStep(float e0, float e1, float x) { const float t = Clamp((x - e0) / (e1 - e0), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
inline uint32_t Bits(float f) { return __builtin_bit_cast(uint32_t, f); }
inline float FromBits(uint32_t b) { return __builtin_bit_cast(float, b); }

namespace detail {
// Cephes single-precision kernels on |x| <= pi/4
inline float SinKernel(float x) { const float z = x * x; return ((-1.9515295891e-4f * z + 8.3321608736e-3f) * z - 1.6666654611e-1f) * z * x + x; }
inline float CosKernel(float x) { const float z = x * x; return ((2.443315711809948e-5f * z - 1.388731625493765e-3f) * z + 4.166664568298827e-2f) * z * z - 0.5f * z + 1.0f; }
/// x reduced to [-pi/4, pi/4] and its octant (Cody-Waite, three-part pi/4).
inline float Reduce(float ax, int& octant) {
    int j = int(ax * 1.27323954473516f);
    float y = float(j);
    if (j & 1) { j += 1, y += 1.0f; }
    octant = j & 7;
    return ((ax - y * 0.78515625f) - y * 2.4187564849853515625e-4f) - y * 3.77489497744594108e-8f;
}
} // namespace detail

inline float Sin(float x) {
    float sign = 1.0f;
    if (x < 0) { x = -x, sign = -1.0f; }
    int j;
    const float r = detail::Reduce(x, j);
    if (j > 3) { sign = -sign, j -= 4; }
    const float v = (j == 1 || j == 2) ? detail::CosKernel(r) : detail::SinKernel(r);
    return sign * v;
}
inline float Cos(float x) {
    x = Abs(x);
    int j;
    const float r = detail::Reduce(x, j);
    float sign = 1.0f;
    if (j > 3) { j -= 4, sign = -sign; }
    if (j > 1) { sign = -sign; }
    const float v = (j == 1 || j == 2) ? detail::SinKernel(r) : detail::CosKernel(r);
    return sign * v;
}
inline float Tan(float x) { return Sin(x) / Cos(x); }
inline float Atan(float x) {
    float sign = 1.0f;
    if (x < 0) { x = -x, sign = -1.0f; }
    float y = 0.0f;
    if (x > 2.414213562373095f) { y = kPi * 0.5f, x = -1.0f / x; }
    else if (x > 0.4142135623730950f) { y = kPi * 0.25f, x = (x - 1.0f) / (x + 1.0f); }
    const float z = x * x;
    y += (((8.05374449538e-2f * z - 1.38776856032e-1f) * z + 1.99777106478e-1f) * z - 3.33329491539e-1f) * z * x + x;
    return sign * y;
}
inline float Atan2(float y, float x) {
    if (x == 0.0f) { return y > 0 ? kPi * 0.5f : y < 0 ? -kPi * 0.5f : 0.0f; }
    const float a = Atan(y / x);
    if (x > 0) { return a; }
    return y >= 0 ? a + kPi : a - kPi;
}
inline float Asin(float x) { x = Clamp(x, -1.0f, 1.0f); return Atan2(x, Sqrt((1.0f - x) * (1.0f + x))); }
inline float Acos(float x) { x = Clamp(x, -1.0f, 1.0f); return Atan2(Sqrt((1.0f - x) * (1.0f + x)), x); }
inline float Exp(float x) {
    if (x > 88.7f) { return FromBits(0x7f800000u); }
    if (x < -87.3f) { return 0.0f; }
    const float n = Floor(x * 1.44269504088896341f + 0.5f);
    x = x - n * 0.693359375f - n * -2.12194440e-4f;
    const float z = x * x;
    const float p = ((((1.9875691500e-4f * x + 1.3981999507e-3f) * x + 8.3334519073e-3f) * x + 4.1665795894e-2f) * x + 1.6666665459e-1f) * x + 5.0000001201e-1f;
    return (p * z + x + 1.0f) * FromBits(uint32_t(int32_t(n) + 127) << 23);
}
inline float Log(float x) {
    if (!(x > 0.0f)) { return x == 0.0f ? -FromBits(0x7f800000u) : FromBits(0x7fc00000u); }
    const uint32_t b = Bits(x);
    int e = int((b >> 23) & 0xff) - 126;
    float m = FromBits((b & 0x807fffffu) | 0x3f000000u); // [0.5, 1)
    if (m < 0.707106781186547524f) { e -= 1, m = m + m - 1.0f; } else { m = m - 1.0f; }
    const float z = m * m;
    float y = ((((((((7.0376836292e-2f * m - 1.1514610310e-1f) * m + 1.1676998740e-1f) * m - 1.2420140846e-1f) * m + 1.4249322787e-1f) * m - 1.6668057665e-1f) * m + 2.0000714765e-1f) * m - 2.4999993993e-1f) * m + 3.3333331174e-1f) * m * z;
    y += -2.12194440e-4f * float(e);
    y += -0.5f * z;
    return m + y + 0.693359375f * float(e);
}
inline float Pow(float x, float y) {
    if (y == 0.0f) { return 1.0f; }
    if (x == 0.0f) { return 0.0f; }
    if (x < 0.0f) { const float r = Exp(y * Log(-x)); const int yi = int(y); return float(yi) == y ? ((yi & 1) ? -r : r) : FromBits(0x7fc00000u); }
    return Exp(y * Log(x));
}

#if defined(MACRO_MOD_PART_VEC)
// ---- vectors ---------------------------------------------------------------------------------------------------------
struct Vec2 {
    float x = 0, y = 0;
    Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
    float Dot(Vec2 o) const { return x * o.x + y * o.y; }
    float Length() const { return Sqrt(x * x + y * y); }
    Vec2 Normalized() const { const float l = Length(); return l > 1e-8f ? Vec2{x / l, y / l} : Vec2{}; }
};
struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    float Length() const { return Sqrt(x * x + y * y + z * z); }
    Vec3 Normalized() const { const float l = Length(); return l > 1e-8f ? Vec3{x / l, y / l, z / l} : Vec3{}; }
};
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline Vec3 Lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
struct Vec4 { float x = 0, y = 0, z = 0, w = 0; };

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
    static Quat AxisAngle(Vec3 axis, float radians) { const Vec3 a = axis.Normalized() * Sin(radians * 0.5f); return {a.x, a.y, a.z, Cos(radians * 0.5f)}; }
    /// Yaw (around +y), then pitch (around +x), then roll (around -z), as the engine's Quat::Euler.
    static Quat Euler(float yaw, float pitch, float roll = 0.0f) { return AxisAngle({0, 1, 0}, yaw) * AxisAngle({1, 0, 0}, pitch) * AxisAngle({0, 0, -1}, roll); }
    Quat operator*(Quat o) const {
        return {w * o.x + x * o.w + y * o.z - z * o.y, w * o.y - x * o.z + y * o.w + z * o.x, w * o.z + x * o.y - y * o.x + z * o.w, w * o.w - x * o.x - y * o.y - z * o.z};
    }
    Quat Conjugate() const { return {-x, -y, -z, w}; }
    Quat Normalized() const { const float l = Sqrt(x * x + y * y + z * z + w * w); return l > 1e-12f ? Quat{x / l, y / l, z / l, w / l} : Quat{}; }
    Vec3 Rotate(Vec3 v) const { const Vec3 u{x, y, z}; const Vec3 t = Cross(u, v) * 2.0f; return v + t * w + Cross(u, t); }
};
inline Quat Slerp(Quat a, Quat b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}, d = -d; }
    if (d > 0.9995f) { return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t}.Normalized(); }
    const float theta = Acos(d), s = Sin(theta);
    const float wa = Sin((1 - t) * theta) / s, wb = Sin(t * theta) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

/// Column-major 4x4 (m[column][row]), column vectors: p' = M p.
struct Mat4 {
    float m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    static Mat4 Trs(Vec3 t, Quat r, Vec3 s) {
        Mat4 o;
        const Vec3 cx = r.Rotate({s.x, 0, 0}), cy = r.Rotate({0, s.y, 0}), cz = r.Rotate({0, 0, s.z});
        o.m[0][0] = cx.x, o.m[0][1] = cx.y, o.m[0][2] = cx.z;
        o.m[1][0] = cy.x, o.m[1][1] = cy.y, o.m[1][2] = cy.z;
        o.m[2][0] = cz.x, o.m[2][1] = cz.y, o.m[2][2] = cz.z;
        o.m[3][0] = t.x, o.m[3][1] = t.y, o.m[3][2] = t.z;
        return o;
    }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c) { for (int row = 0; row < 4; ++row) { float s = 0; for (int k = 0; k < 4; ++k) { s += m[k][row] * b.m[c][k]; } r.m[c][row] = s; } }
        return r;
    }
    Vec3 TransformPoint(Vec3 p) const { return {m[0][0] * p.x + m[1][0] * p.y + m[2][0] * p.z + m[3][0], m[0][1] * p.x + m[1][1] * p.y + m[2][1] * p.z + m[3][1], m[0][2] * p.x + m[1][2] * p.y + m[2][2] * p.z + m[3][2]}; }
};

#endif // MACRO_MOD_PART_VEC

#if defined(MACRO_MOD_PART_NOISE)
// ---- random, noise, colour -------------------------------------------------------------------------------------------
struct Rng { // PCG32
    uint64_t state = 0x853c49e6748fea9bull, inc = 0xda3e39cb94b95bdbull;
    constexpr explicit Rng(uint64_t seed = 1, uint64_t stream = 1) : state(0), inc((stream << 1u) | 1u) { Next(); state += seed; Next(); } ///< (constexpr: a global Rng needs no start-up code)
    constexpr uint32_t Next() {
        const uint64_t old = state;
        state = old * 6364136223846793005ull + inc;
        const uint32_t xorshifted = uint32_t(((old >> 18u) ^ old) >> 27u), rot = uint32_t(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31));
    }
    float Float() { return float(Next() >> 8) * (1.0f / 16777216.0f); }
    float Range(float lo, float hi) { return lo + (hi - lo) * Float(); }
};

inline uint32_t Hash(int32_t x, int32_t y, int32_t z = 0, uint32_t seed = 0) {
    uint32_t h = seed ^ 0x9E3779B9u;
    h ^= uint32_t(x) * 0x85EBCA6Bu, h = (h << 13) | (h >> 19), h *= 5, h += 0xE6546B64u;
    h ^= uint32_t(y) * 0xC2B2AE35u, h = (h << 13) | (h >> 19), h *= 5, h += 0xE6546B64u;
    h ^= uint32_t(z) * 0x27D4EB2Fu;
    h ^= h >> 16, h *= 0x85EBCA6Bu, h ^= h >> 13, h *= 0xC2B2AE35u, h ^= h >> 16;
    return h;
}
/// Gradient (Perlin-style) noise in 2D, about -1..1, smooth.
inline float Noise(float x, float y, uint32_t seed = 0) {
    const float fx = Floor(x), fy = Floor(y);
    const int32_t ix = int32_t(fx), iy = int32_t(fy);
    const float tx = x - fx, ty = y - fy;
    auto grad = [&](int32_t gx, int32_t gy, float dx, float dy) {
        const uint32_t h = Hash(gx, gy, 0, seed) & 7u;
        const float u = h < 4 ? dx : dy, v = h < 4 ? dy : dx;
        return ((h & 1) ? -u : u) + ((h & 2) ? -2.0f * v : 2.0f * v);
    };
    auto fade = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
    const float n00 = grad(ix, iy, tx, ty), n10 = grad(ix + 1, iy, tx - 1, ty), n01 = grad(ix, iy + 1, tx, ty - 1), n11 = grad(ix + 1, iy + 1, tx - 1, ty - 1);
    const float u = fade(tx), v = fade(ty);
    return Lerp(Lerp(n00, n10, u), Lerp(n01, n11, u), v) * 0.5f;
}
/// Fractal sum of `octaves` noise layers (each double the frequency, `gain` the amplitude).
inline float Fbm(float x, float y, int octaves = 5, float gain = 0.5f, uint32_t seed = 0) {
    float sum = 0, amp = 1, norm = 0;
    for (int o = 0; o < octaves; ++o) { sum += Noise(x, y, seed + uint32_t(o)) * amp, norm += amp, amp *= gain, x *= 2.0f, y *= 2.0f; }
    return sum / norm;
}

#endif // MACRO_MOD_PART_NOISE

#if defined(MACRO_MOD_PART_COLOR)
struct Color { float r = 1, g = 1, b = 1, a = 1; };
inline float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : Pow((c + 0.055f) / 1.055f, 2.4f); }
inline float LinearToSrgb(float l) { l = Clamp(l, 0.0f, 1.0f); return l <= 0.0031308f ? l * 12.92f : 1.055f * Pow(l, 1.0f / 2.4f) - 0.055f; }
/// h, s, v in 0..1.
inline Color FromHsv(float h, float s, float v, float a = 1.0f) {
    h = (h - Floor(h)) * 6.0f;
    const int i = int(h);
    const float f = h - float(i), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    switch (i) { case 0: return {v, t, p, a}; case 1: return {q, v, p, a}; case 2: return {p, v, t, a}; case 3: return {p, q, v, a}; case 4: return {t, p, v, a}; default: return {v, p, q, a}; }
}

#endif // MACRO_MOD_PART_COLOR

} // namespace macro::mod

#endif
