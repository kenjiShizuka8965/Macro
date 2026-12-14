#pragma once
// Small portable SIMD kernels for the math-heavy loops of the engine and games (dense layers, batched
// transforms, distance fields). Clang/GCC vector extensions are used directly instead of per-ISA intrinsics:
// one source compiles to SSE/AVX on x86-64, NEON on ARM64 and SIMD128 on WebAssembly (-msimd128), and to
// plain scalar code anywhere else. Every kernel accepts any length; the tail is handled with scalar code.
//
// The pointers are declared __restrict (no aliasing between inputs and outputs), which is what lets the
// compiler keep values in registers across the loop.
#include <cstddef>
#include <cstring>

#if defined(__clang__) || defined(__GNUC__)
#define MACRO_RESTRICT __restrict
#define MACRO_FORCE_INLINE inline __attribute__((always_inline))
#define MACRO_LAMBDA_INLINE __attribute__((always_inline)) ///< after a lambda's parameter list: `[&](int x) MACRO_LAMBDA_INLINE {`
#elif defined(_MSC_VER)
#define MACRO_RESTRICT __restrict
#define MACRO_FORCE_INLINE __forceinline
#define MACRO_LAMBDA_INLINE
#else
#define MACRO_RESTRICT
#define MACRO_FORCE_INLINE inline
#define MACRO_LAMBDA_INLINE
#endif

#if defined(MACRO_SIMD_DISABLE) // -DMACRO_SIMD_DISABLE: scalar reference build (for comparisons)
#define MACRO_SIMD_VECTOR 0
#define MACRO_VECTORIZE
#elif defined(__clang__)
#define MACRO_SIMD_VECTOR 1
#define MACRO_VECTORIZE _Pragma("clang loop vectorize(enable) interleave(enable)")
#elif defined(__GNUC__)
#define MACRO_SIMD_VECTOR 1
#define MACRO_VECTORIZE _Pragma("GCC ivdep")
#else
#define MACRO_SIMD_VECTOR 0
#define MACRO_VECTORIZE
#endif

namespace macro::simd {

#if MACRO_SIMD_VECTOR
/// Eight floats. On 128-bit ISAs the compiler splits it into two registers, which still pipelines well.
typedef float f32x8 __attribute__((vector_size(32)));

MACRO_FORCE_INLINE f32x8 Load8(const float* p) noexcept {
    f32x8 v;
    std::memcpy(&v, p, sizeof(v)); // unaligned load (movups / v128.load)
    return v;
}
MACRO_FORCE_INLINE void Store8(float* p, f32x8 v) noexcept { std::memcpy(p, &v, sizeof(v)); }
MACRO_FORCE_INLINE f32x8 Splat8(float x) noexcept { return f32x8{x, x, x, x, x, x, x, x}; }
MACRO_FORCE_INLINE float Sum8(f32x8 v) noexcept {
    // Pairwise reduction: fixed order, so results are reproducible run to run.
    const float a = (v[0] + v[4]) + (v[1] + v[5]);
    const float b = (v[2] + v[6]) + (v[3] + v[7]);
    return a + b;
}
#endif

/// sum(a[i] * b[i])
MACRO_FORCE_INLINE float Dot(const float* MACRO_RESTRICT a, const float* MACRO_RESTRICT b, std::size_t n) noexcept {
    std::size_t i = 0;
    float sum = 0.0f;
#if MACRO_SIMD_VECTOR
    if (n >= 8) {
        f32x8 acc0 = Splat8(0.0f), acc1 = Splat8(0.0f);
        for (; i + 16 <= n; i += 16) { // two accumulators hide the add latency
            acc0 += Load8(a + i) * Load8(b + i);
            acc1 += Load8(a + i + 8) * Load8(b + i + 8);
        }
        for (; i + 8 <= n; i += 8) { acc0 += Load8(a + i) * Load8(b + i); }
        sum = Sum8(acc0 + acc1);
    }
#endif
    for (; i < n; ++i) { sum += a[i] * b[i]; }
    return sum;
}

/// y[i] += alpha * x[i]
MACRO_FORCE_INLINE void Axpy(float alpha, const float* MACRO_RESTRICT x, float* MACRO_RESTRICT y, std::size_t n) noexcept {
    std::size_t i = 0;
#if MACRO_SIMD_VECTOR
    const f32x8 va = Splat8(alpha);
    for (; i + 8 <= n; i += 8) { Store8(y + i, Load8(y + i) + va * Load8(x + i)); }
#endif
    for (; i < n; ++i) { y[i] += alpha * x[i]; }
}

/// y[i] = a[i] * s
MACRO_FORCE_INLINE void Scale(const float* MACRO_RESTRICT a, float s, float* MACRO_RESTRICT y, std::size_t n) noexcept {
    MACRO_VECTORIZE
    for (std::size_t i = 0; i < n; ++i) { y[i] = a[i] * s; }
}

/// y[i] += x[i]
MACRO_FORCE_INLINE void Add(const float* MACRO_RESTRICT x, float* MACRO_RESTRICT y, std::size_t n) noexcept {
    MACRO_VECTORIZE
    for (std::size_t i = 0; i < n; ++i) { y[i] += x[i]; }
}

/// Dense layer: out[o] = bias[o] + dot(W[o, :], in), W row-major [outputs][inputs].
inline void MatVec(const float* MACRO_RESTRICT weights, const float* MACRO_RESTRICT bias, const float* MACRO_RESTRICT in,
                   float* MACRO_RESTRICT out, std::size_t outputs, std::size_t inputs) noexcept {
    for (std::size_t o = 0; o < outputs; ++o) { out[o] = bias[o] + Dot(weights + o * inputs, in, inputs); }
}

/// Transposed product used by back-propagation: out[i] = sum_o W[o, i] * g[o].
inline void MatTVec(const float* MACRO_RESTRICT weights, const float* MACRO_RESTRICT g, float* MACRO_RESTRICT out, std::size_t outputs,
                    std::size_t inputs) noexcept {
    std::memset(out, 0, inputs * sizeof(float));
    for (std::size_t o = 0; o < outputs; ++o) { Axpy(g[o], weights + o * inputs, out, inputs); }
}

/// Outer-product accumulation used for weight gradients: W[o, i] += g[o] * x[i].
inline void OuterAdd(const float* MACRO_RESTRICT g, const float* MACRO_RESTRICT x, float* MACRO_RESTRICT weights, std::size_t outputs,
                     std::size_t inputs) noexcept {
    for (std::size_t o = 0; o < outputs; ++o) { Axpy(g[o], x, weights + o * inputs, inputs); }
}

} // namespace macro::simd
