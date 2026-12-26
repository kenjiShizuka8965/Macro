// NeDO on the GPU (Nedo.hpp). Network layout and maths follow nedo/nn/network.py and nedo/energy/kernels.py of the
// reference release (Apache-2.0); tools/nedo/convert.py lays the weights out as [inputs][outputs] (padded to 4).
#include <unordered_map>
#include "macro/gfx/lib/Math.hpp"
#include "macro/gfx/lib/Nn.hpp"
#include "macro/gfx/sim/Nedo.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>

namespace macro::gfx {

using namespace lib;

namespace {

constexpr std::uint32_t kWidth = 96;
constexpr std::uint32_t kParticle = 12; // words per particle: candidate xyz + inverse mass, velocity, step start
constexpr std::uint32_t kChunk = 64;    // vertices per partial sum

// Word offsets of each tensor in the weights (the order convert.py writes them).
struct Layout {
    std::uint32_t enc0W, enc0B, enc2W, enc2B, n1W, n1B, projW, projB, n2W, n2B, mlp0W, mlp0B, mlp2W, mlp2B, outW, outB, dir0W, dir0B, dir2W, dir2B, sc0W, sc0B, sc2W, sc2B, total;
};
constexpr Layout MakeLayout() {
    Layout l{};
    std::uint32_t at = 0;
    auto take = [&](std::uint32_t n) { const std::uint32_t a = at; at += n; return a; };
    l.enc0W = take(12 * 96), l.enc0B = take(96), l.enc2W = take(96 * 96), l.enc2B = take(96);
    l.n1W = take(96), l.n1B = take(96), l.projW = take(96 * 96), l.projB = take(96);
    l.n2W = take(96), l.n2B = take(96), l.mlp0W = take(96 * 384), l.mlp0B = take(384), l.mlp2W = take(384 * 96), l.mlp2B = take(96);
    l.outW = take(96), l.outB = take(96), l.dir0W = take(96 * 96), l.dir0B = take(96), l.dir2W = take(96 * 4), l.dir2B = take(4);
    l.sc0W = take(96 * 96), l.sc0B = take(96), l.sc2W = take(96 * 4), l.sc2B = take(4);
    l.total = at;
    return l;
}
constexpr Layout kL = MakeLayout();

Expr SoftClip(Expr v) { return lib::SoftClip(v, 10.0f); }
Expr F(std::uint32_t bits) { return Bits(bits); }

/// Scalars buffer words.
constexpr std::uint32_t kLogScale = 0, kRms = 4, kRawLog = 8, kPooled = 16, kScaleHidden = 16 + 96, kScalars = 16 + 192;

struct Net {
    std::uint32_t vertices = 0, maxDegree = 0, freeCount = 1;
    StorageBuffer weights, topology, gradient, lastGradient, lastUpdate, hidden, norm, scratch, wide, direction, scalars, partial;
    std::uint32_t nbrBase = 0; ///< vertex record words: [.., nbrStart, nbrCount, mass, free] at record + 4.. (topology)
    std::uint32_t recordWords = 8;
};

/// One network evaluation: gradient / history (buffers) -> direction (vertices x 4, update = exp(rawLog) * dir) and
/// the scalars' new log scale. Vertex records in `topology`: words 4, 5 = neighbour list start / count, 7 = free (1/0).
void RunNetwork(FrameBuilder& f, const std::string& name, const Net& n, bool fusedTail = false, std::uint8_t layers = 0) {
    const auto Dense = layers == 2 ? &lib::DenseMatrix : layers == 1 ? &lib::DenseTiled : &lib::Dense; // (same signature; the others fall back for other shapes)
    const std::uint32_t V = n.vertices, chunks = (V + kChunk - 1) / kChunk;
    // 1. Gradient scale: rms over the free vertices' components (two levels).
    {
        const StorageBuffer b[] = {n.gradient, n.topology, n.partial};
        f.Compute(name + ".rms partial", chunks, 1, {}, b, [&](KernelContext& k) {
            const Expr c = k.ThreadId().x();
            const Expr sum = k.Loop(int(kChunk), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) {
                const Expr v = IAdd(IMul(c, Bits(kChunk)), ToInt(i));
                const Expr g = Xyz(k.Load(0, IMul(v, Bits(4))));
                const Expr free = ToFloat(k.LoadWord(1, IAdd(IMul(v, Bits(n.recordWords)), Bits(7))).x());
                return s + Combine(Dot3(g, g) * free, Expr(0.0f), Expr(0.0f), Expr(0.0f));
            });
            return k.Store(2, IMul(c, Bits(4)), sum);
        });
        const StorageBuffer b2[] = {n.partial, n.scalars};
        f.Compute(name + ".rms", 1, 1, {}, b2, [&](KernelContext& k) {
            const Expr sum = k.Loop(int(chunks), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) { return s + k.Load(0, IMul(ToInt(i), Bits(4))); });
            const Expr rms = Max(Sqrt(sum.x() / float(std::max(n.freeCount, 1u) * 3u)), Expr(1e-30f));
            return k.Store(1, Bits(kRms), Combine(rms, Expr(0.0f), Expr(0.0f), Expr(0.0f)));
        });
    }
    // 2. Input encoder: features (9) -> 96 (SiLU) -> 96.
    {
        const StorageBuffer b[] = {n.weights, n.gradient, n.lastGradient, n.lastUpdate, n.topology, n.scalars, n.scratch};
        f.Compute(name + ".encode", V, kWidth / 4, {}, b, [&](KernelContext& k) {
            const Expr id = k.ThreadId();
            const Expr v = id.x(), o4 = IMul(id.y(), Bits(4));
            const Expr free = ToFloat(k.LoadWord(4, IAdd(IMul(v, Bits(n.recordWords)), Bits(7))).x());
            const Expr rms = k.Load(5, Bits(kRms)).x();
            const Expr scale = Exp(k.Load(5, Bits(kLogScale)));
            const Expr g = SoftClip(Xyz(k.Load(1, IMul(v, Bits(4)))) * free / rms);
            const Expr lg = SoftClip(Xyz(k.Load(2, IMul(v, Bits(4)))) * free / rms);
            const Expr lu = SoftClip(Xyz(k.Load(3, IMul(v, Bits(4)))) * free / Combine(scale.x(), scale.y(), scale.z(), Expr(1.0f)));
            const Expr feat[9] = {g.x(), g.y(), g.z(), lg.x(), lg.y(), lg.z(), lu.x(), lu.y(), lu.z()};
            Expr acc = k.Load(0, IAdd(Bits(kL.enc0B), o4));
            for (int i = 0; i < 9; ++i) { acc = acc + k.Load(0, IAdd(Bits(kL.enc0W + std::uint32_t(i) * kWidth), o4)) * feat[i]; }
            return k.Store(6, IAdd(IMul(v, Bits(kWidth)), o4), Silu(acc));
        });
        const StorageBuffer d[] = {n.weights, n.scratch, n.hidden};
        Dense(f, name + ".encode 2", V, std::span<const StorageBuffer>(d), 0, kWidth, 0, kWidth, Linear{kWidth, kWidth, kL.enc2W, kL.enc2B, Activation::None}, false);
    }
    // 3. Graph block: h += proj(mean over neighbours of LN1(h)); h += MLP(LN2(h)).
    const StorageBuffer hn[] = {n.weights, n.hidden, n.norm};
    LayerNorm(f, name + ".norm 1", V, kWidth, std::span<const StorageBuffer>(hn), kL.n1W, kL.n1B);
    {
        const StorageBuffer b[] = {n.norm, n.topology, n.scratch};
        f.Compute(name + ".neighbours", V, kWidth / 4, {}, b, [&](KernelContext& k) {
            const Expr id = k.ThreadId();
            const Expr v = id.x(), o4 = IMul(id.y(), Bits(4));
            const Expr rec = k.Load(1, IAdd(IMul(v, Bits(n.recordWords)), Bits(4)));
            const Expr start = rec.x(), count = ToFloat(rec.y());
            const Expr sum = k.Loop(int(std::max(n.maxDegree, 1u)), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) {
                const Expr j = k.LoadWord(1, IAdd(start, ToInt(i))).x();
                return s + k.Load(0, IAdd(IMul(j, Bits(kWidth)), o4)) * Less(i, count);
            });
            return k.Store(2, IAdd(IMul(v, Bits(kWidth)), o4), sum / Max(count, Expr(1.0f)));
        });
    }
    // From the projection to the direction head every step is per vertex: one kernel, 8 vertices per group of 64
    // threads, activations in workgroup memory (was 7 dispatches - each one a launch and a trip through global memory).
    if (fusedTail) {
        const StorageBuffer b[] = {n.weights, n.scratch, n.hidden, n.norm, n.direction};
        // 2 vertices per group, one float4 of each layer's outputs per thread (24 of each 32 threads busy): enough
        // groups to fill the GPU at a few hundred vertices (8 per group with 3 float4 each was slower: too few threads)
        constexpr std::uint32_t W = kWidth, R = 2, S = 0, H = W * R, N = 2 * W * R, U = 3 * W * R; // shared: 4 arrays of R rows x 96
        f.Compute(name + ".tail", (V + R - 1) / R * 64, 1, {}, b, [&](KernelContext& k) {
            k.Shared(4 * W * R);
            const int sh = KernelContext::kShared;
            const Expr x = k.ThreadId().x(), l = IAnd(x, Bits(63u));
            const Expr r = IShr(l, Bits(5u)), t = IAnd(l, Bits(31u));
            const Expr row = IAdd(IMul(IShr(x, Bits(6u)), Bits(R)), r);
            const Expr valid = Less(ToFloat(row), Expr(float(V)));
            const Expr rowW = IMul(row, Bits(W)), shRow = IMul(r, Bits(W));
            // this thread's float4 of the row: words 4t (t < 24; the other 8 threads get an index past everything:
            // their loads read 0, their stores are dropped)
            Expr o[1] = {Select(Less(ToFloat(t), Expr(23.5f)), IMul(t, Bits(4u)), Bits(0x00FFFF00u))};
            const auto drop = [&](Expr at) { return Select(valid, at, Bits(0xFFFFFFF0u)); }; // rows past V: dropped
            // in[r] (shared, 96 wide) x W (columns col .. col + 3 of a [in][ow] matrix at word w) + init
            const auto dense = [&](std::uint32_t in, std::uint32_t w, std::uint32_t ow, Expr col, Expr init) {
                return k.Loop(int(W / 4), init, [&](Expr i, Expr acc) {
                    const Expr i4 = IMul(ToInt(i), Bits(4u));
                    const Expr xv = k.Load(sh, IAdd(Bits(in), IAdd(shRow, i4)));
                    const Expr w0 = IAdd(Bits(w), IAdd(IMul(i4, Bits(ow)), col));
                    return acc + k.Load(0, w0) * xv.x() + k.Load(0, IAdd(w0, Bits(ow))) * xv.y() + k.Load(0, IAdd(w0, Bits(2 * ow))) * xv.z() + k.Load(0, IAdd(w0, Bits(3 * ow))) * xv.w();
                });
            };
            const auto layerNorm = [&](std::uint32_t from, std::uint32_t to, std::uint32_t gamma, std::uint32_t beta) {
                const Expr stats = k.Loop(int(W / 4), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr st) {
                    const Expr xv = k.Load(sh, IAdd(Bits(from), IAdd(shRow, IMul(ToInt(i), Bits(4u)))));
                    return st + Combine(xv.x() + xv.y() + xv.z() + xv.w(), Dot4(xv, xv), Expr(0.0f), Expr(0.0f));
                });
                const Expr mean = stats.x() / float(W);
                const Expr inv = Expr(1.0f) / Sqrt(Max(stats.y() / float(W) - mean * mean, Expr(0.0f)) + 1e-5f);
                for (const Expr& oj : o) {
                    const Expr xv = k.Load(sh, IAdd(Bits(from), IAdd(shRow, oj)));
                    k.Store(sh, IAdd(Bits(to), IAdd(shRow, oj)), (xv - mean) * inv * k.Load(0, IAdd(Bits(gamma), oj)) + k.Load(0, IAdd(Bits(beta), oj)));
                }
            };
            for (const Expr& oj : o) { // the neighbour means (projection input) and the hidden state
                k.Store(sh, IAdd(Bits(S), IAdd(shRow, oj)), k.Load(1, IAdd(rowW, oj)));
                k.Store(sh, IAdd(Bits(H), IAdd(shRow, oj)), k.Load(2, IAdd(rowW, oj)));
            }
            Expr h[1];
            for (std::uint32_t j = 0; j < 1; ++j) { // h += proj(neighbour mean)
                h[j] = k.Load(sh, IAdd(Bits(H), IAdd(shRow, o[j]))) + dense(S, kL.projW, W, o[j], k.Load(0, IAdd(Bits(kL.projB), o[j])));
            }
            for (std::uint32_t j = 0; j < 1; ++j) { k.Store(sh, IAdd(Bits(H), IAdd(shRow, o[j])), h[j]); }
            layerNorm(H, N, kL.n2W, kL.n2B);
            Expr down[1];
            for (std::uint32_t j = 0; j < 1; ++j) { down[j] = k.Load(0, IAdd(Bits(kL.mlp2B), o[j])); }
            for (std::uint32_t c = 0; c < 4; ++c) { // MLP 96 -> 384 -> 96 in four 96-wide chunks of the hidden layer
                for (std::uint32_t j = 0; j < 1; ++j) {
                    const Expr col = IAdd(o[j], Bits(c * W));
                    k.Store(sh, IAdd(Bits(U), IAdd(shRow, o[j])), Activate(dense(N, kL.mlp0W, 4 * W, col, k.Load(0, IAdd(Bits(kL.mlp0B), col))), Activation::Gelu));
                }
                for (std::uint32_t j = 0; j < 1; ++j) { down[j] = dense(U, kL.mlp2W + c * W * W, W, o[j], down[j]); }
            }
            for (std::uint32_t j = 0; j < 1; ++j) {
                h[j] = h[j] + down[j];
                k.Store(sh, IAdd(Bits(H), IAdd(shRow, o[j])), h[j]);
                k.Store(2, drop(IAdd(rowW, o[j])), h[j]);
            }
            layerNorm(H, N, kL.outW, kL.outB);
            for (const Expr& oj : o) { k.Store(3, drop(IAdd(rowW, oj)), k.Load(sh, IAdd(Bits(N), IAdd(shRow, oj)))); } // (the scale head pools it)
            for (const Expr& oj : o) { k.Store(sh, IAdd(Bits(S), IAdd(shRow, oj)), Activate(dense(N, kL.dir0W, W, oj, k.Load(0, IAdd(Bits(kL.dir0B), oj))), Activation::Silu)); }
            // direction: tanh(W2 . silu(...)), 4 outputs per vertex - every thread computes it, the row's first stores it
            const Expr dir = Activate(dense(S, kL.dir2W, 4, Bits(0u), k.Load(0, Bits(kL.dir2B))), Activation::Tanh);
            return k.Store(4, Select(Less(ToFloat(t), Expr(0.5f)), drop(IMul(row, Bits(4u))), Bits(0xFFFFFFF0u)), dir); // (thread 0 of the row)
        });
    } else { // (the separate passes: NedoSettings::fusedTail off, for comparison)
        const StorageBuffer proj[] = {n.weights, n.scratch, n.hidden};
        Dense(f, name + ".projection", V, std::span<const StorageBuffer>(proj), 0, kWidth, 0, kWidth, Linear{kWidth, kWidth, kL.projW, kL.projB, Activation::None}, true);
        LayerNorm(f, name + ".norm 2", V, kWidth, std::span<const StorageBuffer>(hn), kL.n2W, kL.n2B);
        const StorageBuffer up[] = {n.weights, n.norm, n.wide}, down[] = {n.weights, n.wide, n.hidden};
        Dense(f, name + ".mlp up", V, std::span<const StorageBuffer>(up), 0, kWidth, 0, 4 * kWidth, Linear{kWidth, 4 * kWidth, kL.mlp0W, kL.mlp0B, Activation::Gelu}, false);
        Dense(f, name + ".mlp down", V, std::span<const StorageBuffer>(down), 0, 4 * kWidth, 0, kWidth, Linear{4 * kWidth, kWidth, kL.mlp2W, kL.mlp2B, Activation::None}, true);
        LayerNorm(f, name + ".output norm", V, kWidth, std::span<const StorageBuffer>(hn), kL.outW, kL.outB);
        // 4. Direction head: tanh(W2 silu(W1 o)).
        const StorageBuffer d1[] = {n.weights, n.norm, n.scratch}, d2[] = {n.weights, n.scratch, n.direction};
        Dense(f, name + ".direction 1", V, std::span<const StorageBuffer>(d1), 0, kWidth, 0, kWidth, Linear{kWidth, kWidth, kL.dir0W, kL.dir0B, Activation::Silu}, false);
        Dense(f, name + ".direction 2", V, std::span<const StorageBuffer>(d2), 0, kWidth, 0, 4, Linear{kWidth, 4, kL.dir2W, kL.dir2B, Activation::Tanh}, false);
    }
    // 5. Scale head on the mean over vertices of the output-normed hidden state: log scale += 2 tanh(x / 2) - 1.
    {
        const StorageBuffer b[] = {n.norm, n.partial};
        f.Compute(name + ".pool partial", chunks, kWidth / 4, {}, b, [&](KernelContext& k) {
            const Expr id = k.ThreadId();
            const Expr c = id.x(), o4 = IMul(id.y(), Bits(4));
            const Expr sum = k.Loop(int(kChunk), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) {
                const Expr v = IAdd(IMul(c, Bits(kChunk)), ToInt(i));
                return s + k.Load(0, IAdd(IMul(v, Bits(kWidth)), o4)); // (past the last vertex: out of range, 0)
            });
            return k.Store(1, IAdd(IMul(c, Bits(kWidth)), o4), sum);
        });
        const StorageBuffer b2[] = {n.partial, n.scalars};
        f.Compute(name + ".pool", 1, kWidth / 4, {}, b2, [&](KernelContext& k) {
            const Expr o4 = IMul(k.ThreadId().y(), Bits(4));
            const Expr sum = k.Loop(int(chunks), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr s) { return s + k.Load(0, IAdd(IMul(ToInt(i), Bits(kWidth)), o4)); });
            return k.Store(1, IAdd(Bits(kPooled), o4), sum / float(V));
        });
        const StorageBuffer s1[] = {n.weights, n.scalars, n.scalars};
        Dense(f, name + ".scale 1", 1, std::span<const StorageBuffer>(s1), kPooled, 0, kScaleHidden, 0, Linear{kWidth, kWidth, kL.sc0W, kL.sc0B, Activation::Silu}, false);
        const StorageBuffer s2[] = {n.weights, n.scalars};
        f.Compute(name + ".scale 2", 1, 1, {}, s2, [&](KernelContext& k) {
            const Expr acc = k.Loop(int(kWidth / 4), k.Load(0, Bits(kL.sc2B)), [&](Expr i, Expr sum) {
                const Expr i4 = IMul(ToInt(i), Bits(4));
                const Expr x = k.Load(1, IAdd(Bits(kScaleHidden), i4));
                const Expr w0 = IAdd(Bits(kL.sc2W), IMul(i4, Bits(4)));
                return sum + k.Load(0, w0) * x.x() + k.Load(0, IAdd(w0, Bits(4))) * x.y() + k.Load(0, IAdd(w0, Bits(8))) * x.z() + k.Load(0, IAdd(w0, Bits(12))) * x.w();
            });
            const Expr control = Tanh(acc * 0.5f) * 2.0f - 1.0f;
            const Expr raw = Max(k.Load(1, Bits(kLogScale)) + control, Expr(-20.0f));
            k.Store(1, Bits(kRawLog), raw);
            const float maxLog = std::log(0.5f * 0.85f * 0.02f); // (the reference: 0.5 * DAT gamma * query radius)
            return k.Store(1, Bits(kLogScale), Min(raw, Expr(maxLog)));
        });
    }
}

std::uint32_t U(float v) { return std::bit_cast<std::uint32_t>(v); }

} // namespace

bool NedoWeights::Parse(std::span<const std::byte> file, std::string* error) {
    std::uint32_t head[4] = {};
    if (file.size() < 16) { if (error) { *error = "too short"; } return false; }
    std::memcpy(head, file.data(), 16);
    if (std::memcmp(file.data(), "NEDO", 4) != 0 || head[1] != 1 || head[2] != kWidth || head[3] != kL.total || file.size() < 16 + std::size_t(head[3]) * 4) {
        if (error) { *error = "not a NeDO v1 width-96 weights file (tools/nedo/convert.py)"; }
        return false;
    }
    data.resize(head[3]);
    std::memcpy(data.data(), file.data() + 16, data.size() * 4);
    return true;
}

StorageBuffer SimulateNedo(FrameBuilder& f, NedoState& st, const XpbdBody& body, const NedoSettings& s, const NedoWeights& weights,
                           float frameDt, std::span<const std::pair<std::uint32_t, Vec3>> pins, std::span<const XpbdCollider> colliders) {
    std::uint32_t V = std::uint32_t(body.positions.size());
    if (body.gridWidth < 2 || V % std::uint32_t(body.gridWidth) != 0) { V = 0; } // NeDO needs a full grid (Cloth): nothing to solve
    const std::string& name = s.name;
    std::vector<std::uint32_t>& init = st.init;
    init.clear();
    if (st.frames == 0 && V > 0) {
        // Topology from the grid: triangles, hinges (pairs of triangles over an edge), neighbours, lumped masses.
        const int w = std::max(body.gridWidth, 2), h = int(V) / w;
        std::vector<std::array<std::uint32_t, 3>> tris;
        for (int z = 0; z + 1 < h; ++z) {
            for (int x = 0; x + 1 < w; ++x) {
                const std::uint32_t a = std::uint32_t(z * w + x), b = a + 1, c = a + std::uint32_t(w), d = c + 1;
                tris.push_back({a, c, b}), tris.push_back({b, c, d});
            }
        }
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::pair<std::uint32_t, std::uint32_t>>> edgeTris; // edge -> (tri, opposite)
        for (std::uint32_t t = 0; t < tris.size(); ++t) {
            for (int e = 0; e < 3; ++e) {
                std::uint32_t a = tris[t][std::size_t(e)], b = tris[t][std::size_t((e + 1) % 3)];
                if (a > b) { std::swap(a, b); }
                edgeTris[{a, b}].push_back({t, tris[t][std::size_t((e + 2) % 3)]});
            }
        }
        struct Hinge { std::uint32_t i, j, k, l; float weight; };
        std::vector<Hinge> hinges;
        std::vector<std::vector<std::uint32_t>> nbr(V), vf(V), vh(V);
        for (const auto& [e, list] : edgeTris) {
            nbr[e.first].push_back(e.second), nbr[e.second].push_back(e.first);
            if (list.size() == 2) {
                const float len = (body.positions[e.second] - body.positions[e.first]).Length();
                hinges.push_back({list[0].second, list[1].second, e.first, e.second, s.edgeKe * len});
            }
        }
        std::vector<float> area(tris.size()), mass(V, 0.0f);
        std::vector<std::array<float, 4>> dmInv(tris.size());
        for (std::uint32_t t = 0; t < tris.size(); ++t) {
            const Vec3 p0 = body.positions[tris[t][0]], e1 = body.positions[tris[t][1]] - p0, e2 = body.positions[tris[t][2]] - p0;
            const Vec3 cr = Cross(e1, e2);
            area[t] = 0.5f * cr.Length();
            const Vec3 b0 = e1.Normalized(), b1 = Cross(cr.Normalized(), b0).Normalized();
            const float d00 = Dot(b0, e1), d01 = Dot(b0, e2), d10 = Dot(b1, e1), d11 = Dot(b1, e2); // dm = [b0; b1] [e1 e2]
            const float raw = d00 * d11 - d01 * d10, det = std::fabs(raw) < 1e-12f ? (raw < 0 ? -1e-12f : 1e-12f) : raw; // (degenerate rest triangle)
            dmInv[t] = {d11 / det, -d01 / det, -d10 / det, d00 / det}; // [00 01; 10 11]
            for (int c = 0; c < 3; ++c) { mass[tris[t][std::size_t(c)]] += area[t] / 3.0f * s.density; vf[tris[t][std::size_t(c)]].push_back(t * 3 + std::uint32_t(c)); }
        }
        for (std::uint32_t hI = 0; hI < hinges.size(); ++hI) {
            const Hinge& hh = hinges[hI];
            vh[hh.i].push_back(hI * 4), vh[hh.j].push_back(hI * 4 + 1), vh[hh.k].push_back(hI * 4 + 2), vh[hh.l].push_back(hI * 4 + 3);
        }
        st.vertices = V, st.faces = std::uint32_t(tris.size()), st.hinges = std::uint32_t(hinges.size());
        const std::uint32_t faceBase = V * 8, hingeBase = faceBase + st.faces * 8, listBase = hingeBase + st.hinges * 8;
        auto& T = st.topology;
        T.assign(listBase, 0);
        st.freeCount = 0;
        std::uint32_t maxF = 0, maxH = 0, maxN = 0;
        for (std::uint32_t v = 0; v < V; ++v) {
            const bool free = v >= body.inverseMass.size() || body.inverseMass[v] > 0;
            st.freeCount += free;
            auto list = [&](const std::vector<std::uint32_t>& l, std::uint32_t slot) {
                T[v * 8 + slot] = std::uint32_t(T.size()), T[v * 8 + slot + 1] = std::uint32_t(l.size());
                T.insert(T.end(), l.begin(), l.end());
            };
            list(vf[v], 0), list(vh[v], 2), list(nbr[v], 4);
            T[v * 8 + 6] = U(std::max(mass[v], 1e-8f)), T[v * 8 + 7] = free ? 1u : 0u;
            maxF = std::max<std::uint32_t>(maxF, std::uint32_t(vf[v].size())), maxH = std::max<std::uint32_t>(maxH, std::uint32_t(vh[v].size()));
            maxN = std::max<std::uint32_t>(maxN, std::uint32_t(nbr[v].size()));
        }
        for (std::uint32_t t = 0; t < st.faces; ++t) {
            const std::uint32_t words[8] = {tris[t][0], tris[t][1], tris[t][2], U(area[t]), U(dmInv[t][0]), U(dmInv[t][2]), U(dmInv[t][1]), U(dmInv[t][3])};
            std::copy(std::begin(words), std::end(words), T.begin() + faceBase + t * 8); // (dm00, dm10, dm01, dm11)
        }
        for (std::uint32_t hI = 0; hI < st.hinges; ++hI) {
            const Hinge& hh = hinges[hI];
            const std::uint32_t words[8] = {hh.i, hh.j, hh.k, hh.l, U(hh.weight), 0, 0, 0};
            std::copy(std::begin(words), std::end(words), T.begin() + hingeBase + hI * 8);
        }
        T.push_back(maxF), T.push_back(maxH), T.push_back(maxN), T.push_back(faceBase); // (trailer: read back on the CPU only)
        init.assign(std::size_t(V) * kParticle, 0);
        for (std::uint32_t v = 0; v < V; ++v) {
            const Vec3 p = body.positions[v];
            const float im = T[v * 8 + 7] ? 1.0f : 0.0f;
            const float words[12] = {p.x, p.y, p.z, im, 0, 0, 0, 0, p.x, p.y, p.z, 0};
            for (int k = 0; k < 12; ++k) { init[std::size_t(v) * kParticle + std::size_t(k)] = U(words[k]); }
        }
    }
    const StorageBuffer particles = f.Storage(name + ".particles", std::max(V, 1u) * kParticle, init, 1);
    if (V == 0) { return particles; } // (frames not counted: the topology is built by the first call with vertices)
    ++st.frames;
    if (weights.data.size() != kL.total) { return particles; }
    const auto& T = st.topology;
    const std::uint32_t maxF = T[T.size() - 4], maxH = T[T.size() - 3], maxN = T[T.size() - 2], faceBase = T[T.size() - 1];
    const std::uint32_t hingeBase = faceBase + st.faces * 8;
    Net net;
    net.vertices = V, net.maxDegree = maxN, net.freeCount = st.freeCount;
    net.weights = f.Storage(name + ".weights", kL.total, std::span(reinterpret_cast<const std::uint32_t*>(weights.data.data()), weights.data.size()), 1);
    net.topology = f.Storage(name + ".topology", std::uint32_t(T.size()), T, 1);
    std::vector<std::uint32_t>& scalarInit = st.scalars;
    scalarInit.clear();
    if (st.frames == 1) { // log scale = log(initial scale 1e-4) on every axis
        scalarInit.assign(kScalars, 0);
        for (int a = 0; a < 3; ++a) { scalarInit[std::size_t(a)] = U(std::log(1e-4f)); }
    }
    net.scalars = f.Storage(name + ".scalars", kScalars, scalarInit, 1);
    net.gradient = f.Storage(name + ".gradient", V * 4), net.lastGradient = f.Storage(name + ".last gradient", V * 4), net.lastUpdate = f.Storage(name + ".last update", V * 4);
    net.hidden = f.Storage(name + ".hidden", V * kWidth), net.norm = f.Storage(name + ".norm", V * kWidth), net.scratch = f.Storage(name + ".scratch", V * kWidth);
    net.wide = f.Storage(name + ".wide", V * 4 * kWidth), net.direction = f.Storage(name + ".direction", V * 4);
    net.partial = f.Storage(name + ".partial", ((V + kChunk - 1) / kChunk) * kWidth);
    const StorageBuffer inertial = f.Storage(name + ".inertial", V * 4);
    // pins and colliders: uniforms (pins as a small buffer)
    std::vector<std::uint32_t>& pinWords = st.pins;
    // One pin per vertex (the last given wins): the pin step's threads each write their own particle
    std::vector<std::pair<std::uint32_t, Vec3>> unique;
    {
        std::unordered_map<std::uint32_t, std::size_t> at;
        for (const auto& p : pins) {
            const auto [it, added] = at.try_emplace(p.first, unique.size());
            if (added) { unique.push_back(p); } else { unique[it->second] = p; }
        }
    }
    pins = unique;
    pinWords.assign(std::max<std::size_t>(pins.size(), 1) * 4, 0xffffffffu);
    for (std::size_t i = 0; i < pins.size(); ++i) {
        pinWords[i * 4] = pins[i].first, pinWords[i * 4 + 1] = U(pins[i].second.x), pinWords[i * 4 + 2] = U(pins[i].second.y), pinWords[i * 4 + 3] = U(pins[i].second.z);
    }
    const StorageBuffer pinBuffer = f.Storage(name + ".pins", std::uint32_t(pinWords.size()), pinWords, st.frames);
    const std::size_t nc = std::min<std::size_t>(colliders.size(), 8);
    const float dt = s.dt;
    // Steps this frame (fixed dt, at most maxStepsPerFrame)
    st.accumulator = std::min(st.accumulator + std::clamp(frameDt, 0.0f, 0.25f), dt * float(std::max(s.maxStepsPerFrame, 1)));
    int steps = 0;
    while (st.accumulator >= dt) { st.accumulator -= dt, ++steps; }
    // Collision helpers (closest surface point + normal of each collider and the ground) for kernels.
    auto collide = [&](KernelContext& k, Expr x, auto&& each) {
        for (std::size_t c = 0; c < nc; ++c) {
            const XpbdCollider& col = colliders[c];
            const Expr a = k.Uniform({col.a.x, col.a.y, col.a.z, col.radius});
            Expr centre = Xyz(a);
            if (col.shape == XpbdCollider::Shape::Capsule) {
                const Expr b = k.Uniform({col.b.x, col.b.y, col.b.z, 0.0f});
                const Expr ab = Xyz(b) - centre;
                const Expr t = Clamp(Dot3(x - centre, ab) / Max(Dot3(ab, ab), Expr(1e-12f)), Expr(0.0f), Expr(1.0f));
                centre = centre + ab * t;
            }
            const Expr d = x - centre, len = Length3(d);
            each(d / len, len - a.w()); // normal, distance from the surface
        }
        if (s.groundY > -1e8f) { each(Combine(0.0f, 1.0f, 0.0f, 0.0f), x.y() - s.groundY); }
    };
    const StorageBuffer pb[] = {particles, inertial, pinBuffer};
    for (int step = 0; step < steps; ++step) {
        // predict: inertial = x + dt v (pins: their targets); the first candidate also takes one step of gravity
        f.Compute(name + ".predict", V, 1, {}, pb, [&](KernelContext& k) {
            const Expr v = k.ThreadId().x(), at = IMul(v, Bits(kParticle));
            const Expr p = k.Load(0, at), vel = k.Load(0, IAdd(at, Bits(4)));
            const Expr inert = Xyz(p) + Xyz(vel) * dt;
            Expr cand = inert - Combine(0.0f, s.gravity * dt * dt, 0.0f, 0.0f) * p.w();
            collide(k, cand, [&](Expr nrm, Expr dist) { cand = cand + nrm * Max(Expr(s.contactRadius) - dist, Expr(0.0f)); });
            k.Store(0, IAdd(at, Bits(8)), Xyz(p)); // step start
            k.Store(1, IMul(v, Bits(4)), inert);
            return k.Store(0, at, Combine(cand.x(), cand.y(), cand.z(), p.w()));
        });
        if (!pins.empty()) {
            f.Compute(name + ".pins", std::uint32_t(pins.size()), 1, {}, pb, [&](KernelContext& k) {
                k.DisjointWrites(0), k.DisjointWrites(1); // (one pin per vertex: deduplicated above)
                const Expr pin = k.Load(2, IMul(k.ThreadId().x(), Bits(4)));
                const Expr target = Combine(pin.y(), pin.z(), pin.w(), Expr(0.0f));
                k.Store(1, IMul(pin.x(), Bits(4)), target);
                k.Store(0, IAdd(IMul(pin.x(), Bits(kParticle)), Bits(8)), target);
                return k.Store(0, IMul(pin.x(), Bits(kParticle)), Combine(pin.y(), pin.z(), pin.w(), Expr(0.0f)));
            });
        }
        for (int it = 0; it < s.iterations; ++it) {
            // energy gradient per vertex (gathered: incident triangles and hinges)
            const StorageBuffer gb[] = {particles, inertial, net.topology, net.gradient};
            f.Compute(name + ".gradient", V, 1, {}, gb, [&](KernelContext& k) {
                const Expr v = k.ThreadId().x(), at = IMul(v, Bits(kParticle));
                const Expr p = k.Load(0, at), x = Xyz(p), start = Xyz(k.Load(0, IAdd(at, Bits(8))));
                const Expr rec = k.Load(2, IMul(v, Bits(8))), rec2 = k.Load(2, IAdd(IMul(v, Bits(8)), Bits(4)));
                const Expr mass = rec2.z();
                Expr g = (x - Xyz(k.Load(1, IMul(v, Bits(4))))) * (mass / (dt * dt)) + Combine(Expr(0.0f), mass * s.gravity, Expr(0.0f), Expr(0.0f));
                // stretching (reference: stretching())
                const float mu = s.triKe, bulk = s.triKa + s.triKe, slope = (bulk * (1e-10f - 1.0f) - mu) / 2e-10f;
                g = g + k.Loop(int(std::max(maxF, 1u)), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr sum) {
                    const Expr ref = k.LoadWord(2, IAdd(rec.x(), ToInt(i))).x();
                    const Expr valid = Less(i, ToFloat(rec.y()));
                    const Expr tri = ToInt(Floor((ToFloat(ref) + 0.5f) / 3.0f)), corner = ToFloat(ref) - ToFloat(tri) * 3.0f;
                    const Expr fb = IAdd(Bits(faceBase), IMul(tri, Bits(8)));
                    const Expr fi = k.Load(2, fb), dm = k.Load(2, IAdd(fb, Bits(4)));
                    const Expr x0 = Xyz(k.Load(0, IMul(fi.x(), Bits(kParticle)))), x1 = Xyz(k.Load(0, IMul(fi.y(), Bits(kParticle)))), x2 = Xyz(k.Load(0, IMul(fi.z(), Bits(kParticle))));
                    const Expr a = x1 - x0, b = x2 - x0, area = fi.w();
                    const Expr f0 = a * dm.x() + b * dm.y(), f1 = a * dm.z() + b * dm.w();
                    const Expr cr = Cross3(f0, f1), det = Dot3(cr, cr);
                    const Expr ratio = Sqrt(Max(det, Expr(1e-20f)));
                    const Expr deriv = Select(det - 1e-20f, (ratio - 1.0f) * bulk - mu, Expr(slope) * 2.0f * ratio) / (ratio * 2.0f);
                    const Expr p0 = (f0 * mu + Cross3(f1, cr) * deriv * 2.0f) * area, p1 = (f1 * mu + Cross3(cr, f0) * deriv * 2.0f) * area;
                    const Expr g1 = p0 * dm.x() + p1 * dm.z(), g2 = p0 * dm.y() + p1 * dm.w();
                    const Expr mine = Select(corner - 0.5f, Select(corner - 1.5f, g2, g1), (g1 + g2) * -1.0f);
                    return sum + mine * valid;
                });
                // bending (reference: bending())
                g = g + k.Loop(int(std::max(maxH, 1u)), Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr sum) {
                    const Expr ref = k.LoadWord(2, IAdd(rec.z(), ToInt(i))).x();
                    const Expr valid = Less(i, ToFloat(rec.w()));
                    const Expr hinge = IShr(ref, Bits(2)), slot = ToFloat(IAnd(ref, Bits(3)));
                    const Expr hb = IAdd(Bits(hingeBase), IMul(hinge, Bits(8)));
                    const Expr hi = k.Load(2, hb), weight = k.Load(2, IAdd(hb, Bits(4))).x();
                    const Expr x0 = Xyz(k.Load(0, IMul(hi.x(), Bits(kParticle)))), x1 = Xyz(k.Load(0, IMul(hi.y(), Bits(kParticle))));
                    const Expr x2 = Xyz(k.Load(0, IMul(hi.z(), Bits(kParticle)))), x3 = Xyz(k.Load(0, IMul(hi.w(), Bits(kParticle))));
                    const Expr a = x2 - x0, b = x3 - x0, c = x3 - x1, d = x2 - x1;
                    const Expr first = Cross3(a, b), second = Cross3(c, d), edge = x3 - x2;
                    const Expr al = Length3(first), bl = Length3(second), el = Length3(edge);
                    const Expr ok = Less(Expr(1e-6f), al) * Less(Expr(1e-6f), bl) * Less(Expr(1e-6f), el);
                    const Expr n1 = first / al, n2 = second / bl, tangent = edge / el;
                    const Expr cr = Cross3(n1, n2);
                    const Expr cosine = Dot3(n1, n2), sine = Dot3(tangent, cr);
                    const Expr angle = Atan2(sine, cosine);
                    const Expr scale = weight * angle / Max(cosine * cosine + sine * sine, Expr(1e-12f));
                    const Expr dc = sine * scale * -1.0f, ds = cosine * scale;
                    auto nd = [](Expr nrm, Expr len, Expr grad) { return (grad - nrm * Dot3(nrm, grad)) / len; };
                    const Expr gg1 = nd(n1, al, n2 * dc + Cross3(n2, tangent) * ds), gg2 = nd(n2, bl, n1 * dc + Cross3(tangent, n1) * ds), ge = nd(tangent, el, cr * ds);
                    const Expr ga = Cross3(b, gg1), gb2 = Cross3(gg1, a), gc = Cross3(d, gg2), gd = Cross3(gg2, c);
                    const Expr gi = (ga + gb2) * -1.0f, gj = (gc + gd) * -1.0f, gk = ga + gd - ge, gl = gb2 + gc + ge;
                    const Expr mine = Select(slot - 0.5f, Select(slot - 1.5f, Select(slot - 2.5f, gl, gk), gj), gi);
                    return sum + mine * (valid * ok);
                });
                // body contact (reference: contact_potential + friction_work) against the colliders and the ground
                collide(k, x, [&](Expr nrm, Expr dist) {
                    const float r = s.contactRadius;
                    const Expr pen = Max(Expr(r) - dist, Expr(0.0f));
                    const Expr load = pen * pen * (s.contactStiffness / r);
                    g = g - nrm * load;
                    const Expr rel = x - start, tangent = rel - nrm * Dot3(rel, nrm), tl = Length3(tangent);
                    const Expr ratio = Min(tl / s.frictionEps, Expr(1.0f));
                    const Expr deriv = load * s.friction * Select(tl - s.frictionEps, Expr(1.0f), ratio * (Expr(2.0f) - ratio));
                    g = g + tangent / tl * deriv * Less(Expr(0.0f), load);
                });
                return k.Store(3, IMul(v, Bits(4)), g * p.w()); // (pinned: 0)
            });
            RunNetwork(f, name, net, s.fusedTail, s.layers);
            // apply: candidate += exp(raw log scale) * direction, out of the colliders; history
            const StorageBuffer ab[] = {particles, net.direction, net.scalars, net.gradient, net.lastGradient, net.lastUpdate};
            f.Compute(name + ".apply", V, 1, {}, ab, [&](KernelContext& k) {
                const Expr v = k.ThreadId().x(), at = IMul(v, Bits(kParticle));
                const Expr p = k.Load(0, at), x = Xyz(p);
                Expr step4 = Exp(Min(k.Load(2, Bits(kRawLog)), Expr(4.0f))) * Xyz(k.Load(1, IMul(v, Bits(4)))) * p.w();
                step4 = step4 * Min(Expr(1.0f), Expr(s.maxIterationStep) / Length3(step4)); // (outside training: a capped step)
                Expr next = x + Combine(step4.x(), step4.y(), step4.z(), Expr(0.0f));
                collide(k, next, [&](Expr nrm, Expr dist) { next = next + nrm * Max(Expr(s.contactRadius * 0.5f) - dist, Expr(0.0f)); });
                next = Mix(x, next, p.w());
                next = Select(Less(Abs(next.x()) + Abs(next.y()) + Abs(next.z()), Expr(1e5f)), next, x); // (NaN / inf: stay)
                k.Store(5, IMul(v, Bits(4)), next - x);
                k.Store(4, IMul(v, Bits(4)), k.Load(3, IMul(v, Bits(4))));
                return k.Store(0, at, Combine(next.x(), next.y(), next.z(), p.w()));
            });
        }
        // strain limit: grid neighbours further apart than maxStretch x rest are pulled together (Jacobi: gather into a
        // scratch buffer, then copy back), split by inverse mass (a pinned neighbour does not move)
        const std::uint32_t gw = std::uint32_t(body.gridWidth), gh = V / gw;
        const float restX = (body.positions[1] - body.positions[0]).Length(), restY = (body.positions[gw] - body.positions[0]).Length();
        const StorageBuffer strain = f.Storage(name + ".strain", V * 4, {}, 1);
        for (int it = 0; it < s.strainIterations; ++it) {
            const StorageBuffer sb[] = {particles, strain};
            f.Compute(name + ".strain", V, 1, {}, sb, [&](KernelContext& k) {
                const Expr v = k.ThreadId().x(), at = IMul(v, Bits(kParticle));
                const Expr p = k.Load(0, at), x = Xyz(p);
                const Expr vf = ToFloat(v), row = Floor(vf / float(gw)), col = vf - row * float(gw);
                Expr corr = Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)), active = Expr(0.0f);
                const int dirs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
                for (const auto& d : dirs) {
                    const Expr valid = Less(Expr(-0.5f), col + float(d[0])) * Less(col + float(d[0]), Expr(float(gw) - 0.5f)) *
                                       Less(Expr(-0.5f), row + float(d[1])) * Less(row + float(d[1]), Expr(float(gh) - 0.5f));
                    const Expr n = IAdd(v, Bits(std::uint32_t(d[1] * int(gw) + d[0])));
                    const Expr pn = k.Load(0, IMul(n, Bits(kParticle)));
                    const Expr delta = Xyz(pn) - x;
                    const Expr len = Length3(delta);
                    const Expr excess = Max(len - (d[0] != 0 ? restX : restY) * s.maxStretch, Expr(0.0f));
                    const Expr share = p.w() / Max(p.w() + pn.w(), Expr(1e-6f));
                    corr = corr + delta / len * (excess * share * valid);
                    active = active + valid * Less(Expr(0.0f), excess);
                }
                Expr next = x + corr / Max(active, Expr(1.0f)); // averaged (Jacobi): summed corrections overshoot and grow
                next = Select(Less(Abs(next.x()) + Abs(next.y()) + Abs(next.z()), Expr(1e5f)), next, x);
                return k.Store(1, IMul(v, Bits(4)), Combine(next.x(), next.y(), next.z(), p.w()));
            });
            f.Compute(name + ".strain copy", V, 1, {}, sb, [&](KernelContext& k) {
                const Expr v = k.ThreadId().x();
                return k.Store(0, IMul(v, Bits(kParticle)), k.Load(1, IMul(v, Bits(4))));
            });
        }
        // finish: velocity from the step (capped)
        const StorageBuffer fb[] = {particles};
        f.Compute(name + ".finish", V, 1, {}, fb, [&](KernelContext& k) {
            const Expr at = IMul(k.ThreadId().x(), Bits(kParticle));
            const Expr raw = k.Load(0, at), start = k.Load(0, IAdd(at, Bits(8)));
            const Expr finite = Less(Abs(raw.x()) + Abs(raw.y()) + Abs(raw.z()), Expr(1e5f)); // (any kernel went to inf/NaN: back to the step start)
            const Expr p = Select(finite, raw, Combine(start.x(), start.y(), start.z(), raw.w()));
            k.Store(0, at, p);
            Expr vel = (Xyz(p) - Xyz(start)) / dt;
            vel = vel * Min(Expr(1.0f), Expr(std::max(s.maxSpeed, 0.1f)) / Length3(vel));
            vel = Select(Less(Abs(vel.x()) + Abs(vel.y()) + Abs(vel.z()), Expr(1e5f)), vel, Expr(0.0f));
            k.Store(0, IAdd(at, Bits(8)), Xyz(p));
            return k.Store(0, IAdd(at, Bits(4)), vel);
        });
    }
    return particles;
}

void NedoNetworkReference(FrameBuilder& f, const NedoWeights& weights, std::span<const Vec3> gradient, std::span<const Vec3> lastGradient,
                          std::span<const Vec3> lastUpdate, Vec3 logScale, std::span<const std::pair<std::uint32_t, std::uint32_t>> edges,
                          std::span<const std::uint32_t> pinned, StorageBuffer& updateOut, StorageBuffer& logScaleOut,
                          NedoReferenceScratch& scratch, const std::string& name) {
    const std::uint32_t V = std::uint32_t(gradient.size());
    std::vector<std::vector<std::uint32_t>> nbr(V);
    for (auto [a, b] : edges) { nbr[a].push_back(b), nbr[b].push_back(a); }
    std::vector<std::uint32_t> topo(V * 8, 0);
    Net net;
    net.vertices = V, net.freeCount = V - std::uint32_t(pinned.size());
    for (std::uint32_t v = 0; v < V; ++v) {
        topo[v * 8 + 4] = std::uint32_t(topo.size()), topo[v * 8 + 5] = std::uint32_t(nbr[v].size());
        topo.insert(topo.end(), nbr[v].begin(), nbr[v].end());
        topo[v * 8 + 7] = std::find(pinned.begin(), pinned.end(), v) == pinned.end() ? 1u : 0u;
        net.maxDegree = std::max<std::uint32_t>(net.maxDegree, std::uint32_t(nbr[v].size()));
    }
    auto vec4s = [&](std::span<const Vec3> vs) {
        std::vector<std::uint32_t> out(vs.size() * 4, 0);
        for (std::size_t i = 0; i < vs.size(); ++i) { out[i * 4] = U(vs[i].x), out[i * 4 + 1] = U(vs[i].y), out[i * 4 + 2] = U(vs[i].z); }
        return out;
    };
    std::vector<std::uint32_t> &g = scratch.gradient, &lg = scratch.lastGradient, &lu = scratch.lastUpdate, &sc = scratch.scalars; // (valid until EndFrame)
    g = vec4s(gradient), lg = vec4s(lastGradient), lu = vec4s(lastUpdate);
    sc.assign(kScalars, 0);
    sc[0] = U(logScale.x), sc[1] = U(logScale.y), sc[2] = U(logScale.z);
    std::vector<std::uint32_t>& topoKeep = scratch.topology;
    topoKeep = topo;
    net.weights = f.Storage(name + ".weights", kL.total, std::span(reinterpret_cast<const std::uint32_t*>(weights.data.data()), weights.data.size()), 1);
    net.topology = f.Storage(name + ".topology", std::uint32_t(topoKeep.size()), topoKeep, 1);
    net.gradient = f.Storage(name + ".gradient", V * 4, g, 1), net.lastGradient = f.Storage(name + ".lg", V * 4, lg, 1), net.lastUpdate = f.Storage(name + ".lu", V * 4, lu, 1);
    net.scalars = f.Storage(name + ".scalars", kScalars, sc, 1);
    net.hidden = f.Storage(name + ".hidden", V * kWidth), net.norm = f.Storage(name + ".norm", V * kWidth), net.scratch = f.Storage(name + ".scratch", V * kWidth);
    net.wide = f.Storage(name + ".wide", V * 4 * kWidth), net.direction = f.Storage(name + ".direction", V * 4);
    net.partial = f.Storage(name + ".partial", ((V + kChunk - 1) / kChunk) * kWidth);
    RunNetwork(f, name, net);
    const StorageBuffer ub = f.Storage(name + ".update", V * 4);
    const StorageBuffer b[] = {net.direction, net.scalars, ub};
    f.Compute(name + ".update", V, 1, {}, b, [&](KernelContext& k) {
        const Expr v = k.ThreadId().x();
        return k.Store(2, IMul(v, Bits(4)), Exp(k.Load(1, Bits(kRawLog))) * Xyz(k.Load(0, IMul(v, Bits(4)))));
    });
    updateOut = ub, logScaleOut = net.scalars;
}

} // namespace macro::gfx
