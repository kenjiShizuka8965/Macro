#pragma once
// Runtime SIMD choice: one build runs everywhere, hot loops use the best instructions this CPU has.
//   Detect once (DetectCpu), pick a level (ChosenSimd: the best supported, capped by MACRO_SIMD=scalar|sse2|sse4|avx2|
//   avx512), and call a hot function through a small table chosen at start-up:
//
//     MACRO_SIMD_TARGET_AVX2 static void SumAvx2(...) { SumBody(...); }   // same body, compiled for AVX2 + FMA
//     static void SumBase(...) { SumBody(...); }                           // the build's baseline (SSE2 / NEON)
//     static const auto sum = ChosenSimd() >= SimdLevel::Avx2 ? SumAvx2 : SumBase;
//
// Write the body once (an inline function or a template) and let the compiler vectorise each copy for its target.
// The engine logs the level at start ("CPU: ... SIMD avx2").

#include <cstdint>

namespace macro {

enum class SimdLevel : std::uint8_t { Scalar, Sse2, Sse4, Avx2, Avx512, Neon };

struct CpuFeatures {
    bool sse2 = false, sse41 = false, sse42 = false, avx = false, avx2 = false, fma = false, f16c = false;
    bool avx512f = false, avx512bw = false, avx512vl = false;
    bool neon = false;
};

const CpuFeatures& DetectCpu();
/// The best level this CPU (and OS) supports, lowered by MACRO_SIMD if set. Decided once per process.
SimdLevel ChosenSimd();
const char* SimdName(SimdLevel level);

} // namespace macro

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__clang__) || defined(__GNUC__))
#define MACRO_SIMD_X86 1
#define MACRO_SIMD_TARGET_AVX2 __attribute__((target("avx2,fma,f16c")))
#define MACRO_SIMD_TARGET_AVX512 __attribute__((target("avx512f,avx512bw,avx512vl,avx2,fma,f16c")))
#else
#define MACRO_SIMD_X86 0
#define MACRO_SIMD_TARGET_AVX2
#define MACRO_SIMD_TARGET_AVX512
#endif
