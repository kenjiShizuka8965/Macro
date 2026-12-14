#include "macro/core/Cpu.hpp"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

namespace macro {

const CpuFeatures& DetectCpu() {
    static const CpuFeatures features = [] {
        CpuFeatures f;
#if MACRO_SIMD_X86
        // CPUID directly (zig's runtime library does not fill __builtin_cpu_supports' table), plus XGETBV: the OS must
        // save the wide registers (XCR0) before AVX / AVX-512 may be used.
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (__get_cpuid(1, &a, &b, &c, &d)) {
            f.sse2 = d & (1u << 26), f.sse41 = c & (1u << 19), f.sse42 = c & (1u << 20), f.fma = c & (1u << 12), f.f16c = c & (1u << 29);
            const bool osxsave = c & (1u << 27), avxBit = c & (1u << 28);
            unsigned long long xcr0 = 0;
            if (osxsave) {
                unsigned lo, hi;
                __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
                xcr0 = (static_cast<unsigned long long>(hi) << 32) | lo;
            }
            const bool ymm = (xcr0 & 0x6) == 0x6, zmm = (xcr0 & 0xE6) == 0xE6;
            f.avx = avxBit && ymm;
            f.fma = f.fma && ymm, f.f16c = f.f16c && ymm;
            if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) {
                f.avx2 = ymm && (b & (1u << 5));
                f.avx512f = zmm && (b & (1u << 16)), f.avx512bw = zmm && (b & (1u << 30)), f.avx512vl = zmm && (b & (1u << 31));
            }
        }
#elif defined(__aarch64__) || defined(_M_ARM64) || defined(__ARM_NEON)
        f.neon = true; // baseline on 64-bit ARM (Apple silicon, Snapdragon, Quest)
#endif
        return f;
    }();
    return features;
}

const char* SimdName(SimdLevel level) {
    switch (level) {
        case SimdLevel::Scalar: return "scalar";
        case SimdLevel::Sse2: return "sse2";
        case SimdLevel::Sse4: return "sse4";
        case SimdLevel::Avx2: return "avx2";
        case SimdLevel::Avx512: return "avx512";
        case SimdLevel::Neon: return "neon";
    }
    return "?";
}

SimdLevel ChosenSimd() {
    static const SimdLevel level = [] {
        const CpuFeatures& f = DetectCpu();
        SimdLevel best = f.neon ? SimdLevel::Neon
                       : f.avx512f && f.avx512bw && f.avx512vl && f.avx2 && f.fma ? SimdLevel::Avx512
                       : f.avx2 && f.fma && f.f16c ? SimdLevel::Avx2
                       : f.sse42 ? SimdLevel::Sse4
                       : f.sse2 ? SimdLevel::Sse2 : SimdLevel::Scalar;
        if (const char* cap = std::getenv("MACRO_SIMD")) { // a ceiling, for testing the other paths
            for (SimdLevel l : {SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Sse4, SimdLevel::Avx2, SimdLevel::Avx512}) {
                if (std::strcmp(cap, SimdName(l)) == 0 && best != SimdLevel::Neon && l < best) { best = l; }
            }
        }
        return best;
    }();
    return level;
}

} // namespace macro
