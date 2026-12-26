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
    // AVX-512 extensions (Zen 4+, Ice Lake+, Sapphire Rapids): int8 dot (VNNI), bf16 dot, fp16 arithmetic, byte permutes
    bool avx512vnni = false, avx512bf16 = false, avx512fp16 = false, avx512vbmi = false;
    bool avxvnni = false;                        ///< VNNI on 256-bit registers (Alder Lake+, Zen 5)
    bool amxTile = false, amxBf16 = false, amxInt8 = false; ///< Intel AMX tiles (usable only after the OS grants them)
    bool neon = false;
    // 64-bit ARM extensions: int8 dot (SDOT), fp16 arithmetic, bf16 dot, int8 matrix multiply (SMMLA), scalable vectors,
    // the scalable matrix extension (Apple M4+ / M5: an outer-product engine)
    bool dotprod = false, fp16 = false, bf16 = false, i8mm = false, sve = false, sve2 = false, sme = false, sme2 = false;
};

const CpuFeatures& DetectCpu();
/// The best level this CPU (and OS) supports, lowered by SetSimdCeiling. Decided at the first call (kernels pick
/// their code then): set the ceiling before (the engine: dev.cpu.simd, applied at start).
SimdLevel ChosenSimd();
/// A ceiling for testing the slower paths (Scalar..Avx512; Neon machines ignore it).
void SetSimdCeiling(SimdLevel ceiling);
const char* SimdName(SimdLevel level);
/// Every detected feature, for the log: "avx2 fma f16c avx512f ... vnni" / "neon dotprod fp16 bf16 i8mm sme2".
const char* CpuFeatureSummary();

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
