#pragma once
// gfx kernel library: the engine's heavy operations under one name and one contract each
// (docs/research/gfx-kernel-library.md). Callers never pick a backend path: the library asks the device
// what it supports (SelectKernels, logged once per device), and every optimised variant is checked against
// the portable one in the gfx tests. Buffers are storage-buffer words (f32), the frame graph's currency;
// no name ever allocates - the caller creates them with FrameBuilder::Storage.
#include <cstdint>
#include <span>
#include <string>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx::lib {

/// What the current device gave us, resolved once per Renderer (cached by backend + device name).
struct KernelSelection {
    enum class MatMulKind : std::uint8_t { Portable, MatrixUnits };
    enum class ScanKind : std::uint8_t { Portable, MultiBlock };
    MatMulKind matMul = MatMulKind::Portable;
    bool tensorOps = false; ///< Metal 4 tensor ops (KernelContext::TensorMatMul): fp16-contract MatMuls go there
    bool matMulHalf = false; ///< fp16 inputs allowed (matrix units with fp16 rounding, fp32 sums)
    ScanKind scan = ScanKind::Portable;
    std::uint32_t subgroupSize = 0;
    std::string device; ///< the GPU's name (variants tuned per vendor)
};

/// Resolves (and logs, once per device) the variants to use for this Renderer's backend.
const KernelSelection& SelectKernels(Renderer& r);
/// Tests: run the next ops with this selection (e.g. matrix units on a device without them - MatMulAcc has a
/// portable fallback everywhere, so the matrix-unit path is checked on every backend).
void OverrideSelectionForTests(const KernelSelection& s);
/// Tests / A-B benchmarks: force one fp32 MatMul kernel where it applies (Auto: the normal choice, including the
/// software backend's native SGEMM; the others skip it). Tiled32 keeps its 4x4 accumulators in shared memory, Tiled64
/// an 8x8 block in registers (loop carries).
enum class MatMulVariant : std::uint8_t { Auto, Portable, Tiled32, Tiled64, Matrix, Matrix64, Tiled128, Tensor, Matrix64Prefetch }; ///< Matrix: the 16x16-per-group matrix path (half inputs); Matrix64: 64x64 per group, MatMulTile carries
void ForceMatMulVariantForTests(MatMulVariant v);

/// c[r][c] = a[r][k] * b[k][c] (+ c when `add`). Shapes: m x k times k x n, k and n multiples of 4
/// (of 16 for the matrix-units path, else it runs portable). Buffers: 0 = a (m*k words, row-major),
/// 1 = b (k*n), 2 = c (m*n). fp16 packs inputs per the matrix units' K (`half`): fp32 accumulation.
void MatMul(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
            std::span<const StorageBuffer> buffers, bool half = false, bool add = false);

/// out[i] = in[0] + ... + in[i] (inclusive) over `words` f32 words. Buffers: 0 = in, 1 = out, 2 = group totals
/// (ceil(words / 1024) words; only needed above 1024 words). 3 dispatches (reduce, scan the totals, rescan with
/// carries), all groups in parallel; up to 268M words. `inPlace` allows out == in.
void PrefixScan(FrameBuilder& f, const std::string& name, std::uint32_t words,
                std::span<const StorageBuffer> buffers, bool inPlace = false);

} // namespace macro::gfx::lib
