// Bulk conversions + int8 dot products per instruction set (simd/Convert.hpp).
#include "macro/core/simd/Convert.hpp"

#include <bit>
#include <cstring>
#include <string>

#include "macro/core/Cpu.hpp"
#include "macro/core/Simd.hpp"

#if MACRO_SIMD_X86
#include <immintrin.h>
#endif
#if defined(__aarch64__) && !defined(_MSC_VER)
#include <arm_neon.h>
#define MACRO_NEON_FP16_CONVERT 1
#if defined(__clang__)
#define MACRO_TARGET_DOTPROD __attribute__((target("dotprod")))
#else
#define MACRO_TARGET_DOTPROD __attribute__((target("+dotprod")))
#endif
#endif

namespace macro {

namespace {

std::uint16_t HalfOf(float f) { // round to nearest even (the reference every path matches)
    const std::uint32_t x = std::bit_cast<std::uint32_t>(f);
    const std::uint32_t sign = (x >> 16) & 0x8000u, a = x & 0x7FFFFFFFu;
    if (a > 0x7F800000u) { return std::uint16_t(sign | 0x7E00u); }   // NaN
    if (a >= 0x477FF000u) { return std::uint16_t(sign | 0x7C00u); }  // rounds to >= 65520: inf
    if (a >= 0x38800000u) {                                          // normal
        const std::uint32_t r = a + 0xFFFu + ((a >> 13) & 1u);
        return std::uint16_t(sign | ((r - 0x38000000u) >> 13));
    }
    // subnormal: a * 2^24 rounded to nearest even (exact: a < 2^-14)
    const float q = std::bit_cast<float>(a) * 16777216.0f;
    std::uint32_t i = std::uint32_t(q);
    const float d = q - float(i);
    if (d > 0.5f || (d == 0.5f && (i & 1u))) { ++i; }
    return std::uint16_t(sign | i);
}
float FloatOfHalf(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0) { return std::bit_cast<float>(sign | std::bit_cast<std::uint32_t>(float(m) * 5.9604644775390625e-08f)); } // m * 2^-24
    if (e == 31) { return std::bit_cast<float>(sign | 0x7F800000u | (m << 13)); }
    return std::bit_cast<float>(sign | ((e + 112u) << 23) | (m << 13));
}
MACRO_FORCE_INLINE void Bf16Body(const float* in, std::uint16_t* out, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t u = std::bit_cast<std::uint32_t>(in[i]);
        const bool nan = (u & 0x7FFFFFFFu) > 0x7F800000u;
        out[i] = std::uint16_t(nan ? ((u >> 16) | 0x40u) : ((u + 0x7FFFu + ((u >> 16) & 1u)) >> 16));
    }
}
MACRO_FORCE_INLINE std::int32_t DotBody(const std::int8_t* a, const std::int8_t* b, std::size_t n) {
    std::int32_t s = 0;
    for (std::size_t i = 0; i < n; ++i) { s += std::int32_t(a[i]) * std::int32_t(b[i]); }
    return s;
}

void F32ToF16Base(const float* in, std::uint16_t* out, std::size_t n) {
    std::size_t i = 0;
#if MACRO_NEON_FP16_CONVERT
    for (; i + 4 <= n; i += 4) { vst1_u16(out + i, vreinterpret_u16_f16(vcvt_f16_f32(vld1q_f32(in + i)))); } // FCVTN: RNE
#endif
    for (; i < n; ++i) { out[i] = HalfOf(in[i]); }
}
void F16ToF32Base(const std::uint16_t* in, float* out, std::size_t n) {
    std::size_t i = 0;
#if MACRO_NEON_FP16_CONVERT
    for (; i + 4 <= n; i += 4) { vst1q_f32(out + i, vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(in + i)))); }
#endif
    for (; i < n; ++i) { out[i] = FloatOfHalf(in[i]); }
}
void Bf16Base(const float* in, std::uint16_t* out, std::size_t n) { Bf16Body(in, out, n); }
std::int32_t DotBase(const std::int8_t* a, const std::int8_t* b, std::size_t n) { return DotBody(a, b, n); }
#if MACRO_SIMD_X86
MACRO_SIMD_TARGET_AVX2 void F32ToF16F16c(const float* in, std::uint16_t* out, std::size_t n) {
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) { _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm256_cvtps_ph(_mm256_loadu_ps(in + i), _MM_FROUND_TO_NEAREST_INT)); }
    for (; i < n; ++i) { out[i] = HalfOf(in[i]); }
}
MACRO_SIMD_TARGET_AVX2 void F16ToF32F16c(const std::uint16_t* in, float* out, std::size_t n) {
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) { _mm256_storeu_ps(out + i, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i)))); }
    for (; i < n; ++i) { out[i] = FloatOfHalf(in[i]); }
}
MACRO_SIMD_TARGET_AVX2 void Bf16Avx2(const float* in, std::uint16_t* out, std::size_t n) { Bf16Body(in, out, n); }
MACRO_SIMD_TARGET_AVX2 std::int32_t DotAvx2(const std::int8_t* a, const std::int8_t* b, std::size_t n) { return DotBody(a, b, n); }
MACRO_SIMD_TARGET_AVX512 std::int32_t DotAvx512(const std::int8_t* a, const std::int8_t* b, std::size_t n) { return DotBody(a, b, n); }
#endif
#if defined(MACRO_TARGET_DOTPROD)
MACRO_TARGET_DOTPROD std::int32_t DotNeonDot(const std::int8_t* a, const std::int8_t* b, std::size_t n) {
    std::size_t i = 0;
    int32x4_t acc = vdupq_n_s32(0);
    for (; i + 16 <= n; i += 16) { acc = vdotq_s32(acc, vld1q_s8(a + i), vld1q_s8(b + i)); } // SDOT: 16 products per instruction
    std::int32_t s = vaddvq_s32(acc);
    for (; i < n; ++i) { s += std::int32_t(a[i]) * std::int32_t(b[i]); }
    return s;
}
#endif

struct Table {
    void (*toHalf)(const float*, std::uint16_t*, std::size_t) = F32ToF16Base;
    void (*fromHalf)(const std::uint16_t*, float*, std::size_t) = F16ToF32Base;
    void (*toBf16)(const float*, std::uint16_t*, std::size_t) = Bf16Base;
    std::int32_t (*dot)(const std::int8_t*, const std::int8_t*, std::size_t) = DotBase;
    std::string names;
};
const Table& Chosen() {
    static const Table t = [] {
        Table r;
        const CpuFeatures& f = DetectCpu();
        (void)f;
#if MACRO_SIMD_X86
        if (ChosenSimd() >= SimdLevel::Avx2) { r.toHalf = F32ToF16F16c, r.fromHalf = F16ToF32F16c, r.toBf16 = Bf16Avx2, r.dot = DotAvx2, r.names = "f16c, avx2 dot"; }
        if (ChosenSimd() >= SimdLevel::Avx512) { r.dot = DotAvx512, r.names = "f16c, avx512 dot"; }
#endif
#if MACRO_NEON_FP16_CONVERT
        r.names = "neon fp16 convert";
#if defined(MACRO_TARGET_DOTPROD)
        if (f.dotprod) { r.dot = DotNeonDot, r.names += ", sdot"; }
#endif
#endif
        if (r.names.empty()) { r.names = "scalar"; }
        return r;
    }();
    return t;
}

} // namespace

void F32ToF16(const float* in, std::uint16_t* out, std::size_t n) { Chosen().toHalf(in, out, n); }
void F16ToF32(const std::uint16_t* in, float* out, std::size_t n) { Chosen().fromHalf(in, out, n); }
void F32ToBF16(const float* in, std::uint16_t* out, std::size_t n) { Chosen().toBf16(in, out, n); }
void BF16ToF32(const std::uint16_t* in, float* out, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { out[i] = std::bit_cast<float>(std::uint32_t(in[i]) << 16); }
}
std::int32_t DotI8(const std::int8_t* a, const std::int8_t* b, std::size_t n) { return Chosen().dot(a, b, n); }
const char* ConvertKernelNames() { return Chosen().names.c_str(); }

} // namespace macro
