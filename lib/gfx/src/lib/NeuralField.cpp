#include "macro/gfx/lib/NeuralField.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace macro::gfx::lib {

namespace {
constexpr std::uint32_t Pad4(std::uint32_t n) { return (n + 3u) & ~3u; }
}

Mlp MakeMlp(std::uint32_t inputs, std::uint32_t hidden, std::uint32_t hiddenLayers, std::uint32_t outputs, std::uint32_t seed) {
    Mlp net;
    net.inputs = inputs, net.outputs = outputs;
    std::uint32_t at = 0, width = Pad4(inputs);
    std::uint64_t state = seed * 0x9E3779B97F4A7C15ull + 1;
    auto uniform = [&] { // (splitmix64 -> [-1, 1))
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull, z = (z ^ (z >> 27)) * 0x94D049BB133111EBull, z ^= z >> 31;
        return float(double(z >> 11) / double(1ull << 53)) * 2.0f - 1.0f;
    };
    for (std::uint32_t l = 0; l <= hiddenLayers; ++l) {
        const bool last = l == hiddenLayers;
        Linear layer;
        layer.inputs = width, layer.outputs = Pad4(last ? outputs : hidden);
        layer.weights = at, layer.bias = at + layer.inputs * layer.outputs;
        layer.activation = last ? Activation::None : Activation::Relu;
        at = layer.bias + layer.outputs;
        net.weights.resize(at, 0.0f);
        const std::uint32_t realIn = l == 0 ? inputs : hidden, realOut = last ? outputs : hidden;
        const float scale = std::sqrt(6.0f / float(realIn)); // (He, uniform)
        for (std::uint32_t i = 0; i < realIn; ++i) {
            for (std::uint32_t o = 0; o < realOut; ++o) { net.weights[layer.weights + i * layer.outputs + o] = uniform() * scale * (last ? 0.1f : 1.0f); }
        }
        net.layers.push_back(layer);
        width = layer.outputs;
    }
    return net;
}

void MlpForward(const Mlp& net, const float* in, float* out) {
    std::vector<float> a(in, in + net.inputs), b;
    a.resize(net.layers.empty() ? 0 : net.layers[0].inputs, 0.0f);
    for (const Linear& L : net.layers) {
        b.assign(net.weights.begin() + L.bias, net.weights.begin() + L.bias + L.outputs);
        for (std::uint32_t i = 0; i < L.inputs; ++i) {
            const float x = a[i];
            if (x == 0.0f) { continue; }
            const float* w = &net.weights[L.weights + i * L.outputs];
            for (std::uint32_t o = 0; o < L.outputs; ++o) { b[o] += x * w[o]; }
        }
        if (L.activation == Activation::Relu) { for (float& v : b) { v = std::max(v, 0.0f); } }
        std::swap(a, b);
    }
    std::copy(a.begin(), a.begin() + net.outputs, out);
}

std::vector<Expr> MlpEvaluate(KernelContext& k, int buffer, const Mlp& net, std::span<const Expr> inputs) {
    std::vector<Expr> a(inputs.begin(), inputs.end());
    if (net.layers.empty()) { return {}; }
    a.resize(net.layers[0].inputs, Expr(0.0f));
    for (const Linear& L : net.layers) {
        std::vector<Expr> acc; // (4 outputs per Expr: weights rows are vec4-aligned)
        for (std::uint32_t o = 0; o < L.outputs; o += 4) { acc.push_back(k.Load(buffer, Bits(L.bias + o))); }
        for (std::uint32_t i = 0; i < L.inputs; ++i) {
            if (i >= a.size()) { break; }
            const Expr x = a[i].x();
            for (std::uint32_t o = 0; o < L.outputs; o += 4) { acc[o / 4] = acc[o / 4] + k.Load(buffer, Bits(L.weights + i * L.outputs + o)) * x; }
        }
        std::vector<Expr> next;
        for (const Expr& v : acc) {
            const Expr r = L.activation == Activation::Relu ? Max(v, Expr(0.0f)) : v;
            next.push_back(r.x()), next.push_back(r.y()), next.push_back(r.z()), next.push_back(r.w());
        }
        a = std::move(next);
    }
    a.resize(net.outputs);
    return a;
}

MlpTrainer::MlpTrainer(const Mlp& net, float lr) : learningRate(lr), m_m(net.weights.size(), 0.0f), m_v(net.weights.size(), 0.0f), m_grad(net.weights.size(), 0.0f) {}

float MlpTrainer::Step(Mlp& net, const float* in, const float* target, std::size_t count) {
    std::fill(m_grad.begin(), m_grad.end(), 0.0f);
    if (count == 0 || net.layers.empty()) { return 0.0f; }
    const std::size_t layers = net.layers.size();
    std::vector<std::vector<float>> act(layers + 1);
    std::vector<float> delta, prev;
    double loss = 0.0;
    for (std::size_t s = 0; s < count; ++s) {
        // forward, keeping each layer's output
        act[0].assign(in + s * net.inputs, in + (s + 1) * net.inputs);
        act[0].resize(net.layers[0].inputs, 0.0f);
        for (std::size_t l = 0; l < layers; ++l) {
            const Linear& L = net.layers[l];
            auto& y = act[l + 1];
            y.assign(net.weights.begin() + L.bias, net.weights.begin() + L.bias + L.outputs);
            for (std::uint32_t i = 0; i < L.inputs; ++i) {
                const float x = act[l][i];
                if (x == 0.0f) { continue; }
                const float* w = &net.weights[L.weights + i * L.outputs];
                for (std::uint32_t o = 0; o < L.outputs; ++o) { y[o] += x * w[o]; }
            }
            if (L.activation == Activation::Relu) { for (float& v : y) { v = std::max(v, 0.0f); } }
        }
        // the loss' gradient at the output (relative L2, the denominator held fixed)
        const auto& y = act[layers];
        delta.assign(net.layers.back().outputs, 0.0f);
        for (std::uint32_t o = 0; o < net.outputs; ++o) {
            const float t = target[s * net.outputs + o], d = y[o] - t, denom = y[o] * y[o] + 0.01f;
            loss += double(d * d / denom);
            delta[o] = 2.0f * d / denom / float(count * net.outputs);
        }
        // backward
        for (std::size_t l = layers; l-- > 0;) {
            const Linear& L = net.layers[l];
            if (L.activation == Activation::Relu) { for (std::uint32_t o = 0; o < L.outputs; ++o) { if (act[l + 1][o] <= 0.0f) { delta[o] = 0.0f; } } }
            for (std::uint32_t o = 0; o < L.outputs; ++o) { m_grad[L.bias + o] += delta[o]; }
            prev.assign(L.inputs, 0.0f);
            for (std::uint32_t i = 0; i < L.inputs; ++i) {
                const float x = act[l][i];
                float* g = &m_grad[L.weights + i * L.outputs];
                const float* w = &net.weights[L.weights + i * L.outputs];
                float back = 0.0f;
                for (std::uint32_t o = 0; o < L.outputs; ++o) { g[o] += x * delta[o], back += w[o] * delta[o]; }
                prev[i] = back;
            }
            std::swap(delta, prev);
        }
    }
    // Adam
    ++m_step;
    const float b1 = 0.9f, b2 = 0.99f, eps = 1e-8f;
    const float c1 = 1.0f / (1.0f - std::pow(b1, float(m_step))), c2 = 1.0f / (1.0f - std::pow(b2, float(m_step)));
    for (std::size_t i = 0; i < net.weights.size(); ++i) {
        m_m[i] = b1 * m_m[i] + (1 - b1) * m_grad[i];
        m_v[i] = b2 * m_v[i] + (1 - b2) * m_grad[i] * m_grad[i];
        net.weights[i] -= learningRate * ((m_m[i] * c1) / (std::sqrt(m_v[i] * c2) + eps) + weightDecay * net.weights[i]);
    }
    return float(loss / double(count * net.outputs));
}

MlpGpuTrainer::MlpGpuTrainer(std::string name, const Mlp& net, std::uint32_t batch) : m_name(std::move(name)), m_net(net), m_batch(std::max<std::uint32_t>(batch, 1)) {
    m_initial.assign(net.weights.size() + 4, 0u); // (+4: where threads past the end write)
    for (std::size_t i = 0; i < net.weights.size(); ++i) { m_initial[i] = std::bit_cast<std::uint32_t>(net.weights[i]); }
}

void MlpGpuTrainer::SetSamples(std::vector<float> inputs, std::vector<float> targets) {
    const std::uint32_t nIn = Pad4(m_net.inputs);
    m_count = m_net.inputs ? std::uint32_t(inputs.size() / m_net.inputs) : 0;
    m_count = std::min<std::uint32_t>(m_count, std::uint32_t(targets.size() / std::max<std::uint32_t>(m_net.outputs, 1)));
    m_inputs.assign(std::size_t(std::max<std::uint32_t>(m_count, 1)) * nIn, 0u), m_targets.assign(std::size_t(std::max<std::uint32_t>(m_count, 1)) * 4, 0u);
    for (std::uint32_t s = 0; s < m_count; ++s) { // (rows padded to vec4s: one Load each)
        for (std::uint32_t i = 0; i < m_net.inputs; ++i) { m_inputs[std::size_t(s) * nIn + i] = std::bit_cast<std::uint32_t>(inputs[std::size_t(s) * m_net.inputs + i]); }
        for (std::uint32_t o = 0; o < m_net.outputs && o < 4; ++o) { m_targets[std::size_t(s) * 4 + o] = std::bit_cast<std::uint32_t>(targets[std::size_t(s) * m_net.outputs + o]); }
    }
    ++m_samplesVersion;
}

StorageBuffer MlpGpuTrainer::Weights(FrameBuilder& f) {
    const std::uint32_t words = std::uint32_t(m_initial.size());
    if (!m_uploaded) { m_uploaded = true; return f.Storage(m_name + " weights", words, m_initial, 1); }
    return f.Storage(m_name + " weights", words, {}, 1);
}

Image MlpGpuTrainer::WeightsImage(FrameBuilder& f, StorageBuffer w) {
    const std::uint32_t pixels = (std::uint32_t(m_initial.size()) + 3) / 4;
    return f.Kernel(m_name + " weights image", {}, std::span<const StorageBuffer>(&w, 1), ImageDesc{pixels, 1, Format::RGBA32F}, [](KernelContext& k) {
        return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(4)));
    });
}

StorageBuffer MlpGpuTrainer::Record(FrameBuilder& f, int steps, bool sequential) {
    if (steps <= 0 || m_count == 0 || m_net.layers.empty()) { return Weights(f); }
    const std::uint32_t words = std::uint32_t(m_initial.size()), nIn = Pad4(m_net.inputs), B = m_batch;
    // scratch per batch sample: each layer's inputs, then its output gradients
    std::vector<std::uint32_t> inAt, deltaAt;
    std::uint32_t stride = 0;
    for (const Linear& L : m_net.layers) { inAt.push_back(stride), stride += L.inputs, deltaAt.push_back(stride), stride += L.outputs; }
    const StorageBuffer bufs[] = {Weights(f), f.Storage(m_name + " adam m", words), f.Storage(m_name + " adam v", words),
                                  f.Storage(m_name + " inputs", std::uint32_t(m_inputs.size()), m_inputs, m_samplesVersion),
                                  f.Storage(m_name + " targets", std::uint32_t(m_targets.size()), m_targets, m_samplesVersion),
                                  f.Storage(m_name + " scratch", (B + 1) * stride)}; // (+1 sample: threads past the end)
    const Mlp net = m_net; // (the layout; the kernels read the weights from buffer 0)
    const std::uint32_t count = m_count, outputs = m_net.outputs;
    for (int s = 0; s < steps; ++s) {
        ++m_step;
        const float stepF = float(m_step % 16777216u);
        // A: forward + backward, a thread per batch sample
        const std::uint32_t spare = std::uint32_t(net.weights.size()); // (the 4 spare words)
        f.Compute(m_name + " train A", B, 1, {}, bufs, [net, nIn, B, stride, inAt, deltaAt, count, outputs, stepF, sequential](KernelContext& k) {
            k.DisjointWrites(5);
            const Expr b = k.ThreadIndex();
            const Expr liveA = Less(ToFloat(b), Expr(float(B) - 0.5f));
            Expr sample = b;
            if (!sequential) { // a hash of (step, b) -> 0..count-1
                Expr x = IAdd(IMul(b, Bits(0x9E3779B9u)), IMul(ToInt(k.Uniform(stepF).x()), Bits(0x85EBCA6Bu)));
                x = IXor(x, IShr(x, Bits(16u))), x = IMul(x, Bits(0x7feb352du)), x = IXor(x, IShr(x, Bits(15u))), x = IMul(x, Bits(0x846ca68bu)), x = IXor(x, IShr(x, Bits(16u)));
                sample = IMod(x, ToInt(k.Uniform(float(count)).x()));
            } else {
                sample = IMod(b, ToInt(k.Uniform(float(count)).x()));
            }
            const Expr base = IMul(Select(liveA - 0.5f, b, Bits(B)), Bits(stride));
            std::vector<std::vector<Expr>> act(net.layers.size() + 1); // each layer's inputs (scalars)
            for (std::uint32_t i = 0; i < nIn; i += 4) {
                const Expr v = k.Load(3, IAdd(IMul(sample, Bits(nIn)), Bits(i)));
                act[0].push_back(v.x()), act[0].push_back(v.y()), act[0].push_back(v.z()), act[0].push_back(v.w());
            }
            act[0].resize(net.layers[0].inputs, Expr(0.0f));
            for (std::size_t l = 0; l < net.layers.size(); ++l) {
                const Linear& L = net.layers[l];
                for (std::uint32_t i = 0; i < L.inputs; i += 4) { // (store this layer's inputs)
                    k.Store(5, IAdd(base, Bits(inAt[l] + i)), Combine(act[l][i], act[l][i + 1], act[l][i + 2], act[l][i + 3]));
                }
                std::vector<Expr> acc;
                for (std::uint32_t o = 0; o < L.outputs; o += 4) { acc.push_back(k.Load(0, Bits(L.bias + o))); }
                for (std::uint32_t i = 0; i < L.inputs; ++i) {
                    for (std::uint32_t o = 0; o < L.outputs; o += 4) { acc[o / 4] = acc[o / 4] + k.Load(0, Bits(L.weights + i * L.outputs + o)) * act[l][i]; }
                }
                for (const Expr& v : acc) {
                    const Expr r = L.activation == Activation::Relu ? Max(v, Expr(0.0f)) : v;
                    act[l + 1].push_back(r.x()), act[l + 1].push_back(r.y()), act[l + 1].push_back(r.z()), act[l + 1].push_back(r.w());
                }
            }
            // the loss gradient at the output: relative L2, (y - t)^2 / (y^2 + 0.01) (y held fixed below), mean over B x outputs
            const Expr t = k.Load(4, IMul(sample, Bits(4)));
            const Expr target[4] = {t.x(), t.y(), t.z(), t.w()};
            std::vector<Expr> delta(net.layers.back().outputs, Expr(0.0f));
            for (std::uint32_t o = 0; o < outputs && o < 4; ++o) {
                const Expr y = act.back()[o], d = y - target[o];
                delta[o] = d * 2.0f / (y * y + 0.01f) * (1.0f / float(B * outputs));
            }
            Expr last = Expr(0.0f);
            for (std::size_t l = net.layers.size(); l-- > 0;) {
                const Linear& L = net.layers[l];
                if (L.activation == Activation::Relu) {
                    for (std::uint32_t o = 0; o < L.outputs; ++o) { delta[o] = delta[o] * Less(Expr(0.0f), act[l + 1][o]); }
                }
                for (std::uint32_t o = 0; o < L.outputs; o += 4) {
                    last = k.Store(5, IAdd(base, Bits(deltaAt[l] + o)), Combine(delta[o], delta[o + 1], delta[o + 2], delta[o + 3]));
                }
                if (l == 0) { break; }
                std::vector<Expr> prev(L.inputs, Expr(0.0f));
                for (std::uint32_t i = 0; i < L.inputs; ++i) {
                    Expr sum = Expr(0.0f);
                    for (std::uint32_t o = 0; o < L.outputs; o += 4) {
                        sum = sum + Dot4(k.Load(0, Bits(L.weights + i * L.outputs + o)), Combine(delta[o], delta[o + 1], delta[o + 2], delta[o + 3]));
                    }
                    prev[i] = sum;
                }
                delta = std::move(prev);
            }
            return last;
        });
        // B: per layer, the batch's gradient for 4 weights a thread, then fused AdamW
        const float c1 = 1.0f / (1.0f - std::pow(beta1, float(m_step))), c2 = 1.0f / (1.0f - std::pow(beta2, float(m_step)));
        for (std::size_t l = 0; l < net.layers.size(); ++l) {
            const Linear L = net.layers[l];
            const std::uint32_t quads = L.outputs / 4, rows = L.inputs + 1; // (the last row: the biases)
            const std::uint32_t aAt = inAt[l], dAt = deltaAt[l];
            const float lr = learningRate, wd = weightDecay, b1 = beta1, b2 = beta2, eps = epsilon;
            f.Compute(m_name + " train B" + std::to_string(l), rows * quads, 1, {}, bufs, [L, quads, rows, aAt, dAt, stride, B, lr, wd, b1, b2, eps, c1, c2, spare](KernelContext& k) {
                k.DisjointWrites(0), k.DisjointWrites(1), k.DisjointWrites(2);
                const Expr t = k.ThreadIndex();
                const Expr live = Less(ToFloat(t), Expr(float(rows * quads) - 0.5f));
                const Expr row = IDiv(t, Bits(quads)), quad = IMod(t, Bits(quads));
                const Expr isBias = Less(Expr(float(L.inputs) - 0.5f), ToFloat(row));
                const Expr word = Select(isBias - 0.5f, IAdd(Bits(L.bias), IMul(quad, Bits(4))), IAdd(IAdd(Bits(L.weights), IMul(row, Bits(L.outputs))), IMul(quad, Bits(4))));
                const Expr at = Select(live - 0.5f, word, Bits(spare));
                const Expr aOff = IAdd(Bits(aAt), Select(isBias - 0.5f, Bits(0u), row)), dOff = IAdd(Bits(dAt), IMul(quad, Bits(4)));
                const Expr grad = k.Loop(int(B), Expr(0.0f), [&](Expr s, Expr acc) {
                    const Expr base = IMul(ToInt(s), Bits(stride));
                    const Expr a = Select(isBias - 0.5f, Expr(1.0f), k.Load(5, IAdd(base, aOff)).x());
                    return acc + k.Load(5, IAdd(base, dOff)) * a;
                });
                const Expr u = k.Uniform({lr, wd, c1, c2});
                const Expr w = k.Load(0, at), m0 = k.Load(1, at), v0 = k.Load(2, at);
                const Expr m = m0 * b1 + grad * (1.0f - b1), v = v0 * b2 + grad * grad * (1.0f - b2);
                const Expr w1 = w - (m * u.z() / (Sqrt(v * u.w()) + eps) + w * u.y()) * u.x();
                k.Store(1, at, m), k.Store(2, at, v);
                return k.Store(0, at, w1);
            });
        }
    }
    return bufs[0];
}

void FrequencyEncode(std::span<const float> values, int octaves, std::vector<float>& out) {
    for (float v : values) {
        for (int k = 0; k < octaves; ++k) {
            const float a = std::ldexp(3.14159265f, k) * v;
            out.push_back(std::sin(a)), out.push_back(std::cos(a));
        }
        out.push_back(v);
    }
}

void FrequencyEncode(std::span<const Expr> values, int octaves, std::vector<Expr>& out) {
    for (const Expr& v : values) {
        for (int k = 0; k < octaves; ++k) {
            const Expr a = v.x() * std::ldexp(3.14159265f, k);
            out.push_back(Sin(a)), out.push_back(Cos(a));
        }
        out.push_back(v.x());
    }
}

} // namespace macro::gfx::lib
