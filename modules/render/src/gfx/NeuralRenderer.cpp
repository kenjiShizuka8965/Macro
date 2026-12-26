#include "macro/render/NeuralRenderer.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace macro::gfx3d {

using gfx::Expr;
using gfx::KernelContext;

namespace {

// The network's inputs: the position (mapped to [-1, 1] by the bounds), frequency-encoded, then the normal.
void InputsOf(const NeuralRenderModel& m, const float* pos, const float* normal, std::vector<float>& out) {
    float q[3];
    for (int a = 0; a < 3; ++a) {
        const float lo = (&m.boundsMin.x)[a], hi = (&m.boundsMax.x)[a];
        q[a] = (pos[a] - lo) / std::max(hi - lo, 1e-6f) * 2.0f - 1.0f;
    }
    gfx::lib::FrequencyEncode(std::span<const float>(q, 3), m.octaves, out);
    out.push_back(normal[0]), out.push_back(normal[1]), out.push_back(normal[2]);
}

std::uint32_t InputCount(int octaves) { return std::uint32_t(3 * (2 * octaves + 1) + 3); }

} // namespace

NeuralRenderModel MakeNeuralRenderModel(Vec3 boundsMin, Vec3 boundsMax, int octaves, std::uint32_t hidden, std::uint32_t hiddenLayers) {
    NeuralRenderModel m;
    m.boundsMin = boundsMin, m.boundsMax = boundsMax, m.octaves = octaves;
    m.mlp = gfx::lib::MakeMlp(InputCount(octaves), hidden, hiddenLayers, 3);
    return m;
}

void AddNeuralSamples(NeuralTrainingSet& set, const NeuralRenderModel& model, const std::array<std::span<const float>, 4>& features, std::span<const float> colour) {
    const std::size_t pixels = colour.size() / 4;
    for (const auto& fv : features) { if (fv.size() < pixels * 4) { return; } }
    std::vector<float> in;
    for (std::size_t p = 0; p < pixels; ++p) {
        const float* albedo = &features[0][p * 4];
        const float* normal = &features[1][p * 4];
        const float* direct = &features[2][p * 4];
        const float* pos = &features[3][p * 4];
        if (pos[3] < 0.5f) { continue; } // (sky)
        in.clear();
        InputsOf(model, pos, normal, in);
        set.inputs.insert(set.inputs.end(), in.begin(), in.end());
        for (int c = 0; c < 3; ++c) { set.targets.push_back(std::max(colour[p * 4 + std::size_t(c)] - direct[c], 0.0f) / std::max(albedo[c], 0.02f)); }
        ++set.count;
    }
}

float TrainNeural(NeuralRenderModel& model, const NeuralTrainingSet& set, int steps, int batch, float learningRate, std::uint32_t seed) {
    if (set.count == 0 || steps <= 0) { return 0.0f; }
    gfx::lib::MlpTrainer trainer(model.mlp, learningRate);
    const std::size_t nIn = model.mlp.inputs, n = std::size_t(std::max(batch, 1));
    std::vector<float> in(n * nIn), target(n * 3);
    std::uint64_t state = seed * 0x9E3779B97F4A7C15ull + 7;
    double tail = 0;
    int tailCount = 0;
    for (int s = 0; s < steps; ++s) {
        for (std::size_t b = 0; b < n; ++b) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            const std::size_t i = std::size_t((state >> 33) % set.count);
            std::copy_n(set.inputs.begin() + std::ptrdiff_t(i * nIn), nIn, in.begin() + std::ptrdiff_t(b * nIn));
            std::copy_n(set.targets.begin() + std::ptrdiff_t(i * 3), 3, target.begin() + std::ptrdiff_t(b * 3));
        }
        trainer.learningRate = learningRate * (s > steps * 3 / 4 ? 0.3f : 1.0f); // (a lower rate to settle)
        const float loss = trainer.Step(model.mlp, in.data(), target.data(), n);
        if (s >= steps - std::max(steps / 10, 1)) { tail += loss, ++tailCount; }
    }
    ++model.version;
    return float(tail / std::max(tailCount, 1));
}

gfx::Image NeuralShade(gfx::FrameBuilder& f, NeuralRenderModel& model, const std::array<gfx::Image, 4>& features, Vec3 sky, const std::string& name) {
    model.words.resize(model.mlp.weights.size());
    for (std::size_t i = 0; i < model.words.size(); ++i) { model.words[i] = std::bit_cast<std::uint32_t>(model.mlp.weights[i]); }
    const gfx::StorageBuffer weights = f.Storage(name + " weights", std::uint32_t(model.words.size()), model.words, model.version);
    return NeuralShade(f, model, weights, features, sky, name);
}

gfx::lib::MlpGpuTrainer MakeNeuralGpuTrainer(const NeuralRenderModel& model, const NeuralTrainingSet& set, const std::string& name, std::uint32_t batch) {
    gfx::lib::MlpGpuTrainer trainer(name, model.mlp, batch);
    trainer.SetSamples(set.inputs, set.targets);
    return trainer;
}

gfx::Image NeuralShade(gfx::FrameBuilder& f, const NeuralRenderModel& model, gfx::StorageBuffer weights, const std::array<gfx::Image, 4>& features, Vec3 sky,
                       const std::string& name) {
    const gfx::ImageDesc d = features[0].desc;
    const gfx::Image inputs[] = {features[0], features[1], features[2], features[3]};
    NeuralRenderModel layout; // (what the kernel needs: the layer layout and the encoding, not the weights)
    layout.mlp.layers = model.mlp.layers, layout.mlp.inputs = model.mlp.inputs, layout.mlp.outputs = model.mlp.outputs;
    layout.boundsMin = model.boundsMin, layout.boundsMax = model.boundsMax, layout.octaves = model.octaves;
    return f.Kernel(name, inputs, std::span<const gfx::StorageBuffer>(&weights, 1), gfx::ImageDesc{d.width, d.height, gfx::Format::RGBA32F}, [layout, sky](KernelContext& k) {
        const NeuralRenderModel* m = &layout;
        const Expr albedo = k.Sample(0), normal = k.Sample(1), direct = k.Sample(2), pos = k.Sample(3);
        std::vector<Expr> q;
        for (int a = 0; a < 3; ++a) {
            const float lo = (&m->boundsMin.x)[a], hi = (&m->boundsMax.x)[a];
            const Expr c = a == 0 ? pos.x() : a == 1 ? pos.y() : pos.z();
            q.push_back((c - lo) * (2.0f / std::max(hi - lo, 1e-6f)) - 1.0f);
        }
        std::vector<Expr> in;
        gfx::lib::FrequencyEncode(std::span<const Expr>(q), m->octaves, in);
        in.push_back(normal.x()), in.push_back(normal.y()), in.push_back(normal.z());
        const std::vector<Expr> out = gfx::lib::MlpEvaluate(k, 0, m->mlp, in);
        const Expr indirect = gfx::Combine(gfx::Max(out[0], Expr(0.0f)), gfx::Max(out[1], Expr(0.0f)), gfx::Max(out[2], Expr(0.0f)), Expr(0.0f));
        const Expr shaded = direct + albedo * indirect;
        const Expr colour = gfx::Select(pos.w() - 0.5f, gfx::Combine(shaded.x(), shaded.y(), shaded.z(), Expr(1.0f)), gfx::Combine(sky.x, sky.y, sky.z, 1.0f));
        return colour;
    });
}


} // namespace macro::gfx3d
