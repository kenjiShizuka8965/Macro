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

void DenseTiled(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add) {
    if (layer.inputs % 16 != 0 || layer.outputs % 16 != 0 || rows == 0) { Dense(f, name, rows, buffers, inBase, inStride, outBase, outStride, layer, add); return; }
    const std::uint32_t rowTiles = (rows + 15) / 16, outTiles = layer.outputs / 16, ow = layer.outputs;
    f.Compute(name, rowTiles * outTiles * 64, 1, {}, buffers, [&](KernelContext& k) {
        k.Shared(512); // [0, 256): activations, 16 rows x 16 inputs; [256, 512): weights, 16 inputs x 16 outputs
        const Expr x = k.ThreadId().x();
        const Expr l = IAnd(x, Bits(63u)), g = IShr(x, Bits(6u));
        const Expr rowTile = IDiv(g, Bits(outTiles)), outTile = IMod(g, Bits(outTiles));
        const Expr r = IShr(l, Bits(2u)), q4 = IMul(IAnd(l, Bits(3u)), Bits(4u)); // this thread: tile row r, outputs q4 .. q4 + 3
        const Expr row = IAdd(IMul(rowTile, Bits(16u)), r);
        const Expr o = IAdd(IMul(outTile, Bits(16u)), q4);
        const Expr inRow = IAdd(Bits(inBase), IMul(row, Bits(inStride)));
        const Expr tileAt = IAdd(IMul(r, Bits(16u)), q4); // where this thread stages its float4 of each tile
        const Expr acc = k.Loop(int(layer.inputs / 16), k.Load(0, IAdd(Bits(layer.bias), o)), [&](Expr c, Expr sum) {
            const Expr c16 = IMul(ToInt(c), Bits(16u));
            // stage: activations (row, inputs c16 + q4 ..) and weights (input c16 + r, outputs o ..)
            k.Store(KernelContext::kShared, tileAt, k.Load(1, IAdd(inRow, IAdd(c16, q4))));
            k.Store(KernelContext::kShared, IAdd(Bits(256u), tileAt), k.Load(0, IAdd(Bits(layer.weights), IAdd(IMul(IAdd(c16, r), Bits(ow)), o))));
            Expr s = sum;
            for (std::uint32_t m = 0; m < 4; ++m) { // 16 inputs: 4 float4 of the activation row
                const Expr xv = k.Load(KernelContext::kShared, IAdd(IMul(r, Bits(16u)), Bits(4 * m)));
                const Expr w = [&](std::uint32_t j) { return k.Load(KernelContext::kShared, IAdd(Bits(256u + (4 * m + j) * 16), q4)); }(0);
                s = s + w * xv.x() + k.Load(KernelContext::kShared, IAdd(Bits(256u + (4 * m + 1) * 16), q4)) * xv.y() +
                    k.Load(KernelContext::kShared, IAdd(Bits(256u + (4 * m + 2) * 16), q4)) * xv.z() + k.Load(KernelContext::kShared, IAdd(Bits(256u + (4 * m + 3) * 16), q4)) * xv.w();
            }
            return s;
        });
        const Expr at = IAdd(Bits(outBase), IAdd(IMul(row, Bits(outStride)), o));
        Expr value = Activate(acc, layer.activation);
        if (add) { value = value + k.Load(2, at); }
        // rows past the end (the last tile's padding): an index past any buffer - dropped
        return k.Store(2, Select(Less(ToFloat(row), Expr(float(rows))), at, Bits(0xFFFFFFF0u)), value);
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
