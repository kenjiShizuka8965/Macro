#pragma once
// gfx standard library: small fully-connected networks evaluated per pixel / per thread inside one kernel (all layers
// fused, activations in registers), with a CPU trainer (Adam) - neural radiance caches, the neural renderer, learned
// fields. Weights use Nn.hpp's layout: per layer [inputs][outputs] (both padded to multiples of 4), biases after.
#include <cstdint>
#include <span>
#include <vector>

#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/Nn.hpp"

namespace macro::gfx::lib {

struct Mlp {
    std::vector<Linear> layers;  ///< word offsets into weights; hidden layers ReLU, the last linear
    std::vector<float> weights;
    std::uint32_t inputs = 0, outputs = 0; ///< as asked (unpadded)
};

/// A network of `inputs` -> `hiddenLayers` x `hidden` (ReLU) -> `outputs`, He-initialised from `seed`.
Mlp MakeMlp(std::uint32_t inputs, std::uint32_t hidden, std::uint32_t hiddenLayers, std::uint32_t outputs, std::uint32_t seed = 1);

/// CPU forward pass of one sample (`in`: inputs floats; `out`: outputs floats).
void MlpForward(const Mlp& net, const float* in, float* out);

/// Evaluates `net` (its weights at word 0 of kernel buffer `buffer`, as Mlp::weights) on scalar inputs (Exprs of which
/// the x component is used); returns `outputs` scalars. Unrolled: keep it small (a few thousand multiply-adds).
std::vector<Expr> MlpEvaluate(KernelContext& k, int buffer, const Mlp& net, std::span<const Expr> inputs);

/// Adam on the relative L2 loss of Muller et al. (neural radiance caching): (y - t)^2 / (y^2 + 0.01), y held fixed in
/// the denominator - errors count relative to the value, so HDR targets train evenly.
class MlpTrainer {
public:
    explicit MlpTrainer(const Mlp& net, float learningRate = 1e-3f);
    /// One step on `count` samples (`in`: count x inputs, `target`: count x outputs); returns the mean loss.
    float Step(Mlp& net, const float* in, const float* target, std::size_t count);
    float learningRate;
private:
    std::vector<float> m_m, m_v, m_grad;
    std::uint64_t m_step = 0;
};

/// Frequency encoding (NeRF): for each value v, sin and cos of 2^k pi v for k < octaves, then v itself. The CPU and
/// kernel versions give the same numbers (up to float rounding) - train with one, evaluate with the other.
void FrequencyEncode(std::span<const float> values, int octaves, std::vector<float>& out);
void FrequencyEncode(std::span<const Expr> values, int octaves, std::vector<Expr>& out);

} // namespace macro::gfx::lib
