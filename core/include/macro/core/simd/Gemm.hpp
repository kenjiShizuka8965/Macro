#pragma once
// CPU matrix multiply (SGEMM) at the speed of the machine: C = A * B (+ C), row-major fp32.
//
// Blocked like BLIS / GotoBLAS: B is packed in panels of NR columns, A in strips of MR rows, and a register-blocked
// micro-kernel (MR x NR accumulators that never leave registers) runs over a K chunk. The micro-kernel is written once
// and compiled per instruction set, picked at start-up (core/Cpu.hpp):
//   AVX-512   8 x 32  (16 zmm accumulators)     AVX2 + FMA   6 x 16  (12 ymm)
//   NEON      8 x 12  (24 q registers)          baseline     4 x 8
// On Apple platforms Accelerate's cblas_sgemm is used instead: it runs on the AMX / SME matrix engines, far beyond
// what NEON reaches (MACRO_GEMM=own picks this file's kernels there too, for comparisons).
// Rows are split over the job system's threads.
#include <cstdint>

namespace macro {

class IJobSystem;

/// C[m x n] = A[m x k] * B[k x n] (accumulate: C += A * B). Leading dimensions in floats (row strides).
void Sgemm(int m, int n, int k, const float* a, int lda, const float* b, int ldb, float* c, int ldc, bool accumulate = false,
           IJobSystem* jobs = nullptr);
/// Which kernel Sgemm uses on this machine ("avx512 8x32", "avx2 6x16", "neon 8x12", "accelerate", "scalar 4x8").
const char* SgemmKernelName();
/// macOS: use our own kernels instead of Accelerate (comparisons). Set before the first Sgemm (dev.cpu.ownGemm).
void SetSgemmOwnKernels(bool own);

} // namespace macro
