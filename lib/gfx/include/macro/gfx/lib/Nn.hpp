#pragma once
// gfx standard library: neural-network layers as compute passes (NeDO uses them; usable for any small MLP / graph net).
// Weights live in a storage buffer as [inputs][outputs] (both padded to multiples of 4), bias after; activations are
// rows of `stride` floats. One thread per row and 4 outputs, a loop over the inputs: no shared memory needed.
#include <cstdint>
#include <span>
#include <string>

#include "macro/gfx/Frame.hpp"

namespace macro::gfx::lib {

enum class Activation : std::uint8_t { None, Relu, Silu, Gelu, Tanh, Sigmoid };

Expr Activate(Expr x, Activation a);

/// One dense layer: `inputs` x `outputs` (multiples of 4) at word `weights`, `outputs` biases at word `bias`.
struct Linear {
    std::uint32_t inputs = 0, outputs = 0, weights = 0, bias = 0;
    Activation activation = Activation::None;
};

/// out[row] (+)= act(in[row] * W + b) for `rows` rows. Buffers: 0 weights, 1 input, 2 output (base word + row * stride).
void Dense(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
           std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add = false);
/// Dense, tiled through workgroup memory: each group of 64 threads computes 16 rows x 16 outputs, stepping through
/// the inputs 16 at a time (a 16x16 tile of activations and of weights staged in shared memory: ~4x fewer global
/// reads). Same buffers and result as Dense (summation order aside). Needs inputs and outputs multiples of 16 -
/// otherwise it runs Dense.
void DenseTiled(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add = false);
/// Dense through KernelContext::MatMulAcc (native matrix units where the backend has them: Metal simdgroup
/// matrices): per group 16 rows x 16 outputs, inputs in chunks of up to 96. Inputs a multiple of 8 and outputs of 16,
/// else Dense.
void DenseMatrix(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                 std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add = false);
/// DenseMatrix allowing fp16 inputs and weights (fp32 sums): Vulkan matrix units (VK_KHR_cooperative_matrix) when the
/// input chunk is a multiple of 16; elsewhere the same as DenseMatrix.
void DenseMatrixHalf(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                     std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add = false);
/// out[row] = LayerNorm(in[row]) * gamma + beta over `width` (multiple of 4) floats per row (eps 1e-5, as PyTorch).
/// Buffers: 0 weights (gamma, beta at those words), 1 input, 2 output.
void LayerNorm(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::uint32_t width, std::span<const StorageBuffer> buffers, std::uint32_t gamma,
               std::uint32_t beta);

} // namespace macro::gfx::lib
