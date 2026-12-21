#include "macro/core/Cpu.hpp"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__) && (defined(__aarch64__) || defined(__arm__))
#include <sys/auxv.h>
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
                f.avx512vbmi = zmm && (c & (1u << 1)), f.avx512vnni = zmm && (c & (1u << 11));
                f.avx512fp16 = zmm && (d & (1u << 23));
                const bool tileState = (xcr0 & 0x60000) == 0x60000; // XTILECFG + XTILEDATA enabled (Linux: after arch_prctl)
                f.amxBf16 = tileState && (d & (1u << 22)), f.amxTile = tileState && (d & (1u << 24)), f.amxInt8 = tileState && (d & (1u << 25));
                unsigned a1 = 0, b1 = 0, c1 = 0, d1 = 0;
                if (__get_cpuid_count(7, 1, &a1, &b1, &c1, &d1)) { f.avxvnni = ymm && (a1 & (1u << 4)), f.avx512bf16 = zmm && (a1 & (1u << 5)); }
            }
        }
#elif defined(__aarch64__) || defined(_M_ARM64) || defined(__ARM_NEON)
        f.neon = true; // baseline on 64-bit ARM (Apple silicon, Snapdragon, Quest)
#if defined(__APPLE__)
        auto sys = [](const char* name) { int v = 0; std::size_t n = sizeof(v); return sysctlbyname(name, &v, &n, nullptr, 0) == 0 && v != 0; };
        f.dotprod = sys("hw.optional.arm.FEAT_DotProd"), f.fp16 = sys("hw.optional.arm.FEAT_FP16"), f.bf16 = sys("hw.optional.arm.FEAT_BF16");
        f.i8mm = sys("hw.optional.arm.FEAT_I8MM"), f.sme = sys("hw.optional.arm.FEAT_SME"), f.sme2 = sys("hw.optional.arm.FEAT_SME2");
#elif defined(__linux__) && defined(__aarch64__)
        const unsigned long hw = getauxval(AT_HWCAP), hw2 = getauxval(AT_HWCAP2);
        f.fp16 = hw & (1ul << 10) /* ASIMDHP */, f.dotprod = hw & (1ul << 20) /* ASIMDDP */, f.sve = hw & (1ul << 22) /* SVE */;
        f.sve2 = hw2 & (1ul << 1), f.i8mm = hw2 & (1ul << 13), f.bf16 = hw2 & (1ul << 14), f.sme = hw2 & (1ul << 23);
        f.sme2 = hw2 & (1ul << 37);
#endif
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

const char* CpuFeatureSummary() {
    static const std::string summary = [] {
        const CpuFeatures& f = DetectCpu();
        std::string s;
        auto add = [&](bool on, const char* name) { if (on) { s += s.empty() ? "" : " ", s += name; } };
        add(f.sse2, "sse2"), add(f.sse42, "sse4.2"), add(f.avx2, "avx2"), add(f.fma, "fma"), add(f.f16c, "f16c");
        add(f.avx512f, "avx512f"), add(f.avx512bw, "avx512bw"), add(f.avx512vl, "avx512vl"), add(f.avx512vnni, "avx512vnni");
        add(f.avx512bf16, "avx512bf16"), add(f.avx512fp16, "avx512fp16"), add(f.avx512vbmi, "avx512vbmi"), add(f.avxvnni, "avxvnni");
        add(f.amxTile, "amx"), add(f.amxBf16, "amx-bf16"), add(f.amxInt8, "amx-int8");
        add(f.neon, "neon"), add(f.dotprod, "dotprod"), add(f.fp16, "fp16"), add(f.bf16, "bf16"), add(f.i8mm, "i8mm");
        add(f.sve, "sve"), add(f.sve2, "sve2"), add(f.sme, "sme"), add(f.sme2, "sme2");
        return s.empty() ? std::string("none") : s;
    }();
    return summary.c_str();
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
