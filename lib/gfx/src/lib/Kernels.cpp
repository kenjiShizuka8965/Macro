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
#include "macro/core/simd/Convert.hpp"
#include "macro/core/simd/Gemm.hpp"
#include "macro/core/JobSystem.hpp"
#include <vector>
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
/// With subgroup arithmetic (`sg` lanes, 8..64): each subgroup scans itself, its last lane leaves the subgroup's
/// total in workgroup memory, and every lane adds the totals of the subgroups before it (one barrier, not six).
Expr GroupScan64(KernelContext& k, Expr lane, Expr value, std::uint32_t at, std::uint32_t sg = 0) {
    const int sh = KernelContext::kShared;
    if (sg >= 8 && sg <= 64 && (sg & (sg - 1)) == 0) {
        const Expr inclusive = k.SubgroupAdd(Combine(value, value, value, value), false, true).x();
        std::uint32_t shift = 0;
        while ((1u << shift) < sg) { ++shift; }
        const Expr sub = IShr(lane, Bits(shift)), last = Less(Expr(float(sg) - 1.5f), ToFloat(IAnd(lane, Bits(sg - 1))));
        k.StoreWord(sh, Select(last, IAdd(Bits(at), sub), Bits(kOob)), inclusive);
        Expr before = Expr(0.0f);
        for (std::uint32_t g = 0; g + 1 < 64 / sg; ++g) { // (the last subgroup's total is never needed)
            before = before + Select(Less(Expr(float(g) + 0.5f), ToFloat(sub)), k.LoadWord(sh, Bits(at + g)), Expr(0.0f));
        }
        return inclusive + before;
    }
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

/// Tiled fp32 MatMul: a 64-thread group computes a 32x32 tile of C, each thread a 4x4 block held in registers across
/// a K chunk of 32. A and B chunks are staged in workgroup memory (A transposed, so a thread's 4 rows at one k are one
/// float4 load, as are B's 4 columns): per k, 2 shared float4 loads feed 16 multiply-adds. The 16 accumulators live in
/// workgroup memory between chunks (the kernel language's loops carry one float4), registers within one.
/// Shared words: A 32x32 at 0, B 32x32 at 1024, the accumulators (16 per thread) at 2048.
void MatMulTiled(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
                 std::span<const StorageBuffer> buffers, bool add) {
    constexpr std::uint32_t T = 32, As = 0, Bs = 1024, Cs = 2048;
    f.Compute(name, n / T * 64, m / T, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(3072);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), t = IAnd(x, Bits(63u));
        const Expr colTile = IShr(x, Bits(6u)), rowTile = kt.ThreadId().y();
        const Expr tr = IShr(t, Bits(3u)), tc = IAnd(t, Bits(7u));               // this thread's 4x4 block
        const Expr row0 = IAdd(IMul(rowTile, Bits(T)), IMul(tr, Bits(4u))), col0 = IAdd(IMul(colTile, Bits(T)), IMul(tc, Bits(4u)));
        const Expr myC = IAdd(Bits(Cs), IMul(t, Bits(16u)));
        for (std::uint32_t i = 0; i < 4; ++i) { // the accumulators start at 0 (or at C: add)
            kt.Store(sh, IAdd(myC, Bits(4 * i)), add ? kt.Load(2, IAdd(IMul(IAdd(row0, Bits(i)), Bits(n)), col0)) : Expr(0.0f));
        }
        // staging: thread t loads A row t/2 and B row t/2 of the chunk, 16 consecutive words each (4 float4 loads)
        const Expr sr = IShr(t, Bits(1u)), sc = IMul(IAnd(t, Bits(1u)), Bits(16u));
        const Expr aRow = IMul(IAdd(IMul(rowTile, Bits(T)), sr), Bits(k)), bCol = IAdd(IMul(colTile, Bits(T)), sc);
        kt.Loop(int(k / T), Expr(0.0f), [&](Expr chunk, Expr acc) {
            const Expr k0 = IMul(ToInt(chunk), Bits(T));
            for (std::uint32_t q = 0; q < 4; ++q) {
                const Expr av = kt.Load(0, IAdd(aRow, IAdd(k0, IAdd(sc, Bits(4 * q)))));
                const Expr kk = IAdd(sc, Bits(4 * q));                                   // A transposed: As[kk][row]
                kt.StoreWord(sh, IAdd(Bits(As), IAdd(IMul(kk, Bits(T)), sr)), av.x());
                kt.StoreWord(sh, IAdd(Bits(As), IAdd(IMul(IAdd(kk, Bits(1u)), Bits(T)), sr)), av.y());
                kt.StoreWord(sh, IAdd(Bits(As), IAdd(IMul(IAdd(kk, Bits(2u)), Bits(T)), sr)), av.z());
                kt.StoreWord(sh, IAdd(Bits(As), IAdd(IMul(IAdd(kk, Bits(3u)), Bits(T)), sr)), av.w());
                const Expr bv = kt.Load(1, IAdd(IMul(IAdd(k0, sr), Bits(n)), IAdd(bCol, Bits(4 * q))));
                kt.Store(sh, IAdd(Bits(Bs), IAdd(IMul(sr, Bits(T)), IAdd(sc, Bits(4 * q)))), bv);
            }
            Expr c[4];
            for (std::uint32_t i = 0; i < 4; ++i) { c[i] = kt.Load(sh, IAdd(myC, Bits(4 * i))); }
            for (std::uint32_t kk = 0; kk < T; ++kk) {
                const Expr a = kt.Load(sh, IAdd(Bits(As + kk * T), IMul(tr, Bits(4u))));  // rows tr*4 .. +3 at kk
                const Expr b = kt.Load(sh, IAdd(Bits(Bs + kk * T), IMul(tc, Bits(4u))));  // cols tc*4 .. +3 at kk
                c[0] = c[0] + b * a.x(), c[1] = c[1] + b * a.y(), c[2] = c[2] + b * a.z(), c[3] = c[3] + b * a.w();
            }
            for (std::uint32_t i = 0; i < 4; ++i) { kt.Store(sh, IAdd(myC, Bits(4 * i)), c[i]); }
            return acc;
        });
        Expr last;
        for (std::uint32_t i = 0; i < 4; ++i) {
            last = kt.Store(2, IAdd(IMul(IAdd(row0, Bits(i)), Bits(n)), col0), kt.Load(sh, IAdd(myC, Bits(4 * i))));
        }
        return last;
    });
}

/// fp32, M and N multiples of 64, K of 16: a 64x64 tile of C per 64-thread group, an 8x8 block per thread kept in
/// registers for the whole K loop (16 float4s carried by the loop: KernelContext::Loop with several accs). Per K chunk
/// of 16 the group stages A (transposed, 64 x 16) and B (16 x 64) in shared memory; each thread then reads 4 float4s
/// per k for 64 multiply-adds. Rows tr*4 .. +3 and 32 + tr*4 .. +3 (columns likewise): neighbouring threads read
/// neighbouring float4s.
void MatMulTiled64(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
                   std::span<const StorageBuffer> buffers, bool add) {
    constexpr std::uint32_t T = 64, KC = 16, As = 0, Bs = KC * T;
    f.Compute(name, n / T * 64, m / T, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(2 * KC * T);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), t = IAnd(x, Bits(63u));
        const Expr colTile = IShr(x, Bits(6u)), rowTile = kt.ThreadId().y();
        const Expr tr4 = IMul(IShr(t, Bits(3u)), Bits(4u)), tc4 = IMul(IAnd(t, Bits(7u)), Bits(4u));
        const Expr rowBase = IMul(rowTile, Bits(T)), colBase = IMul(colTile, Bits(T));
        auto cRow = [&](std::uint32_t i) { return IAdd(rowBase, IAdd(tr4, Bits(i < 4 ? i : 32 + i - 4))); };  // block row i (0..7)
        auto cCol = [&](std::uint32_t h) { return IAdd(colBase, IAdd(tc4, Bits(h ? 32u : 0u))); };              // float4 column h (0..1)
        std::vector<Expr> init(16);
        for (std::uint32_t i = 0; i < 8; ++i) {
            for (std::uint32_t h = 0; h < 2; ++h) { init[i * 2 + h] = add ? kt.Load(2, IAdd(IMul(cRow(i), Bits(n)), cCol(h))) : Expr(0.0f); }
        }
        // staging: thread t loads A row t (16 words = 4 float4s, stored transposed) and B rows t/4 .. (64 words per row:
        // thread t takes float4s t, t + 64, t + 128, t + 192 of the 256 in the chunk)
        const Expr aRow = IMul(IAdd(rowBase, t), Bits(k));
        const std::vector<Expr> c = kt.Loop(int(k / KC), init, [&](Expr chunk, const std::vector<Expr>& acc) {
            const Expr k0 = IMul(ToInt(chunk), Bits(KC));
            for (std::uint32_t q = 0; q < 4; ++q) {
                const Expr av = kt.Load(0, IAdd(aRow, IAdd(k0, Bits(4 * q))));
                for (std::uint32_t e = 0; e < 4; ++e) {
                    kt.StoreWord(sh, IAdd(Bits(As + (4 * q + e) * T), t), e == 0 ? av.x() : e == 1 ? av.y() : e == 2 ? av.z() : av.w());
                }
                const Expr f4 = IAdd(t, Bits(64 * q)), br = IShr(f4, Bits(4u)), bc = IMul(IAnd(f4, Bits(15u)), Bits(4u));
                kt.Store(sh, IAdd(Bits(Bs), IAdd(IMul(br, Bits(T)), bc)), kt.Load(1, IAdd(IMul(IAdd(k0, br), Bits(n)), IAdd(colBase, bc))));
            }
            std::vector<Expr> next = acc;
            for (std::uint32_t kk = 0; kk < KC; ++kk) {
                const Expr a0 = kt.Load(sh, IAdd(Bits(As + kk * T), tr4)), a1 = kt.Load(sh, IAdd(Bits(As + kk * T + 32), tr4));
                const Expr b0 = kt.Load(sh, IAdd(Bits(Bs + kk * T), tc4)), b1 = kt.Load(sh, IAdd(Bits(Bs + kk * T + 32), tc4));
                const Expr a[8] = {a0.x(), a0.y(), a0.z(), a0.w(), a1.x(), a1.y(), a1.z(), a1.w()};
                for (std::uint32_t i = 0; i < 8; ++i) { next[i * 2] = next[i * 2] + b0 * a[i], next[i * 2 + 1] = next[i * 2 + 1] + b1 * a[i]; }
            }
            return next;
        });
        Expr last;
        for (std::uint32_t i = 0; i < 8; ++i) {
            for (std::uint32_t h = 0; h < 2; ++h) { last = kt.Store(2, IAdd(IMul(cRow(i), Bits(n)), cCol(h)), c[i * 2 + h]); }
        }
        return last;
    });
}

/// fp32, M a multiple of 128, N of 64, K of 16: a 128x64 tile of C per 64-thread group, a 16x8 block per thread (32
/// float4 accumulators). Twice the work of Tiled64 per workgroup-memory read: per k a thread reads 4 float4s of A
/// and 2 of B (96 bytes) for 128 multiply-adds, where Tiled64 reads 64 bytes for 64 - on the 7900 XTX that kernel
/// is bound by workgroup-memory bandwidth (~40% of the FMA peak). Rows tr*4 + 32 j (j 0..3), columns as Tiled64.
void MatMulTiled128(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
                    std::span<const StorageBuffer> buffers, bool add) {
    constexpr std::uint32_t TM = 128, TN = 64, KC = 16, As = 0, Bs = KC * TM;
    f.Compute(name, n / TN * 64, m / TM, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(KC * TM + KC * TN);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), t = IAnd(x, Bits(63u));
        const Expr colTile = IShr(x, Bits(6u)), rowTile = kt.ThreadId().y();
        const Expr tr4 = IMul(IShr(t, Bits(3u)), Bits(4u)), tc4 = IMul(IAnd(t, Bits(7u)), Bits(4u));
        const Expr rowBase = IMul(rowTile, Bits(TM)), colBase = IMul(colTile, Bits(TN));
        auto cRow = [&](std::uint32_t i) { return IAdd(rowBase, IAdd(tr4, Bits(32u * (i / 4) + i % 4))); }; // block row i (0..15)
        auto cCol = [&](std::uint32_t h) { return IAdd(colBase, IAdd(tc4, Bits(h ? 32u : 0u))); };
        std::vector<Expr> init(32);
        for (std::uint32_t i = 0; i < 16; ++i) {
            for (std::uint32_t h = 0; h < 2; ++h) { init[i * 2 + h] = add ? kt.Load(2, IAdd(IMul(cRow(i), Bits(n)), cCol(h))) : Expr(0.0f); }
        }
        const std::vector<Expr> c = kt.Loop(int(k / KC), init, [&](Expr chunk, const std::vector<Expr>& acc) {
            const Expr k0 = IMul(ToInt(chunk), Bits(KC));
            for (std::uint32_t half = 0; half < 2; ++half) { // A rows t and t + 64, stored transposed
                const Expr row = IAdd(t, Bits(64u * half));
                const Expr aRow = IMul(IAdd(rowBase, row), Bits(k));
                for (std::uint32_t q = 0; q < 4; ++q) {
                    const Expr av = kt.Load(0, IAdd(aRow, IAdd(k0, Bits(4 * q))));
                    for (std::uint32_t e = 0; e < 4; ++e) {
                        kt.StoreWord(sh, IAdd(Bits(As + (4 * q + e) * TM), row), e == 0 ? av.x() : e == 1 ? av.y() : e == 2 ? av.z() : av.w());
                    }
                }
            }
            for (std::uint32_t q = 0; q < 4; ++q) { // B: 16 x 64, as Tiled64
                const Expr f4 = IAdd(t, Bits(64 * q)), br = IShr(f4, Bits(4u)), bc = IMul(IAnd(f4, Bits(15u)), Bits(4u));
                kt.Store(sh, IAdd(Bits(Bs), IAdd(IMul(br, Bits(TN)), bc)), kt.Load(1, IAdd(IMul(IAdd(k0, br), Bits(n)), IAdd(colBase, bc))));
            }
            std::vector<Expr> next = acc;
            for (std::uint32_t kk = 0; kk < KC; ++kk) {
                Expr a[16];
                for (std::uint32_t j = 0; j < 4; ++j) {
                    const Expr av = kt.Load(sh, IAdd(Bits(As + kk * TM + 32 * j), tr4));
                    a[4 * j] = av.x(), a[4 * j + 1] = av.y(), a[4 * j + 2] = av.z(), a[4 * j + 3] = av.w();
                }
                const Expr b0 = kt.Load(sh, IAdd(Bits(Bs + kk * TN), tc4)), b1 = kt.Load(sh, IAdd(Bits(Bs + kk * TN + 32), tc4));
                for (std::uint32_t i = 0; i < 16; ++i) { next[i * 2] = next[i * 2] + b0 * a[i], next[i * 2 + 1] = next[i * 2 + 1] + b1 * a[i]; }
            }
            return next;
        });
        Expr last;
        for (std::uint32_t i = 0; i < 16; ++i) {
            for (std::uint32_t h = 0; h < 2; ++h) { last = kt.Store(2, IAdd(IMul(cRow(i), Bits(n)), cCol(h)), c[i * 2 + h]); }
        }
        return last;
    });
}

/// Matrix units, M and N multiples of 64, K of 16: a 64x64 tile of C per 64-thread group as 4x4 MatMulTile tiles
/// (16x16 each) carried through the K loop, so matrix units keep them in their registers. Per K chunk of 16 the group
/// stages A (64 x 16, row-major: tile row i's block at 256 i) and B as four 16x16 blocks (column block j at 1024 + 256 j).
void MatMulMatrix64(FrameBuilder& f, const std::string& name, std::uint32_t m, std::uint32_t n, std::uint32_t k,
                    std::span<const StorageBuffer> buffers, bool half, bool add, std::uint32_t KC, bool prefetch = false) {
    // KC: the K chunk staged per round (16 or 32; 32 = two multiply-adds per tile per round, half the barriers).
    // prefetch: the next chunk's global loads are issued before this chunk's multiply-adds and carried in registers
    // (double buffering through registers: memory latency hides behind the matrix units; report F2).
    const std::uint32_t T = 64, As = 0, Bs = 64 * KC;
    f.Compute(name, n / T * 64, m / T, {}, buffers, [&](KernelContext& kt) {
        kt.Shared(128 * KC);
        const int sh = KernelContext::kShared;
        const Expr x = kt.ThreadId().x(), t = IAnd(x, Bits(63u));
        const Expr colBase = IMul(IShr(x, Bits(6u)), Bits(T)), rowBase = IMul(kt.ThreadId().y(), Bits(T));
        const Expr myRow = IShr(t, Bits(2u)), myCol = IMul(IAnd(t, Bits(3u)), Bits(4u)); // this thread's float4 in a tile
        auto cAt = [&](std::uint32_t i, std::uint32_t j) { return IAdd(IMul(IAdd(rowBase, IAdd(myRow, Bits(16 * i))), Bits(n)), IAdd(colBase, IAdd(myCol, Bits(16 * j)))); };
        const std::uint32_t perRow = KC / 4, Q = KC / 4; // float4s per A row; float4s of A (and of B) per thread per chunk
        // The chunk's float4s for this thread: global word indices (k0 = the chunk's first k) and shared destinations.
        auto aGlobal = [&](std::uint32_t q, Expr k0) {
            const Expr f4 = IAdd(t, Bits(64 * q));
            return IAdd(IMul(IAdd(rowBase, IDiv(f4, Bits(perRow))), Bits(k)), IAdd(k0, IMul(IMod(f4, Bits(perRow)), Bits(4u))));
        };
        auto aShared = [&](std::uint32_t q) {
            const Expr f4 = IAdd(t, Bits(64 * q));
            return IAdd(Bits(As), IAdd(IMul(IDiv(f4, Bits(perRow)), Bits(KC)), IMul(IMod(f4, Bits(perRow)), Bits(4u))));
        };
        auto bGlobal = [&](std::uint32_t q, Expr k0) {
            const Expr f4 = IAdd(t, Bits(64 * q));
            return IAdd(IMul(IAdd(k0, IShr(f4, Bits(4u))), Bits(n)), IAdd(colBase, IMul(IAnd(f4, Bits(15u)), Bits(4u))));
        };
        auto bShared = [&](std::uint32_t q) {
            const Expr f4 = IAdd(t, Bits(64 * q));
            const Expr br = IShr(f4, Bits(4u)), bc = IMul(IAnd(f4, Bits(15u)), Bits(4u));
            return IAdd(Bits(Bs), IAdd(IMul(IShr(bc, Bits(4u)), Bits(16 * KC)), IAdd(IMul(br, Bits(16u)), IAnd(bc, Bits(15u)))));
        };
        std::vector<Expr> init(16);
        for (std::uint32_t i = 0; i < 4; ++i) {
            for (std::uint32_t j = 0; j < 4; ++j) { init[i * 4 + j] = add ? kt.Load(2, cAt(i, j)) : Expr(0.0f); }
        }
        if (prefetch) { // carried: 16 accumulators, then chunk 0's Q A float4s and Q B float4s
            for (std::uint32_t q = 0; q < Q; ++q) { init.push_back(kt.Load(0, aGlobal(q, Bits(0u)))); }
            for (std::uint32_t q = 0; q < Q; ++q) { init.push_back(kt.Load(1, bGlobal(q, Bits(0u)))); }
        }
        const std::uint32_t chunks = k / KC;
        const std::vector<Expr> c = kt.Loop(int(chunks), init, [&](Expr chunk, const std::vector<Expr>& acc) {
            const Expr k0 = IMul(ToInt(chunk), Bits(KC));
            std::vector<Expr> next(16);
            if (prefetch) {
                for (std::uint32_t q = 0; q < Q; ++q) { kt.Store(sh, aShared(q), acc[16 + q]), kt.Store(sh, bShared(q), acc[16 + Q + q]); }
                // the next chunk (past the last one: an out-of-range index, loads give 0)
                const Expr more = Less(chunk, Expr(float(chunks) - 1.5f)), k1 = IAdd(k0, Bits(KC)); // (the loop index is a float)
                for (std::uint32_t q = 0; q < Q; ++q) { next.push_back(kt.Load(0, Select(more, aGlobal(q, k1), Bits(kOob)))); }
                for (std::uint32_t q = 0; q < Q; ++q) { next.push_back(kt.Load(1, Select(more, bGlobal(q, k1), Bits(kOob)))); }
            } else {
                for (std::uint32_t q = 0; q < Q; ++q) {
                    kt.Store(sh, aShared(q), kt.Load(0, aGlobal(q, k0)));
                    kt.Store(sh, bShared(q), kt.Load(1, bGlobal(q, k0)));
                }
            }
            for (std::uint32_t i = 0; i < 4; ++i) {
                for (std::uint32_t j = 0; j < 4; ++j) { next[i * 4 + j] = kt.MatMulTile(acc[i * 4 + j], As + 16 * KC * i, Bs + 16 * KC * j, KC, half); }
            }
            return next;
        });
        Expr last;
        for (std::uint32_t i = 0; i < 4; ++i) {
            for (std::uint32_t j = 0; j < 4; ++j) { last = kt.Store(2, cAt(i, j), c[i * 4 + j]); }
        }
        return last;
    });
}

/// Tests: the portable kernel even where the tiled one applies (A/B checks).
bool g_forcePortableMatMul = false;
bool g_forceTiled32 = false; ///< tests / A-B: the 32x32 shared-accumulator kernel where the 64x64 one applies
bool g_skipHost = false;      ///< a forced variant: not the software backend's native SGEMM either
bool g_forceMatrix = false;   ///< tests / A-B: the 16x16-per-group matrix-unit path for half inputs
bool g_forceMatrix64 = false; ///< tests / A-B: the register-tile matrix kernel (MatMulTile carries)
bool g_forceTiled128 = false; ///< A/B: the 128x64 fp32 kernel
bool g_forceMatrix64Prefetch = false; ///< A/B: Matrix64 with the next chunk's loads carried in registers (F2)
bool g_forceTensor = false;   ///< (tensor ops are the default where available; kept for the variant API)

/// The selection SelectKernels resolved for this process's device (set once at boot; MatMul reads it).
KernelSelection g_selection;

} // namespace

void OverrideSelectionForTests(const KernelSelection& s) { g_selection = s; }
void ForceMatMulVariantForTests(MatMulVariant v) {
    g_forcePortableMatMul = v == MatMulVariant::Portable, g_forceTiled32 = v == MatMulVariant::Tiled32, g_skipHost = v != MatMulVariant::Auto;
    g_forceMatrix = v == MatMulVariant::Matrix, g_forceMatrix64 = v == MatMulVariant::Matrix64, g_forceTiled128 = v == MatMulVariant::Tiled128;
    g_forceTensor = v == MatMulVariant::Tensor, g_forceMatrix64Prefetch = v == MatMulVariant::Matrix64Prefetch;
    g_forceMatrix64 = g_forceMatrix64 || g_forceMatrix64Prefetch;
}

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
    s.device = caps.device;
    if (caps.matrixUnits) {
        s.matMul = KernelSelection::MatMulKind::MatrixUnits;
        s.matMulHalf = caps.float16;
    }
    s.tensorOps = caps.tensorOps;
    g_selection = s;
    LogPrintf(LogLevel::Info, "[gfx.lib] device %s: matmul %s%s%s, prefix-scan %s, subgroup size %u",
              key.c_str(), s.matMul == KernelSelection::MatMulKind::MatrixUnits ? "matrix-units" : "portable",
              s.matMulHalf ? "+f16" : "", s.tensorOps ? " (fp16 on tensor ops)" : "", s.subgroupSize >= 8 ? "subgroup" : "portable", s.subgroupSize);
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
    if (f.HostComputeAvailable() && !g_forcePortableMatMul && !g_skipHost) { // the software backend: native SIMD SGEMM (core/simd/Gemm)
        f.HostCompute(name + ".sgemm", buffers.first(3), [m, n, k, add, half](std::span<const HostBuffer> b, IJobSystem* jobs) {
            if (b.size() < 3 || b[0].count < m * k || b[1].count < k * n || b[2].count < m * n) { return; }
            if (!half) {
                macro::Sgemm(int(m), int(n), int(k), b[0].Floats(), int(k), b[1].Floats(), int(n), b[2].Floats(), int(n), add, jobs);
                return;
            }
            // fp16 inputs (the matrix-unit contract): round A and B through fp16 first, fp32 accumulation
            std::vector<std::uint16_t> h(std::max(m * k, k * n));
            std::vector<float> a(m * k), bb(k * n);
            macro::F32ToF16(b[0].Floats(), h.data(), m * k), macro::F16ToF32(h.data(), a.data(), m * k);
            macro::F32ToF16(b[1].Floats(), h.data(), k * n), macro::F16ToF32(h.data(), bb.data(), k * n);
            macro::Sgemm(int(m), int(n), int(k), a.data(), int(k), bb.data(), int(n), b[2].Floats(), int(n), add, jobs);
        });
        return;
    }
    // Metal 4 tensor ops (CI M5, 2048^3: fp32 2833 vs 1814 GFLOPS for tiled64 and half the energy): every MatMul that
    // fits goes there. The fp16 contract converts A and B to packed fp16 first (one pass each) - the neural
    // accelerators take 16-bit inputs - then multiplies with fp32 accumulation.
    const bool tensorVariantOk = !(g_forcePortableMatMul || g_forceTiled32 || g_forceMatrix || g_forceMatrix64 || g_forceTiled128);
    if (g_selection.tensorOps && m % 64 == 0 && n % 32 == 0 && k % 32 == 0 && tensorVariantOk) {
        std::vector<StorageBuffer> bufs(buffers.begin(), buffers.begin() + 3);
        if (half) {
            const StorageBuffer a16 = f.Storage(name + ".a16", m * k / 2), b16 = f.Storage(name + ".b16", k * n / 2);
            auto toHalf = [&](const std::string& what, StorageBuffer src, StorageBuffer dst, std::uint32_t words) {
                const StorageBuffer io[] = {src, dst};
                f.Compute(what, 1024, words / 1024, {}, io, [](KernelContext& kt) { // (words: a multiple of 1024 - m % 64, k % 32, n % 32)
                    const Expr i = kt.ThreadIndex();
                    const Expr at = gfx::IMul(i, gfx::Bits(2u));
                    const Expr x = kt.LoadWord(0, at).x(), y = kt.LoadWord(0, gfx::IAdd(at, gfx::Bits(1u))).x();
                    return kt.StoreWord(1, i, PackHalf2(Combine(x, y, 0.0f, 0.0f)));
                });
            };
            toHalf(name + ".a.f16", buffers[0], a16, m * k / 2), toHalf(name + ".b.f16", buffers[1], b16, k * n / 2);
            bufs = {a16, b16, buffers[2]};
        }
        f.Compute(name + (half ? ".tensor16" : ".tensor"), n / 32 * 64, m / 64, {}, bufs, [m, n, k, half, add](KernelContext& kt) {
            kt.Shared(1); // (groups of 64 threads: 2 simdgroups per 64 x 32 tile)
            return kt.TensorMatMul(0, 1, 2, m, n, k, add, false, half);
        });
        return;
    }
    // The fp32 64x64 register-blocked kernel beats today's matrix-unit path wherever it applies (CI, 2048^3: M1 849 vs
    // 429 GFLOPS, M5 1813 vs 988): half inputs take it too until the matrix path keeps its tiles in registers.
    // Register tiles on matrix units (CI, 2048^3 f16: 7900 XTX 28.3 vs 23.7 TFLOPS for tiled64, M5 1955 vs 1811 GFLOPS);
    // not on the M1 / M2 (409 vs 851: their simdgroup matrices are no faster than the fp32 kernel's plain FMAs).
    const bool oldApple = g_selection.device.find("Apple M1") != std::string::npos || g_selection.device.find("Apple M2") != std::string::npos;
    const bool matrix64Auto = g_selection.matMul == KernelSelection::MatMulKind::MatrixUnits && !oldApple && !g_forceTiled32 && !g_forceMatrix;
    if (half && m % 64 == 0 && n % 64 == 0 && k % 16 == 0 && (g_forceMatrix64 || matrix64Auto)) {
        // K chunks of 16: 32 halved the 7900 XTX (28.3 -> 17.8 TFLOPS: 24 KB of workgroup memory per group, fewer resident)
        MatMulMatrix64(f, name + (g_forceMatrix64Prefetch ? ".matrix64p" : ".matrix64"), m, n, k, buffers, half, add, 16, g_forceMatrix64Prefetch);
        return;
    }
    if (g_forceTiled128 && !half && m % 128 == 0 && n % 64 == 0 && k % 16 == 0) { // (A/B for now: CI decides whether it becomes the default)
        MatMulTiled128(f, name + ".tiled128", m, n, k, buffers, add);
        return;
    }
    const bool tiled64 = m % 64 == 0 && n % 64 == 0 && k % 16 == 0 && !g_forceTiled32 && !g_forceMatrix;
    const bool matrix = g_selection.matMul == KernelSelection::MatMulKind::MatrixUnits && half && k % 16 == 0 && n % 16 == 0 && !tiled64;
    if (!matrix && m % 64 == 0 && n % 64 == 0 && k % 16 == 0 && !g_forcePortableMatMul && !g_forceTiled32) { // fp32, registers
        MatMulTiled64(f, name + ".tiled64", m, n, k, buffers, add);
        return;
    }
    if (!matrix && m % 32 == 0 && n % 32 == 0 && k % 32 == 0 && !g_forcePortableMatMul) { // fp32 (matrix units take fp16 only)
        MatMulTiled(f, name + ".tiled", m, n, k, buffers, add);
        return;
    }
    if (!matrix && (g_selection.matMul != KernelSelection::MatMulKind::MatrixUnits || k % 16 != 0 || n % 16 != 0 || g_forcePortableMatMul)) {
        MatMulPortable(f, name + ".portable", m, n, k, buffers, add);
        return;
    }
    // Matrix units: per 64-thread group one 16x16 tile of C, inputs in chunks of 16 (the units' K) -
    // the DenseMatrixImpl staging (lib/Nn.cpp) with arbitrary a/b/c instead of a layer's fixed layout.
    const std::uint32_t rowTiles = (m + 15) / 16, outTiles = n / 16;
    // K chunk 16 (one matrix multiply-add per staging round). 64 was tried: half the speed on the 7900 XTX and 60%
    // slower on the M1 (9x the shared memory per group: fewer groups resident).
    const std::uint32_t kc = 16, A = 0, B = kc * 16, C = 2 * kc * 16;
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
        const std::uint32_t perRow = kc / 4; // float4s per A row
        for (std::uint32_t c = 0; c < k / kc; ++c) {
            for (std::uint32_t j = 0; j < kc / 16; ++j) { // stage A (16 rows x kc) and B (kc x 16): kc / 16 float4s per thread each
                const Expr i = IAdd(l, Bits(64u * j));
                const Expr ar = IDiv(i, Bits(perRow)), ac = IMul(IMod(i, Bits(perRow)), Bits(4u));
                const Expr inRow = IAdd(IMul(rowTile, Bits(16u)), ar);
                kt.Store(sh, IAdd(Bits(A), IAdd(IMul(ar, Bits(kc)), ac)),
                         kt.Load(0, Select(Less(ToFloat(inRow), Expr(float(m))), IAdd(IMul(inRow, Bits(k)), IAdd(Bits(c * kc), ac)), Bits(0xFFFFFFF0u))));
                const Expr bk = IShr(i, Bits(2u)), bn = IMul(IAnd(i, Bits(3u)), Bits(4u));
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
    if (f.HostComputeAvailable() && words > 0 && buffers.size() >= 2) { // the software backend: a native two-pass scan
        f.HostCompute(name + ".host", buffers.first(2), [words](std::span<const HostBuffer> b, IJobSystem* jobs) {
            if (b.size() < 2 || b[0].count < words || b[1].count < words) { return; }
            const float* in = b[0].Floats();
            float* out = b[1].Floats();
            const std::uint32_t chunk = 1u << 16, chunks = (words + chunk - 1) / chunk;
            std::vector<float> sums(chunks, 0.0f);
            auto local = [&](std::uint32_t c0, std::uint32_t c1, std::uint32_t) { // each chunk scanned on its own
                for (std::uint32_t c = c0; c < c1; ++c) {
                    float run = 0.0f;
                    for (std::uint32_t i = c * chunk, e = std::min(words, (c + 1) * chunk); i < e; ++i) { run += in[i], out[i] = run; }
                    sums[c] = run;
                }
            };
            auto offset = [&](std::uint32_t c0, std::uint32_t c1, std::uint32_t) { // then shifted by the chunks before
                for (std::uint32_t c = std::max(c0, 1u); c < c1; ++c) {
                    const float add = sums[c - 1];
                    for (std::uint32_t i = c * chunk, e = std::min(words, (c + 1) * chunk); i < e; ++i) { out[i] += add; }
                }
            };
            if (jobs && chunks > 1) { jobs->ParallelFor(chunks, 1, local); } else { local(0, chunks, 0); }
            for (std::uint32_t c = 1; c < chunks; ++c) { sums[c] += sums[c - 1]; }
            if (jobs && chunks > 1) { jobs->ParallelFor(chunks, 1, offset); } else { offset(0, chunks, 0); }
        });
        return;
    }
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
            const Expr scanned = GroupScan64(k, lane, total, 0, g_selection.subgroupSize);
            return k.StoreWord(2, Select(Less(Expr(62.5f), ToFloat(lane)), g, Bits(kOob)), scanned); // lane 63: the group total
        });
        // 2. carries: one group scans the totals in place (inclusive); each thread walks `chunk` of them
        f.Compute(name + ".carries", 64, 1, {}, buffers, [&](KernelContext& k) {
            k.Shared(128);
            const Expr lane = IAnd(k.ThreadIndex(), Bits(63u));
            const Expr first = IMul(lane, Bits(chunk));
            const Expr mine = k.Loop(int(chunk), Expr(0.0f), [&](Expr i, Expr acc) { return acc + k.LoadWord(2, IAdd(first, ToInt(i))); });
            const Expr before = GroupScan64(k, lane, mine, 0, g_selection.subgroupSize) - mine; // exclusive: the totals of the lanes to the left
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
        Expr run = GroupScan64(k, lane, total, 0, g_selection.subgroupSize) - total;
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
