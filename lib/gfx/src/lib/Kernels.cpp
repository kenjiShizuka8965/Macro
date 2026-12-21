// gfx kernel library - the first two names: MatMul and PrefixScan.
// The portable variants are the spec; the matrix-units MatMul (KernelContext::MatMulAcc, the cooperative-
// matrix path SpirvEmitter emits on Vulkan, MetalBackend reports on Apple-family >= 7) is checked against
// it in the gfx tests on every backend that has the capability. Modelled on lib/Nn.cpp's verified patterns:
// 64-thread groups, shared memory staged in words, fixed k.Loop (barriers automatic), no per-frame uniforms
// (shapes are compile-time, values live in the buffers).
#include "macro/gfx/lib/Kernels.hpp"

#include "macro/core/Log.hpp"
#include <algorithm>
#include "macro/core/Format.hpp"
#include "macro/core/SpinLock.hpp" // (wasm has no std::mutex)
#include <string>
#include <unordered_map>

namespace macro::gfx::lib {
namespace {

// ---- PrefixScan: reduce, scan the group totals, then each group rescans its block with its offset (3 dispatches,
// every group in parallel). A group = 64 threads x 16 contiguous words (4 float4 loads each) = 1024 words.
constexpr std::uint32_t kScanPerThread = 16, kScanGroupWords = 64 * kScanPerThread;
constexpr std::uint32_t kOob = 0xFFFFFFF0u; // an index past every buffer: loads give 0, stores are dropped

/// Inclusive scan of one value per thread across the 64 threads of a group (Hillis-Steele in workgroup memory,
/// two banks at word offset `at` (128 words), swapped per step so no thread reads a word written in the same step).
Expr GroupScan64(KernelContext& k, Expr lane, Expr value, std::uint32_t at) {
    const int sh = KernelContext::kShared;
    k.StoreWord(sh, IAdd(Bits(at), lane), value);
    k.Loop(6, Expr(0.0f), [&](Expr i, Expr acc) {
        const Expr odd = IAnd(ToInt(i), Bits(1u));
        const Expr rb = IAdd(Bits(at), IMul(odd, Bits(64u))), wb = IAdd(Bits(at), IMul(ISub(Bits(1u), odd), Bits(64u)));
        const Expr stride = IShl(Bits(1u), ToInt(i));
        const Expr none = Less(ToFloat(lane), ToFloat(stride)); // positive: no left neighbour at this distance
        const Expr here = k.LoadWord(sh, IAdd(rb, lane));
        const Expr left = k.LoadWord(sh, IAdd(rb, Select(none, lane, ISub(lane, stride))));
        k.StoreWord(sh, IAdd(wb, lane), Select(none, here, here + left));
        return acc;
    });
    return k.LoadWord(sh, IAdd(Bits(at), lane)); // 6 steps (even): the result is back in the first bank
}

/// The grid for `groups` groups of 64 threads: rows of up to 1024 groups (one side of a dispatch is capped).
void ScanGrid(std::uint32_t groups, std::uint32_t& w, std::uint32_t& h) {
    w = 64 * std::min(groups, 1024u), h = (groups + 1023) / 1024;
}

// ---- MatMul, portable: one thread per row x 4 output columns; no shared memory, always valid.
// Load/Store word indices are WORDS: a row of `a` is k words, its i-th float4 lives at words row*k + 4i.
void MatMulPortable(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
                    std::span<const StorageBuffer> buffers, bool add) {
    f.Compute(name, m, n / 4, {}, buffers, [&](KernelContext& kt) {
        const Expr id = kt.ThreadId();
        const Expr row = id.x(), col = IMul(id.y(), Bits(4u)); // col: word offset of this float4 inside a row
        const Expr aRow = IMul(row, Bits(k));
        const Expr cAt = IAdd(IMul(row, Bits(n)), col);
        const Expr acc = kt.Loop(int(k / 4), add ? kt.Load(2, cAt) : Expr(0.0f), [&](Expr i, Expr sum) {
            const Expr kk = IMul(ToInt(i), Bits(4u));
            const Expr a4 = kt.Load(0, IAdd(aRow, kk));        // a[row][kk .. kk+3]
            const Expr b0 = kt.Load(1, IAdd(IMul(kk, Bits(n)), col));
            const Expr b1 = kt.Load(1, IAdd(IMul(IAdd(kk, Bits(1u)), Bits(n)), col));
            const Expr b2 = kt.Load(1, IAdd(IMul(IAdd(kk, Bits(2u)), Bits(n)), col));
            const Expr b3 = kt.Load(1, IAdd(IMul(IAdd(kk, Bits(3u)), Bits(n)), col));
            return sum + b0 * a4.x() + b1 * a4.y() + b2 * a4.z() + b3 * a4.w(); // 4 columns at once
        });
        return kt.Store(2, cAt, acc);
    });
}

/// The selection SelectKernels resolved for this process's device (set once at boot; MatMul reads it).
KernelSelection g_selection;

} // namespace

void OverrideSelectionForTests(const KernelSelection& s) { g_selection = s; }

const KernelSelection& SelectKernels(Renderer& r) {
    static SpinLock mutex;
    static std::unordered_map<std::string, KernelSelection> cache;
    const GpuCapabilities caps = r.Capabilities();
    const std::string key = caps.device; // one device name per Renderer: the cache key
    LockGuard lock(mutex);
    const auto it = cache.find(key);
    if (it != cache.end()) { return it->second; }
    KernelSelection s;
    s.subgroupSize = caps.subgroupSize;
    if (caps.matrixUnits) {
        s.matMul = KernelSelection::MatMulKind::MatrixUnits;
        s.matMulHalf = caps.float16;
    }
    g_selection = s;
    LogPrintf(LogLevel::Info, "[gfx.lib] device %s: matmul %s%s, prefix-scan portable, subgroup size %u",
              key.c_str(), s.matMul == KernelSelection::MatMulKind::MatrixUnits ? "matrix-units" : "portable",
              s.matMulHalf ? "+f16" : "", s.subgroupSize);
    return cache.emplace(key, s).first->second;
}

void MatMul(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
            std::span<const StorageBuffer> buffers, bool half, bool add) {
    if (m == 0 || n == 0 || k == 0 || buffers.size() < 3) {
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: matmul needs m, n, k > 0 and 3 buffers (m=%u n=%u k=%u buffers=%u)",
                  name.c_str(), m, n, k, unsigned(buffers.size()));
        return;
    }
    if (k % 4 != 0 || n % 4 != 0) {
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: matmul k and n must be multiples of 4 (k=%u, n=%u)", name.c_str(), k, n);
        return;
    }
    if (g_selection.matMul != KernelSelection::MatMulKind::MatrixUnits || k % 16 != 0 || n % 16 != 0) {
        MatMulPortable(f, name + ".portable", m, n, k, buffers, add);
        return;
    }
    // Matrix units: per 64-thread group one 16x16 tile of C, inputs in chunks of 16 (the units' K) -
    // the DenseMatrixImpl staging (lib/Nn.cpp) with arbitrary a/b/c instead of a layer's fixed layout.
    const std::uint32_t rowTiles = (m + 15) / 16, outTiles = n / 16;
    constexpr std::uint32_t kc = 16, A = 0, B = kc * 16, C = 2 * kc * 16;
    // 2D grid (one dispatch side is capped near 512K threads): x = output tile x 64 threads, y = row tile
    f.Compute(name + ".matrix", outTiles * 64, rowTiles, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(C + 256);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), l = IAnd(x, Bits(63u));
        const Expr rowTile = kt.ThreadId().y(), outTile = IShr(x, Bits(6u));
        const Expr r = IShr(l, Bits(2u)), q4 = IMul(IAnd(l, Bits(3u)), Bits(4u));
        const Expr o = IAdd(IMul(outTile, Bits(16u)), q4), row = IAdd(IMul(rowTile, Bits(16u)), r);
        const Expr cAt = IAdd(Bits(C), IAdd(IMul(r, Bits(16u)), q4));
        const Expr rowOk = Less(ToFloat(row), Expr(float(m)));
        kt.Store(sh, cAt, add ? kt.Load(2, Select(rowOk, IAdd(IMul(row, Bits(n)), o), Bits(0xFFFFFFF0u))) : Expr(0.0f));
        for (std::uint32_t c = 0; c < k / kc; ++c) {
            { // stage A (16 rows x kc) and B (kc x 16): 256 words each = one float4 per thread (64 threads)
                const Expr ar = IShr(l, Bits(2u)), ac = IMul(IAnd(l, Bits(3u)), Bits(4u)); // kc / 4 = 4 float4 per row
                const Expr inRow = IAdd(IMul(rowTile, Bits(16u)), ar);
                kt.Store(sh, IAdd(Bits(A), IAdd(IMul(ar, Bits(kc)), ac)),
                         kt.Load(0, Select(Less(ToFloat(inRow), Expr(float(m))), IAdd(IMul(inRow, Bits(k)), IAdd(Bits(c * kc), ac)), Bits(0xFFFFFFF0u))));
                const Expr bk = IShr(l, Bits(2u)), bn = IMul(IAnd(l, Bits(3u)), Bits(4u));
                kt.Store(sh, IAdd(Bits(B), IAdd(IMul(bk, Bits(16u)), bn)),
                         kt.Load(1, IAdd(IMul(IAdd(Bits(c * kc), bk), Bits(n)), IAdd(IMul(outTile, Bits(16u)), bn))));
            }
            kt.MatMulAcc(A, B, C, kc, half);
        }
        const Expr at = IAdd(IMul(row, Bits(n)), o);
        return kt.Store(2, Select(rowOk, at, Bits(0xFFFFFFF0u)), kt.Load(sh, cAt));
    });
}

void PrefixScan(FrameBuilder& f, const std::string& name, std::uint32_t words,
                std::span<const StorageBuffer> buffers, bool inPlace) {
    const std::uint32_t groups = (words + kScanGroupWords - 1) / kScanGroupWords;
    if (words == 0 || buffers.size() < (groups > 1 ? 3u : 2u)) {
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: prefix-scan needs words > 0 and %u buffers (words=%u buffers=%u)",
                  name.c_str(), groups > 1 ? 3u : 2u, words, unsigned(buffers.size()));
        return;
    }
    const std::uint32_t chunk = (groups + 63) / 64; // group totals per thread in the carries pass
    if (chunk > std::uint32_t(kMaxLoopCount)) {
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: prefix-scan supports at most %u words (got %u)", name.c_str(),
                  std::uint32_t(kMaxLoopCount) * 64 * kScanGroupWords, words);
        return;
    }
    std::uint32_t gw = 0, gh = 0;
    ScanGrid(groups, gw, gh);
    // The 16 words of this thread, as 4 float4 loads (contiguous: one cache line or two per thread).
    const auto threadWords = [](KernelContext& k, Expr base, Expr (&v)[4]) {
        for (std::uint32_t q = 0; q < 4; ++q) { v[q] = k.Load(0, IAdd(base, Bits(4 * q))); }
    };
    const auto sum4 = [](Expr v) { return v.x() + v.y() + v.z() + v.w(); };
    if (groups > 1) {
        // 1. reduce: each group's total into buffer 2
        f.Compute(name + ".reduce", gw, gh, {}, buffers, [&](KernelContext& k) {
            k.Shared(128);
            const Expr t = k.ThreadIndex(), lane = IAnd(t, Bits(63u)), g = IShr(t, Bits(6u));
            Expr v[4];
            threadWords(k, IMul(t, Bits(kScanPerThread)), v);
            const Expr total = sum4(v[0]) + sum4(v[1]) + sum4(v[2]) + sum4(v[3]);
            const Expr scanned = GroupScan64(k, lane, total, 0);
            return k.StoreWord(2, Select(Less(Expr(62.5f), ToFloat(lane)), g, Bits(kOob)), scanned); // lane 63: the group total
        });
        // 2. carries: one group scans the totals in place (inclusive); each thread walks `chunk` of them
        f.Compute(name + ".carries", 64, 1, {}, buffers, [&](KernelContext& k) {
            k.Shared(128);
            const Expr lane = IAnd(k.ThreadIndex(), Bits(63u));
            const Expr first = IMul(lane, Bits(chunk));
            const Expr mine = k.Loop(int(chunk), Expr(0.0f), [&](Expr i, Expr acc) { return acc + k.LoadWord(2, IAdd(first, ToInt(i))); });
            const Expr before = GroupScan64(k, lane, mine, 0) - mine; // exclusive: the totals of the lanes to the left
            Expr last = k.Loop(int(chunk), before, [&](Expr i, Expr acc) {
                const Expr at = IAdd(first, ToInt(i));
                const Expr run = acc + k.LoadWord(2, at);
                k.StoreWord(2, Select(Less(ToFloat(at), Expr(float(groups))), at, Bits(kOob)), run);
                return run;
            });
            return k.StoreWord(2, Bits(kOob), last); // (keeps the loop's value live; dropped)
        });
    }
    // 3. each group rescans its block, starting from the carry of the groups before it
    f.Compute(name + (groups > 1 ? ".down" : ".block"), gw, gh, {}, buffers, [&](KernelContext& k) {
        k.Shared(128);
        const Expr t = k.ThreadIndex(), lane = IAnd(t, Bits(63u)), g = IShr(t, Bits(6u));
        const Expr base = IMul(t, Bits(kScanPerThread));
        Expr v[4];
        threadWords(k, base, v);
        const Expr total = sum4(v[0]) + sum4(v[1]) + sum4(v[2]) + sum4(v[3]);
        Expr run = GroupScan64(k, lane, total, 0) - total;
        if (groups > 1) { run = run + Select(Less(Expr(0.5f), ToFloat(g)), k.LoadWord(2, ISub(g, Bits(1u))), Expr(0.0f)); }
        Expr last;
        for (std::uint32_t q = 0; q < 4; ++q) {
            const Expr a = run + v[q].x(), b = a + v[q].y(), c = b + v[q].z(), d = c + v[q].w();
            const Expr at = IAdd(base, Bits(4 * q));
            // a float4 store when all 4 words are in range, else word by word (the tail of the last group)
            const Expr full = Less(ToFloat(at), Expr(float(words) - 3.5f));
            last = k.Store(1, Select(full, at, Bits(kOob)), Combine(a, b, c, d));
            const Expr parts[4] = {a, b, c, d};
            for (std::uint32_t e = 0; e < 4; ++e) {
                const Expr w = IAdd(at, Bits(e));
                const Expr tail = Less(Expr(0.5f), Less(ToFloat(w), Expr(float(words))) - full); // in range, not stored above
                last = k.StoreWord(1, Select(tail, w, Bits(kOob)), parts[e]);
            }
            run = d;
        }
        return last;
    });
    (void)inPlace; // out == in is safe: every thread reads its 16 words before writing them, and no others
}

} // namespace macro::gfx::lib
