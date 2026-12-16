#include "macro/gfx/lib/Nn.hpp"

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

Expr Activate(Expr x, Activation a) {
    switch (a) {
        case Activation::Relu: return Relu(x);
        case Activation::Silu: return Silu(x);
        case Activation::Gelu: return Gelu(x);
        case Activation::Tanh: return Tanh(x);
        case Activation::Sigmoid: return Sigmoid(x);
        case Activation::None: break;
    }
    return x;
}

void Dense(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
           std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add) {
    f.Compute(name, rows, layer.outputs / 4, {}, buffers, [&](KernelContext& k) {
        const Expr id = k.ThreadId();
        const Expr row = id.x(), o4 = IMul(id.y(), Bits(4));
        const Expr in = IAdd(Bits(inBase), IMul(row, Bits(inStride)));
        const Expr wcol = IAdd(Bits(layer.weights), o4);
        const std::uint32_t ow = layer.outputs;
        const Expr acc = k.Loop(int(layer.inputs / 4), k.Load(0, IAdd(Bits(layer.bias), o4)), [&](Expr i, Expr sum) {
            const Expr i4 = IMul(ToInt(i), Bits(4));
            const Expr x = k.Load(1, IAdd(in, i4));
            const Expr w0 = IAdd(wcol, IMul(i4, Bits(ow)));
            return sum + k.Load(0, w0) * x.x() + k.Load(0, IAdd(w0, Bits(ow))) * x.y() + k.Load(0, IAdd(w0, Bits(2 * ow))) * x.z() + k.Load(0, IAdd(w0, Bits(3 * ow))) * x.w();
        });
        const Expr at = IAdd(Bits(outBase), IAdd(IMul(row, Bits(outStride)), o4));
        Expr value = Activate(acc, layer.activation);
        if (add) { value = value + k.Load(2, at); }
        return k.Store(2, at, value);
    });
}

void LayerNorm(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::uint32_t width, std::span<const StorageBuffer> buffers, std::uint32_t gamma,
               std::uint32_t beta) {
    f.Compute(name, rows, 1, {}, buffers, [&](KernelContext& k) {
        const Expr base = IMul(k.ThreadId().x(), Bits(width));
        const Expr stats = k.Loop(int(width / 4), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) {
            const Expr x = k.Load(1, IAdd(base, IMul(ToInt(i), Bits(4))));
            return s + Combine(x.x() + x.y() + x.z() + x.w(), Dot4(x, x), Expr(0.0f), Expr(0.0f));
        });
        const Expr mean = stats.x() / float(width);
        const Expr inv = Expr(1.0f) / Sqrt(Max(stats.y() / float(width) - mean * mean, Expr(0.0f)) + 1e-5f);
        return k.Loop(int(width / 4), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr last) {
            const Expr i4 = IMul(ToInt(i), Bits(4));
            const Expr x = k.Load(1, IAdd(base, i4));
            const Expr y = (x - mean) * inv * k.Load(0, IAdd(Bits(gamma), i4)) + k.Load(0, IAdd(Bits(beta), i4));
            k.Store(2, IAdd(base, i4), y);
            return last + y * 0.0f;
        });
    });
}

} // namespace macro::gfx::lib
