// CPU SGEMM: packing + register-blocked micro-kernels per instruction set (simd/Gemm.hpp).
#include "macro/core/simd/Gemm.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "macro/core/Cpu.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Simd.hpp"

#if defined(__APPLE__)
extern "C" void cblas_sgemm(int order, int transA, int transB, int m, int n, int k, float alpha, const float* a, int lda, const float* b, int ldb,
                            float beta, float* c, int ldc); // Accelerate (linked on Apple platforms)
#endif

namespace macro {

namespace {

constexpr int kKc = 256; // K chunk: an A strip (MR x 256) and a B panel (256 x NR) stay in L1 / L2

/// MR x NR accumulators over one K chunk. Ap: kc x MR (k-major), Bp: kc x NR (k-major). Edges: mr <= MR, nr <= NR.
template <int MR, int NR>
MACRO_FORCE_INLINE void Micro(int kc, const float* __restrict ap, const float* __restrict bp, float* __restrict c, int ldc, int mr, int nr, bool add) {
    float acc[MR][NR] = {};
    for (int p = 0; p < kc; ++p) {
        const float* bk = bp + p * NR;
        for (int i = 0; i < MR; ++i) {
            const float av = ap[p * MR + i];
            for (int j = 0; j < NR; ++j) { acc[i][j] += av * bk[j]; }
        }
    }
    for (int i = 0; i < mr; ++i) {
        float* row = c + i * ldc;
        if (add) { for (int j = 0; j < nr; ++j) { row[j] += acc[i][j]; } }
        else { for (int j = 0; j < nr; ++j) { row[j] = acc[i][j]; } }
    }
}

/// One thread's rows [r0, r1) against B packed for columns [0, n) and K chunk [k0, k0 + kc).
template <int MR, int NR>
MACRO_FORCE_INLINE void Rows(int r0, int r1, int n, int k0, int kc, const float* a, int lda, const float* bPacked, float* c, int ldc, bool add) {
    alignas(64) float ap[kKc * MR];
    for (int i0 = r0; i0 < r1; i0 += MR) {
        const int mr = std::min(MR, r1 - i0);
        for (int p = 0; p < kc; ++p) { // pack the A strip k-major, zero rows past the edge
            for (int i = 0; i < MR; ++i) { ap[p * MR + i] = i < mr ? a[(i0 + i) * lda + k0 + p] : 0.0f; }
        }
        for (int j0 = 0; j0 < n; j0 += NR) {
            Micro<MR, NR>(kc, ap, bPacked + std::size_t(j0 / NR) * std::size_t(kKc) * NR, c + i0 * ldc + j0, ldc, mr, std::min(NR, n - j0), add);
        }
    }
}

template <int MR, int NR>
MACRO_FORCE_INLINE void GemmBody(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool accumulate, IJobSystem* jobs) {
    const int panels = (n + NR - 1) / NR;
    std::vector<float> bPacked(std::size_t(panels) * kKc * NR);
    for (int k0 = 0; k0 < k; k0 += kKc) {
        const int kc = std::min(kKc, k - k0);
        for (int pj = 0; pj < panels; ++pj) { // pack B: per NR-column panel, k-major, zero columns past the edge
            float* dst = bPacked.data() + std::size_t(pj) * kKc * NR;
            for (int p = 0; p < kc; ++p) {
                for (int j = 0; j < NR; ++j) {
                    const int col = pj * NR + j;
                    dst[p * NR + j] = col < n ? b[(k0 + p) * ldb + col] : 0.0f;
                }
            }
        }
        const bool add = accumulate || k0 > 0;
        const std::uint32_t strips = std::uint32_t((m + MR - 1) / MR);
        auto run = [&](std::uint32_t s0, std::uint32_t s1, std::uint32_t) {
            Rows<MR, NR>(int(s0) * MR, std::min(m, int(s1) * MR), n, k0, kc, a, lda, bPacked.data(), c, ldc, add);
        };
        if (jobs && jobs->WorkerCount() > 0 && std::int64_t(m) * n * kc > (1 << 18)) { jobs->ParallelFor(strips, 4, run); }
        else { run(0, strips, 0); }
    }
}

void GemmBase(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool acc, IJobSystem* jobs) {
#if defined(__aarch64__) || defined(_M_ARM64)
    GemmBody<8, 12>(m, n, k, a, lda, b, ldb, c, ldc, acc, jobs); // NEON is the baseline there: 32 q registers
#else
    GemmBody<4, 8>(m, n, k, a, lda, b, ldb, c, ldc, acc, jobs);
#endif
}
#if MACRO_SIMD_X86
MACRO_SIMD_TARGET_AVX2 void GemmAvx2(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool acc, IJobSystem* jobs) {
    GemmBody<6, 16>(m, n, k, a, lda, b, ldb, c, ldc, acc, jobs);
}
MACRO_SIMD_TARGET_AVX512 void GemmAvx512(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool acc, IJobSystem* jobs) {
    GemmBody<8, 32>(m, n, k, a, lda, b, ldb, c, ldc, acc, jobs);
}
#endif

using GemmFn = void (*)(int, int, int, const float*, int, const float*, int, float*, int, bool, IJobSystem*);
struct Choice { GemmFn fn; const char* name; bool accelerate; };
const Choice& Chosen() {
    static const Choice choice = [] {
#if defined(__APPLE__)
        const char* own = std::getenv("MACRO_GEMM");
        if (!(own && std::strcmp(own, "own") == 0)) { return Choice{nullptr, "accelerate", true}; }
#endif
#if MACRO_SIMD_X86
        if (ChosenSimd() >= SimdLevel::Avx512) {
            // Measured, not assumed: some AVX-512 CPUs run 512-bit FMAs at half rate or lower clocks (one test
            // container: AVX2 6x16 99 GFLOPS vs AVX-512 8x32 77 on one thread). 192^3 each, three times, best of.
            std::vector<float> a(192 * 192, 1.0f), b(192 * 192, 1.0f), c(192 * 192);
            auto time = [&](GemmFn fn) {
                double best = 1e30;
                for (int i = 0; i < 3; ++i) {
                    const auto t0 = std::chrono::steady_clock::now();
                    fn(192, 192, 192, a.data(), 192, b.data(), 192, c.data(), 192, false, nullptr);
                    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                }
                return best;
            };
            const bool wide = time(&GemmAvx512) < time(&GemmAvx2);
            return wide ? Choice{&GemmAvx512, "avx512 8x32", false} : Choice{&GemmAvx2, "avx2 6x16 (faster than avx512 here)", false};
        }
        if (ChosenSimd() >= SimdLevel::Avx2) { return Choice{&GemmAvx2, "avx2 6x16", false}; }
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
        return Choice{&GemmBase, "neon 8x12", false};
#else
        return Choice{&GemmBase, "scalar 4x8", false};
#endif
    }();
    return choice;
}

} // namespace

const char* SgemmKernelName() { return Chosen().name; }

void Sgemm(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool accumulate, IJobSystem* jobs) {
    if (m <= 0 || n <= 0) { return; }
    if (k <= 0) {
        if (!accumulate) { for (int i = 0; i < m; ++i) { std::fill(c + i * ldc, c + i * ldc + n, 0.0f); } }
        return;
    }
    const Choice& ch = Chosen();
#if defined(__APPLE__)
    if (ch.accelerate) { // CblasRowMajor = 101, CblasNoTrans = 111
        cblas_sgemm(101, 111, 111, m, n, k, 1.0f, a, lda, b, ldb, accumulate ? 1.0f : 0.0f, c, ldc);
        return;
    }
#endif
    ch.fn(m, n, k, a, lda, b, ldb, c, ldc, accumulate, jobs);
}

} // namespace macro
