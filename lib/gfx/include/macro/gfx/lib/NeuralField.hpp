#pragma once
// gfx standard library: small fully-connected networks evaluated per pixel / per thread inside one kernel (all layers
// fused, activations in registers), with a CPU trainer (Adam) - neural radiance caches, the neural renderer, learned
// fields. Weights use Nn.hpp's layout: per layer [inputs][outputs] (both padded to multiples of 4), biases after.
#include <cstdint>
#include <span>
#include <string>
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
    float weightDecay = 0.0f; ///< AdamW's decoupled decay (w -= lr * decay * w)
private:
    std::vector<float> m_m, m_v, m_grad;
    std::uint64_t m_step = 0;
};

/// The same training entirely on the GPU: weights, AdamW moments and the training samples live in storage buffers,
/// and a step is 1 + layers compute steps with no readback -
///   A (a thread per batch sample): a random sample, forward (every layer unrolled in registers), the relative-L2
///     gradient, backward; each layer's inputs and output gradients go to a scratch buffer;
///   B (per layer, a thread per 4 weights): the gradient summed over the batch (a loop: no atomics, deterministic),
///     then the fused AdamW update of those weights and their moments.
/// The weights stay where inference reads them: Weights() is a kernel's storage buffer for MlpEvaluate.
class MlpGpuTrainer {
public:
    /// `name`: the buffers' names (unique per network); `net`: the starting weights (uploaded once).
    MlpGpuTrainer(std::string name, const Mlp& net, std::uint32_t batch = 1024);
    /// Training samples (count x net.inputs, count x net.outputs): uploaded with the next step.
    void SetSamples(std::vector<float> inputs, std::vector<float> targets);
    /// Records `steps` training steps into `f` and returns the weights' buffer as they leave them: steps later in
    /// this frame that read the weights (inference, WeightsImage) must use this handle - a second f.Storage of the
    /// same name is a separate node, ordered before these writes. `sequential`: batch sample b is sample b (tests).
    StorageBuffer Record(FrameBuilder& f, int steps, bool sequential = false);
    /// The weights' buffer in a frame that does not train (the values the last training left on the GPU).
    StorageBuffer Weights(FrameBuilder& f);
    /// A kernel image of `weights` (width x 1 RGBA32F, 4 words a pixel): read back to look at them.
    Image WeightsImage(FrameBuilder& f, StorageBuffer weights);
    float learningRate = 2e-3f, weightDecay = 0.0f, beta1 = 0.9f, beta2 = 0.99f, epsilon = 1e-8f;
    std::uint64_t Steps() const noexcept { return m_step; }
    const Mlp& Layout() const noexcept { return m_net; }
private:
    std::string m_name;
    Mlp m_net;                       ///< layout + the starting weights
    std::uint32_t m_batch;
    std::vector<std::uint32_t> m_initial, m_inputs, m_targets; ///< kept: Storage keeps no copy
    std::uint64_t m_samplesVersion = 0;
    std::uint32_t m_count = 0;
    std::uint64_t m_step = 0;
    bool m_uploaded = false;
};

/// Frequency encoding (NeRF): for each value v, sin and cos of 2^k pi v for k < octaves, then v itself. The CPU and
/// kernel versions give the same numbers (up to float rounding) - train with one, evaluate with the other.
void FrequencyEncode(std::span<const float> values, int octaves, std::vector<float>& out);
void FrequencyEncode(std::span<const Expr> values, int octaves, std::vector<Expr>& out);

} // namespace macro::gfx::lib
