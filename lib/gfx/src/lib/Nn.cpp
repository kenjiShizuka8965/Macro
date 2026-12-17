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
    // Enough rows to fill the GPU many times over (>= 4096 groups of 16; at 1536 the XTX and M1 were slower, the M5
    // 2.4x faster; at 6144: XTX 1.04x, M1 1.17x, M5 1.6x over Dense): register blocking - each thread 4 rows x 4 outputs
    // (64 rows x 16 outputs per group), input chunks unrolled when the graph is built (one accumulator per row), so
    // every value read from workgroup memory feeds 4x more multiply-adds.
    if (rowTiles * outTiles >= 4096 && layer.inputs <= 1024) {
        const std::uint32_t blocks = (rows + 63) / 64;
        f.Compute(name, blocks * outTiles * 64, 1, {}, buffers, [&](KernelContext& k) {
            k.Shared(1280); // [0, 1024): activations, 64 rows x 16 inputs; [1024, 1280): weights, 16 inputs x 16 outputs
            const int sh = KernelContext::kShared;
            const Expr x = k.ThreadId().x(), l = IAnd(x, Bits(63u)), g = IShr(x, Bits(6u));
            const Expr block = IDiv(g, Bits(outTiles)), outTile = IMod(g, Bits(outTiles));
            const Expr rb = IShr(l, Bits(2u)), q4 = IMul(IAnd(l, Bits(3u)), Bits(4u));
            const Expr o = IAdd(IMul(outTile, Bits(16u)), q4);
            Expr row[4], acc[4];
            for (std::uint32_t j = 0; j < 4; ++j) {
                row[j] = IAdd(IMul(block, Bits(64u)), IAdd(rb, Bits(16 * j)));
                acc[j] = k.Load(0, IAdd(Bits(layer.bias), o));
            }
            for (std::uint32_t c = 0; c < layer.inputs / 16; ++c) {
                for (std::uint32_t j = 0; j < 4; ++j) { // stage: 4 activation float4 (rows rb + 16j) and 1 weight float4
                    k.Store(sh, IAdd(IMul(IAdd(rb, Bits(16 * j)), Bits(16u)), q4), k.Load(1, IAdd(Bits(inBase), IAdd(IMul(row[j], Bits(inStride)), IAdd(Bits(16 * c), q4)))));
                }
                k.Store(sh, IAdd(Bits(1024u), IAdd(IMul(rb, Bits(16u)), q4)), k.Load(0, IAdd(Bits(layer.weights), IAdd(IMul(IAdd(Bits(16 * c), rb), Bits(ow)), o))));
                for (std::uint32_t m = 0; m < 4; ++m) {
                    Expr w[4];
                    for (std::uint32_t i = 0; i < 4; ++i) { w[i] = k.Load(sh, IAdd(Bits(1024u + (4 * m + i) * 16), q4)); }
                    for (std::uint32_t j = 0; j < 4; ++j) {
                        const Expr xv = k.Load(sh, IAdd(IMul(IAdd(rb, Bits(16 * j)), Bits(16u)), Bits(4 * m)));
                        acc[j] = acc[j] + w[0] * xv.x() + w[1] * xv.y() + w[2] * xv.z() + w[3] * xv.w();
                    }
                }
            }
            Expr last = Expr(0.0f);
            for (std::uint32_t j = 0; j < 4; ++j) {
                const Expr at = IAdd(Bits(outBase), IAdd(IMul(row[j], Bits(outStride)), o));
                Expr value = Activate(acc[j], layer.activation);
                if (add) { value = value + k.Load(2, at); }
                last = k.Store(2, Select(Less(ToFloat(row[j]), Expr(float(rows))), at, Bits(0xFFFFFFF0u)), value);
            }
            return last;
        });
        return;
    }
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

namespace {
void DenseMatrixImpl(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                     std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add, bool half) {
    std::uint32_t kc = 0; // input chunk: the largest multiple of 8 (16 with half inputs: the matrix units' K) up to 96 that divides the inputs
    for (std::uint32_t c = 96; c >= 8; c -= 8) { if (layer.inputs % c == 0 && (!half || c % 16 == 0)) { kc = c; break; } }
    if (half && kc == 0) { for (std::uint32_t c = 96; c >= 8; c -= 8) { if (layer.inputs % c == 0) { kc = c; break; } } }
    if (kc == 0 || layer.outputs % 16 != 0 || rows == 0) { Dense(f, name, rows, buffers, inBase, inStride, outBase, outStride, layer, add); return; }
    const std::uint32_t rowTiles = (rows + 15) / 16, outTiles = layer.outputs / 16, ow = layer.outputs, A = 0, B = kc * 16, C = 2 * kc * 16;
    f.Compute(name, rowTiles * outTiles * 64, 1, {}, buffers, [&](KernelContext& k) {
        k.Shared(C + 256);
        const int sh = KernelContext::kShared;
        const Expr x = k.ThreadId().x(), l = IAnd(x, Bits(63u)), g = IShr(x, Bits(6u));
        const Expr rowTile = IDiv(g, Bits(outTiles)), outTile = IMod(g, Bits(outTiles));
        const Expr r = IShr(l, Bits(2u)), q4 = IMul(IAnd(l, Bits(3u)), Bits(4u));
        const Expr o = IAdd(IMul(outTile, Bits(16u)), q4), row = IAdd(IMul(rowTile, Bits(16u)), r);
        const Expr cAt = IAdd(Bits(C), IAdd(IMul(r, Bits(16u)), q4));
        k.Store(sh, cAt, k.Load(0, IAdd(Bits(layer.bias), o))); // C starts at the bias
        for (std::uint32_t c = 0; c < layer.inputs / kc; ++c) {
            for (std::uint32_t i = 0; i < kc / 16; ++i) { // A: 16 rows x kc (kc * 4 float4); B: kc x 16 (kc * 4 float4) - 64 threads
                const Expr idx = IAdd(l, Bits(64 * i));
                const Expr ar = IDiv(idx, Bits(kc / 4)), ac = IMul(IMod(idx, Bits(kc / 4)), Bits(4u));
                const Expr inRow = IAdd(IMul(rowTile, Bits(16u)), ar);
                k.Store(sh, IAdd(Bits(A), IAdd(IMul(ar, Bits(kc)), ac)), k.Load(1, IAdd(Bits(inBase), IAdd(IMul(inRow, Bits(inStride)), IAdd(Bits(c * kc), ac)))));
                const Expr bk = IShr(idx, Bits(2u)), bn = IMul(IAnd(idx, Bits(3u)), Bits(4u));
                k.Store(sh, IAdd(Bits(B), IAdd(IMul(bk, Bits(16u)), bn)),
                        k.Load(0, IAdd(Bits(layer.weights), IAdd(IMul(IAdd(Bits(c * kc), bk), Bits(ow)), IAdd(IMul(outTile, Bits(16u)), bn)))));
            }
            k.MatMulAcc(A, B, C, kc, half);
        }
        const Expr at = IAdd(Bits(outBase), IAdd(IMul(row, Bits(outStride)), o));
        Expr value = Activate(k.Load(sh, cAt), layer.activation);
        if (add) { value = value + k.Load(2, at); }
        return k.Store(2, Select(Less(ToFloat(row), Expr(float(rows))), at, Bits(0xFFFFFFF0u)), value);
    });
}
} // namespace

void DenseMatrix(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                 std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add) {
    DenseMatrixImpl(f, name, rows, buffers, inBase, inStride, outBase, outStride, layer, add, false);
}
void DenseMatrixHalf(FrameBuilder& f, const std::string& name, std::uint32_t rows, std::span<const StorageBuffer> buffers, std::uint32_t inBase, std::uint32_t inStride,
                     std::uint32_t outBase, std::uint32_t outStride, const Linear& layer, bool add) {
    DenseMatrixImpl(f, name, rows, buffers, inBase, inStride, outBase, outStride, layer, add, true);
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
