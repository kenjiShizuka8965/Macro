// gfx kernel library - the first two names: MatMul and PrefixScan (docs/research/gfx-kernel-library.md).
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

constexpr std::uint32_t kScanBlock = 2048; // words per block: two banks of it fit the shared-memory limit

/// Inclusive scan of one block (<= kScanBlock words) in shared memory: load strided, then Hillis-Steele
/// doubling inside a fixed Loop (barriers are automatic at each iteration). Each step reads bank A and
/// writes bank B, swapping per iteration - no thread ever reads a word another thread writes in the same
/// iteration (the race a single-buffer Hillis-Steele has). Word-at-a-time (LoadWord / StoreWord).
void ScanBlock(FrameBuilder& f, const std::string& label, std::uint32_t blockWords, std::uint32_t inBuf,
               std::uint32_t outBuf, std::uint32_t inBase, std::uint32_t outBase,
               std::span<const StorageBuffer> buffers) {
    std::uint32_t steps = 0;
    for (std::uint32_t d = 1; d < blockWords; d *= 2) { ++steps; }
    const std::uint32_t strided = (blockWords + 63) / 64; // words per thread (64 threads, word w = 64 j + lane)
    // Less compares floats, so integer indices are compared through ToFloat (exact below 2^24).
    const auto lessU = [](Expr a, std::uint32_t b) { return Less(ToFloat(a), Expr(float(b))); };
    f.Compute(label, 64, 1, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(2 * kScanBlock);
        const int sh = KernelContext::kShared;
        const Expr l = IAnd(kt.ThreadId().x(), Bits(63u));
        Expr last;
        for (std::uint32_t j = 0; j < strided; ++j) { // bank A = words [0, blockWords)
            const Expr w = IAdd(Bits(64u * j), l);
            last = kt.StoreWord(sh, w, kt.LoadWord(inBuf, Select(lessU(w, blockWords), IAdd(Bits(inBase), w), Bits(0xFFFFFFF0u))));
        }
        if (steps > 0) {
            kt.Loop(int(steps), Expr(0.0f), [&](Expr i, Expr acc) {
                const Expr odd = IAnd(ToInt(i), Bits(1u));
                const Expr rb = IMul(odd, Bits(kScanBlock)); // even step: read A, write B; odd: the reverse
                const Expr wb = IMul(ISub(Bits(1u), odd), Bits(kScanBlock));
                const Expr stride = IShl(Bits(1u), ToInt(i));
                for (std::uint32_t j = 0; j < strided; ++j) {
                    const Expr w = IAdd(Bits(64u * j), l);
                    const Expr has = Less(ToFloat(w), ToFloat(stride)); // positive: no left neighbour
                    const Expr here = kt.LoadWord(sh, IAdd(rb, w));
                    const Expr left = kt.LoadWord(sh, IAdd(rb, Select(has, w, ISub(w, stride))));
                    kt.StoreWord(sh, IAdd(wb, w), Select(has, here, here + left));
                }
                return acc;
            });
        }
        const std::uint32_t finalBank = steps % 2 == 1 ? kScanBlock : 0; // where the last step wrote
        for (std::uint32_t j = 0; j < strided; ++j) {
            const Expr w = IAdd(Bits(64u * j), l);
            last = kt.StoreWord(outBuf, Select(lessU(w, blockWords), IAdd(Bits(outBase), w), Bits(0xFFFFFFF0u)),
                                kt.LoadWord(sh, IAdd(Bits(finalBank), w)));
        }
        return last;
    });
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
    f.Compute(name + ".matrix", rowTiles * outTiles * 64, 1, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(C + 256);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), l = IAnd(x, Bits(63u)), g = IShr(x, Bits(6u));
        const Expr rowTile = IDiv(g, Bits(outTiles)), outTile = IMod(g, Bits(outTiles));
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
    const bool multi = words > kScanBlock;
    if (words == 0 || buffers.size() < (multi ? 3u : 2u)) {
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: prefix-scan needs words > 0 and %u buffers (words=%u buffers=%u)",
                  name.c_str(), multi ? 3u : 2u, words, unsigned(buffers.size()));
        return;
    }
    if (!multi) {
        ScanBlock(f, name + ".block", words, 0, 1, 0, 0, buffers);
        return;
    }
    // MultiBlock: scan each block in place into the output buffer, scan the per-block sums (buffer 2),
    // then every block > 0 adds the scanned carry of its predecessor.
    const std::uint32_t blocks = (words + kScanBlock - 1) / kScanBlock;
    if (blocks > kScanBlock) { // the carries are scanned as one block
        LogPrintf(LogLevel::Error, "[gfx.lib] %s: prefix-scan supports at most %u words (got %u)", name.c_str(), kScanBlock * kScanBlock, words);
        return;
    }
    for (std::uint32_t b = 0; b < blocks; ++b) {
        const std::uint32_t base = b * kScanBlock;
        ScanBlock(f, macro::Format("{}{}.block{}", name, "", b), std::min(kScanBlock, words - base), 0, 1, base, base, buffers);
    }
    // Block totals (the last word of each scanned block) into buffer 2, then scan them in place.
    f.Compute(name + ".sums", (blocks + 63) / 64 * 64, 1, {}, buffers, [&](KernelContext& kt) {
        const Expr i = kt.ThreadId().x();
        const Expr lastWord = Select(Less(ToFloat(i), Expr(float(blocks - 1))),
                                     ISub(IMul(IAdd(i, Bits(1u)), Bits(kScanBlock)), Bits(1u)), Bits(words - 1));
        return kt.StoreWord(2, Select(Less(ToFloat(i), Expr(float(blocks))), i, Bits(0xFFFFFFF0u)), kt.LoadWord(1, lastWord));
    });
    ScanBlock(f, name + ".carries", blocks, 2, 2, 0, 0, buffers);
    // 2D grid: one dimension of a dispatch is limited (about 512K threads), a 1M-word scan is not
    constexpr std::uint32_t kRow = 4096;
    f.Compute(name + ".fixup", std::min(kRow, (words + 63) / 64 * 64), (words + kRow - 1) / kRow, {}, buffers, [&](KernelContext& kt) {
        const Expr id = kt.ThreadId();
        const Expr i = IAdd(IMul(id.y(), Bits(kRow)), id.x());
        const Expr block = IDiv(i, Bits(kScanBlock));
        const Expr carry = Select(Less(Expr(0.5f), ToFloat(block)), kt.LoadWord(2, ISub(block, Bits(1u))), Expr(0.0f));
        return kt.StoreWord(1, Select(Less(ToFloat(i), Expr(float(words))), i, Bits(0xFFFFFFF0u)), kt.LoadWord(1, i) + carry);
    });
    (void)inPlace; // out == in is safe: each pass reads only words < i, or its own block's staged copy
}

} // namespace macro::gfx::lib
