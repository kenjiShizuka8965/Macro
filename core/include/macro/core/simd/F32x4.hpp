#pragma once
// Four floats / four int32s in one register, on every platform the engine builds for:
//   x86 SSE2 (the x86-64 baseline; MSVC-safe intrinsics), ARM NEON (Apple silicon, Quest, phones),
//   WebAssembly SIMD128 (browsers; built with -msimd128), and a plain-array fallback.
// Wider units (AVX2 8-wide, AVX-512) come from compiling loops over these types - or plain scalar loops - a second
// time with MACRO_SIMD_TARGET_AVX2 and choosing at run time (core/Cpu.hpp).
//
// Comparisons give a Mask4 (all bits set per true lane); Select(mask, a, b) picks per lane. VecMath.hpp builds
// exp/log/sin/... once for both float and F32x4 on top of these operations.
#include <cstdint>
#include <cmath>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define MACRO_F32X4_SSE 1
#include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(_M_ARM64)
#define MACRO_F32X4_NEON 1
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#define MACRO_F32X4_WASM 1
#include <wasm_simd128.h>
#else
#define MACRO_F32X4_SCALAR 1
#endif

namespace macro::simd {

#if MACRO_F32X4_SSE
using NativeF = __m128;
using NativeI = __m128i;
#elif MACRO_F32X4_NEON
using NativeF = float32x4_t;
using NativeI = int32x4_t;
#elif MACRO_F32X4_WASM
using NativeF = v128_t;
using NativeI = v128_t;
#else
struct NativeF { float v[4]; };
struct NativeI { std::int32_t v[4]; };
#endif

struct I32x4;
struct Mask4;

struct F32x4 {
    NativeF v;
    F32x4() = default;
    constexpr F32x4(NativeF n) : v(n) {}
    F32x4(float x); // broadcast (implicit, so `a * 2.0f` works)
    F32x4(float a, float b, float c, float d); // lanes 0..3
    static F32x4 Load(const float* p);  ///< 4 floats, any alignment
    void Store(float* p) const;
    static F32x4 Set(float a, float b, float c, float d);
    float operator[](int lane) const {
        float t[4];
        Store(t);
        return t[lane];
    }
};

struct I32x4 {
    NativeI v;
    I32x4() = default;
    constexpr I32x4(NativeI n) : v(n) {}
    I32x4(std::int32_t x);
    std::int32_t operator[](int lane) const;
};

struct Mask4 { // lanes of all-ones / all-zeros
    NativeI v;
    constexpr Mask4(NativeI n) : v(n) {}
    bool Any() const;
    bool All() const;
};

// ---------------------------------------------------------------------------------------------------------- SSE2
#if MACRO_F32X4_SSE
inline F32x4::F32x4(float x) : v(_mm_set1_ps(x)) {}
inline F32x4::F32x4(float a, float b, float c, float d) : v(_mm_setr_ps(a, b, c, d)) {}
inline F32x4 F32x4::Load(const float* p) { return _mm_loadu_ps(p); }
inline void F32x4::Store(float* p) const { _mm_storeu_ps(p, v); }
inline F32x4 F32x4::Set(float a, float b, float c, float d) { return _mm_setr_ps(a, b, c, d); }
inline I32x4::I32x4(std::int32_t x) : v(_mm_set1_epi32(x)) {}
inline std::int32_t I32x4::operator[](int lane) const {
    alignas(16) std::int32_t t[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(t), v);
    return t[lane];
}
inline bool Mask4::Any() const { return _mm_movemask_ps(_mm_castsi128_ps(v)) != 0; }
inline bool Mask4::All() const { return _mm_movemask_ps(_mm_castsi128_ps(v)) == 15; }
inline F32x4 operator+(F32x4 a, F32x4 b) { return _mm_add_ps(a.v, b.v); }
inline F32x4 operator-(F32x4 a, F32x4 b) { return _mm_sub_ps(a.v, b.v); }
inline F32x4 operator*(F32x4 a, F32x4 b) { return _mm_mul_ps(a.v, b.v); }
inline F32x4 operator/(F32x4 a, F32x4 b) { return _mm_div_ps(a.v, b.v); }
inline F32x4 operator-(F32x4 a) { return _mm_xor_ps(a.v, _mm_set1_ps(-0.0f)); }
inline Mask4 operator<(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmplt_ps(a.v, b.v)); }
inline Mask4 operator<=(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmple_ps(a.v, b.v)); }
inline Mask4 operator>(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmpgt_ps(a.v, b.v)); }
inline Mask4 operator>=(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmpge_ps(a.v, b.v)); }
inline Mask4 operator==(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmpeq_ps(a.v, b.v)); }
inline Mask4 operator!=(F32x4 a, F32x4 b) { return _mm_castps_si128(_mm_cmpneq_ps(a.v, b.v)); }
inline Mask4 operator&(Mask4 a, Mask4 b) { return _mm_and_si128(a.v, b.v); }
inline Mask4 operator|(Mask4 a, Mask4 b) { return _mm_or_si128(a.v, b.v); }
inline Mask4 operator!(Mask4 a) { return _mm_xor_si128(a.v, _mm_set1_epi32(-1)); }
inline F32x4 Select(Mask4 m, F32x4 a, F32x4 b) {
    const __m128 mf = _mm_castsi128_ps(m.v);
    return _mm_or_ps(_mm_and_ps(mf, a.v), _mm_andnot_ps(mf, b.v));
}
inline I32x4 Select(Mask4 m, I32x4 a, I32x4 b) { return _mm_or_si128(_mm_and_si128(m.v, a.v), _mm_andnot_si128(m.v, b.v)); }
inline F32x4 Min(F32x4 a, F32x4 b) { return _mm_min_ps(a.v, b.v); }
inline F32x4 Max(F32x4 a, F32x4 b) { return _mm_max_ps(a.v, b.v); }
inline F32x4 Sqrt(F32x4 a) { return _mm_sqrt_ps(a.v); }
inline F32x4 Abs(F32x4 a) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), a.v); }
inline I32x4 operator+(I32x4 a, I32x4 b) { return _mm_add_epi32(a.v, b.v); }
inline I32x4 operator-(I32x4 a, I32x4 b) { return _mm_sub_epi32(a.v, b.v); }
inline I32x4 operator&(I32x4 a, I32x4 b) { return _mm_and_si128(a.v, b.v); }
inline I32x4 operator|(I32x4 a, I32x4 b) { return _mm_or_si128(a.v, b.v); }
inline I32x4 operator<<(I32x4 a, int n) { return _mm_slli_epi32(a.v, n); }
inline I32x4 operator>>(I32x4 a, int n) { return _mm_srai_epi32(a.v, n); } // arithmetic
inline Mask4 operator==(I32x4 a, I32x4 b) { return _mm_cmpeq_epi32(a.v, b.v); }
inline Mask4 operator<(I32x4 a, I32x4 b) { return _mm_cmplt_epi32(a.v, b.v); }
inline I32x4 TruncToInt(F32x4 a) { return _mm_cvttps_epi32(a.v); }
inline F32x4 ToFloat(I32x4 a) { return _mm_cvtepi32_ps(a.v); }
inline I32x4 BitsOf(F32x4 a) { return _mm_castps_si128(a.v); }
inline F32x4 FromBits(I32x4 a) { return _mm_castsi128_ps(a.v); }
inline float SumLanes(F32x4 a) {
    __m128 s = _mm_add_ps(a.v, _mm_movehl_ps(a.v, a.v));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}
// ---------------------------------------------------------------------------------------------------------- NEON
#elif MACRO_F32X4_NEON
inline F32x4::F32x4(float x) : v(vdupq_n_f32(x)) {}
inline F32x4::F32x4(float a, float b, float c, float d) { const float l[4] = {a, b, c, d}; v = vld1q_f32(l); }
inline F32x4 F32x4::Load(const float* p) { return vld1q_f32(p); }
inline void F32x4::Store(float* p) const { vst1q_f32(p, v); }
inline F32x4 F32x4::Set(float a, float b, float c, float d) {
    const float t[4] = {a, b, c, d};
    return vld1q_f32(t);
}
inline I32x4::I32x4(std::int32_t x) : v(vdupq_n_s32(x)) {}
inline std::int32_t I32x4::operator[](int lane) const {
    std::int32_t t[4];
    vst1q_s32(t, v);
    return t[lane];
}
inline bool Mask4::Any() const { return vmaxvq_u32(vreinterpretq_u32_s32(v)) != 0; }
inline bool Mask4::All() const { return vminvq_u32(vreinterpretq_u32_s32(v)) != 0; }
inline F32x4 operator+(F32x4 a, F32x4 b) { return vaddq_f32(a.v, b.v); }
inline F32x4 operator-(F32x4 a, F32x4 b) { return vsubq_f32(a.v, b.v); }
inline F32x4 operator*(F32x4 a, F32x4 b) { return vmulq_f32(a.v, b.v); }
inline F32x4 operator/(F32x4 a, F32x4 b) { return vdivq_f32(a.v, b.v); }
inline F32x4 operator-(F32x4 a) { return vnegq_f32(a.v); }
inline Mask4 operator<(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vcltq_f32(a.v, b.v)); }
inline Mask4 operator<=(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vcleq_f32(a.v, b.v)); }
inline Mask4 operator>(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vcgtq_f32(a.v, b.v)); }
inline Mask4 operator>=(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vcgeq_f32(a.v, b.v)); }
inline Mask4 operator==(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vceqq_f32(a.v, b.v)); }
inline Mask4 operator!=(F32x4 a, F32x4 b) { return vreinterpretq_s32_u32(vmvnq_u32(vceqq_f32(a.v, b.v))); }
inline Mask4 operator&(Mask4 a, Mask4 b) { return vandq_s32(a.v, b.v); }
inline Mask4 operator|(Mask4 a, Mask4 b) { return vorrq_s32(a.v, b.v); }
inline Mask4 operator!(Mask4 a) { return vmvnq_s32(a.v); }
inline F32x4 Select(Mask4 m, F32x4 a, F32x4 b) { return vbslq_f32(vreinterpretq_u32_s32(m.v), a.v, b.v); }
inline I32x4 Select(Mask4 m, I32x4 a, I32x4 b) { return vbslq_s32(vreinterpretq_u32_s32(m.v), a.v, b.v); }
inline F32x4 Min(F32x4 a, F32x4 b) { return vminq_f32(a.v, b.v); }
inline F32x4 Max(F32x4 a, F32x4 b) { return vmaxq_f32(a.v, b.v); }
inline F32x4 Sqrt(F32x4 a) { return vsqrtq_f32(a.v); }
inline F32x4 Abs(F32x4 a) { return vabsq_f32(a.v); }
inline I32x4 operator+(I32x4 a, I32x4 b) { return vaddq_s32(a.v, b.v); }
inline I32x4 operator-(I32x4 a, I32x4 b) { return vsubq_s32(a.v, b.v); }
inline I32x4 operator&(I32x4 a, I32x4 b) { return vandq_s32(a.v, b.v); }
inline I32x4 operator|(I32x4 a, I32x4 b) { return vorrq_s32(a.v, b.v); }
inline I32x4 operator<<(I32x4 a, int n) { return vshlq_s32(a.v, vdupq_n_s32(n)); }
inline I32x4 operator>>(I32x4 a, int n) { return vshlq_s32(a.v, vdupq_n_s32(-n)); }
inline Mask4 operator==(I32x4 a, I32x4 b) { return vreinterpretq_s32_u32(vceqq_s32(a.v, b.v)); }
inline Mask4 operator<(I32x4 a, I32x4 b) { return vreinterpretq_s32_u32(vcltq_s32(a.v, b.v)); }
inline I32x4 TruncToInt(F32x4 a) { return vcvtq_s32_f32(a.v); }
inline F32x4 ToFloat(I32x4 a) { return vcvtq_f32_s32(a.v); }
inline I32x4 BitsOf(F32x4 a) { return vreinterpretq_s32_f32(a.v); }
inline F32x4 FromBits(I32x4 a) { return vreinterpretq_f32_s32(a.v); }
inline float SumLanes(F32x4 a) { return vaddvq_f32(a.v); }
// ---------------------------------------------------------------------------------------------------------- WASM
#elif MACRO_F32X4_WASM
inline F32x4::F32x4(float x) : v(wasm_f32x4_splat(x)) {}
inline F32x4::F32x4(float a, float b, float c, float d) : v(wasm_f32x4_make(a, b, c, d)) {}
inline F32x4 F32x4::Load(const float* p) { return wasm_v128_load(p); }
inline void F32x4::Store(float* p) const { wasm_v128_store(p, v); }
inline F32x4 F32x4::Set(float a, float b, float c, float d) { return wasm_f32x4_make(a, b, c, d); }
inline I32x4::I32x4(std::int32_t x) : v(wasm_i32x4_splat(x)) {}
inline std::int32_t I32x4::operator[](int lane) const {
    std::int32_t t[4];
    wasm_v128_store(t, v);
    return t[lane];
}
inline bool Mask4::Any() const { return wasm_v128_any_true(v); }
inline bool Mask4::All() const { return wasm_i32x4_all_true(v); }
inline F32x4 operator+(F32x4 a, F32x4 b) { return wasm_f32x4_add(a.v, b.v); }
inline F32x4 operator-(F32x4 a, F32x4 b) { return wasm_f32x4_sub(a.v, b.v); }
inline F32x4 operator*(F32x4 a, F32x4 b) { return wasm_f32x4_mul(a.v, b.v); }
inline F32x4 operator/(F32x4 a, F32x4 b) { return wasm_f32x4_div(a.v, b.v); }
inline F32x4 operator-(F32x4 a) { return wasm_f32x4_neg(a.v); }
inline Mask4 operator<(F32x4 a, F32x4 b) { return wasm_f32x4_lt(a.v, b.v); }
inline Mask4 operator<=(F32x4 a, F32x4 b) { return wasm_f32x4_le(a.v, b.v); }
inline Mask4 operator>(F32x4 a, F32x4 b) { return wasm_f32x4_gt(a.v, b.v); }
inline Mask4 operator>=(F32x4 a, F32x4 b) { return wasm_f32x4_ge(a.v, b.v); }
inline Mask4 operator==(F32x4 a, F32x4 b) { return wasm_f32x4_eq(a.v, b.v); }
inline Mask4 operator!=(F32x4 a, F32x4 b) { return wasm_f32x4_ne(a.v, b.v); }
inline Mask4 operator&(Mask4 a, Mask4 b) { return wasm_v128_and(a.v, b.v); }
inline Mask4 operator|(Mask4 a, Mask4 b) { return wasm_v128_or(a.v, b.v); }
inline Mask4 operator!(Mask4 a) { return wasm_v128_not(a.v); }
inline F32x4 Select(Mask4 m, F32x4 a, F32x4 b) { return wasm_v128_bitselect(a.v, b.v, m.v); }
inline I32x4 Select(Mask4 m, I32x4 a, I32x4 b) { return wasm_v128_bitselect(a.v, b.v, m.v); }
inline F32x4 Min(F32x4 a, F32x4 b) { return wasm_f32x4_pmin(a.v, b.v); }
inline F32x4 Max(F32x4 a, F32x4 b) { return wasm_f32x4_pmax(a.v, b.v); }
inline F32x4 Sqrt(F32x4 a) { return wasm_f32x4_sqrt(a.v); }
inline F32x4 Abs(F32x4 a) { return wasm_f32x4_abs(a.v); }
inline I32x4 operator+(I32x4 a, I32x4 b) { return wasm_i32x4_add(a.v, b.v); }
inline I32x4 operator-(I32x4 a, I32x4 b) { return wasm_i32x4_sub(a.v, b.v); }
inline I32x4 operator&(I32x4 a, I32x4 b) { return wasm_v128_and(a.v, b.v); }
inline I32x4 operator|(I32x4 a, I32x4 b) { return wasm_v128_or(a.v, b.v); }
inline I32x4 operator<<(I32x4 a, int n) { return wasm_i32x4_shl(a.v, std::uint32_t(n)); }
inline I32x4 operator>>(I32x4 a, int n) { return wasm_i32x4_shr(a.v, std::uint32_t(n)); }
inline Mask4 operator==(I32x4 a, I32x4 b) { return wasm_i32x4_eq(a.v, b.v); }
inline Mask4 operator<(I32x4 a, I32x4 b) { return wasm_i32x4_lt(a.v, b.v); }
inline I32x4 TruncToInt(F32x4 a) { return wasm_i32x4_trunc_sat_f32x4(a.v); }
inline F32x4 ToFloat(I32x4 a) { return wasm_f32x4_convert_i32x4(a.v); }
inline I32x4 BitsOf(F32x4 a) { return a.v; }
inline F32x4 FromBits(I32x4 a) { return a.v; }
inline float SumLanes(F32x4 a) { return a[0] + a[1] + a[2] + a[3]; }
// ---------------------------------------------------------------------------------------------------------- scalar
#else
#define MACRO_F4_LOOP(expr) for (int i = 0; i < 4; ++i) { expr; }
inline F32x4::F32x4(float x) { MACRO_F4_LOOP(v.v[i] = x) }
inline F32x4::F32x4(float a, float b, float c, float d) { v.v[0] = a, v.v[1] = b, v.v[2] = c, v.v[3] = d; }
inline F32x4 F32x4::Load(const float* p) { F32x4 r; std::memcpy(r.v.v, p, 16); return r; }
inline void F32x4::Store(float* p) const { std::memcpy(p, v.v, 16); }
inline F32x4 F32x4::Set(float a, float b, float c, float d) { F32x4 r; r.v = {{a, b, c, d}}; return r; }
inline I32x4::I32x4(std::int32_t x) { MACRO_F4_LOOP(v.v[i] = x) }
inline std::int32_t I32x4::operator[](int lane) const { return v.v[lane]; }
inline bool Mask4::Any() const { return v.v[0] | v.v[1] | v.v[2] | v.v[3]; }
inline bool Mask4::All() const { return v.v[0] && v.v[1] && v.v[2] && v.v[3]; }
#define MACRO_F4_BIN(op) inline F32x4 operator op(F32x4 a, F32x4 b) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] op b.v.v[i]) return r; }
MACRO_F4_BIN(+) MACRO_F4_BIN(-) MACRO_F4_BIN(*) MACRO_F4_BIN(/)
#define MACRO_F4_CMP(op) inline Mask4 operator op(F32x4 a, F32x4 b) { NativeI r; MACRO_F4_LOOP(r.v[i] = a.v.v[i] op b.v.v[i] ? -1 : 0) return r; }
MACRO_F4_CMP(<) MACRO_F4_CMP(<=) MACRO_F4_CMP(>) MACRO_F4_CMP(>=) MACRO_F4_CMP(==) MACRO_F4_CMP(!=)
inline F32x4 operator-(F32x4 a) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = -a.v.v[i]) return r; }
inline Mask4 operator&(Mask4 a, Mask4 b) { NativeI r; MACRO_F4_LOOP(r.v[i] = a.v.v[i] & b.v.v[i]) return r; }
inline Mask4 operator|(Mask4 a, Mask4 b) { NativeI r; MACRO_F4_LOOP(r.v[i] = a.v.v[i] | b.v.v[i]) return r; }
inline Mask4 operator!(Mask4 a) { NativeI r; MACRO_F4_LOOP(r.v[i] = ~a.v.v[i]) return r; }
inline F32x4 Select(Mask4 m, F32x4 a, F32x4 b) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = m.v.v[i] ? a.v.v[i] : b.v.v[i]) return r; }
inline I32x4 Select(Mask4 m, I32x4 a, I32x4 b) { I32x4 r; MACRO_F4_LOOP(r.v.v[i] = m.v.v[i] ? a.v.v[i] : b.v.v[i]) return r; }
inline F32x4 Min(F32x4 a, F32x4 b) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] < b.v.v[i] ? a.v.v[i] : b.v.v[i]) return r; }
inline F32x4 Max(F32x4 a, F32x4 b) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] > b.v.v[i] ? a.v.v[i] : b.v.v[i]) return r; }
inline F32x4 Sqrt(F32x4 a) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = std::sqrt(a.v.v[i])) return r; }
inline F32x4 Abs(F32x4 a) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] < 0 ? -a.v.v[i] : a.v.v[i]) return r; }
#define MACRO_I4_BIN(op) inline I32x4 operator op(I32x4 a, I32x4 b) { I32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] op b.v.v[i]) return r; }
MACRO_I4_BIN(+) MACRO_I4_BIN(-) MACRO_I4_BIN(&) MACRO_I4_BIN(|)
inline I32x4 operator<<(I32x4 a, int n) { I32x4 r; MACRO_F4_LOOP(r.v.v[i] = std::int32_t(std::uint32_t(a.v.v[i]) << n)) return r; }
inline I32x4 operator>>(I32x4 a, int n) { I32x4 r; MACRO_F4_LOOP(r.v.v[i] = a.v.v[i] >> n) return r; }
inline Mask4 operator==(I32x4 a, I32x4 b) { NativeI r; MACRO_F4_LOOP(r.v[i] = a.v.v[i] == b.v.v[i] ? -1 : 0) return r; }
inline Mask4 operator<(I32x4 a, I32x4 b) { NativeI r; MACRO_F4_LOOP(r.v[i] = a.v.v[i] < b.v.v[i] ? -1 : 0) return r; }
inline I32x4 TruncToInt(F32x4 a) { I32x4 r; MACRO_F4_LOOP(r.v.v[i] = std::int32_t(a.v.v[i])) return r; }
inline F32x4 ToFloat(I32x4 a) { F32x4 r; MACRO_F4_LOOP(r.v.v[i] = float(a.v.v[i])) return r; }
inline I32x4 BitsOf(F32x4 a) { I32x4 r; std::memcpy(r.v.v, a.v.v, 16); return r; }
inline F32x4 FromBits(I32x4 a) { F32x4 r; std::memcpy(r.v.v, a.v.v, 16); return r; }
inline float SumLanes(F32x4 a) { return a.v.v[0] + a.v.v[1] + a.v.v[2] + a.v.v[3]; }
#undef MACRO_F4_BIN
#undef MACRO_F4_CMP
#undef MACRO_I4_BIN
#endif

inline F32x4& operator+=(F32x4& a, F32x4 b) { return a = a + b; }
inline F32x4& operator-=(F32x4& a, F32x4 b) { return a = a - b; }
inline F32x4& operator*=(F32x4& a, F32x4 b) { return a = a * b; }
/// a * b + c (one rounding where the CPU has FMA and the compiler may contract; two otherwise).
inline F32x4 MulAdd(F32x4 a, F32x4 b, F32x4 c) { return a * b + c; }

// Scalar twins, so VecMath's templates read the same for float and F32x4.
inline float Select(bool m, float a, float b) { return m ? a : b; }
inline std::int32_t Select(bool m, std::int32_t a, std::int32_t b) { return m ? a : b; }
inline float Min(float a, float b) { return a < b ? a : b; }
inline float Max(float a, float b) { return a > b ? a : b; }
inline float Abs(float a) { return a < 0 ? -a : a; }
inline float Sqrt(float a) { return std::sqrt(a); } // one instruction (no errno: -fno-math-errno)
inline std::int32_t TruncToInt(float a) { return static_cast<std::int32_t>(a); }
inline float ToFloat(std::int32_t a) { return static_cast<float>(a); }
inline std::int32_t BitsOf(float a) { std::int32_t i; std::memcpy(&i, &a, 4); return i; }
inline float FromBits(std::int32_t i) { float f; std::memcpy(&f, &i, 4); return f; }
inline float MulAdd(float a, float b, float c) { return a * b + c; }

} // namespace macro::simd
