// op_bench: per-op performance "unit tests" for the gfx layer - each op timed on its own, on each backend, so CI can
// track every op's speed (and, run one op per process under counters, its energy) and flag regressions per op
// instead of only per app. Ops are compute steps (never fused or removed as dead) timed by the step's own entry in
// FrameStats::steps; the median of the timed frames is the result, with the spread (MAD) beside it.
//
//   op_bench --list
//   op_bench [--backend software|gpu|all] [--op a,b] [--reps 15] [--seconds S] [--json FILE]
//
// --seconds S: keep running each op until S seconds have passed (at least --reps frames) - the CI job uses it with
// one op per process so the process's energy (RAPL / GPU power) divided by `iterations` is joules per op.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "macro/core/render/Splats.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/simd/Gemm.hpp"
#include "macro/core/simd/Convert.hpp"
#include <thread>
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/effects/Bloom.hpp"
#include "macro/gfx/lib/Dtypes.hpp"
#include "macro/gfx/lib/Kernels.hpp"
#include "macro/gfx/lib/RayTracing.hpp"
#include "macro/gfx/lib/RadianceSweep.hpp"

using namespace macro;
using namespace macro::gfx;

namespace {

#if defined(__APPLE__)
constexpr Backend kGpu = Backend::Metal;
#else
constexpr Backend kGpu = Backend::Vulkan;
#endif

/// One op: records its work into a frame (names of its steps start with "op."), and says how much work one run is.
/// Rays per side for the ray-tracing ops: 1024 on GPUs, 256 on the software backend (1M rays there take ~15 s).
int g_raySide = 1024;
/// Smaller work sizes on the software backend (the CPU is ~100x slower than a GPU at these).
bool g_small = false;
std::uint32_t g_subgroupSize = 0; ///< the device under test (RunOp): shared.reduce.sg reads it while recording
bool g_cpuDevice = false; ///< the GPU backend runs on a CPU device (llvmpipe): the 16M-ray ops would trip its frame timeout

/// Published peaks for devices CI runs on (FP32 TFLOPS, memory GB/s): results are also shown as a share of these.
struct Peak { const char* match; double tflops, gbps; };
constexpr Peak kPeaks[] = {
    {"7900 XTX", 61.4, 960.0},  // RDNA3 dual-issue FP32 (30.7 single-issue); 384-bit GDDR6
    {"Apple M1", 2.6, 68.25},   // 8-core GPU, LPDDR4X
};

struct BenchOp {
    const char* name;
    const char* unit;   ///< throughput unit for `work` per second ("GB/s", "GFLOPS", "Mrays/s", ...)
    double work;        ///< units of `unit` x 1e9 (GB, GFLOP) or 1e6 (Mrays) done by one run; 0 = time only
    const char* what;
    std::function<void(FrameBuilder&)> record;
    bool onlyWithHardwareRt = false; ///< an A/B variant that only differs where the GPU has ray queries
};

std::vector<std::uint32_t> Words(std::size_t n, std::uint32_t seed) {
    std::vector<std::uint32_t> w(n);
    for (auto& x : w) {
        seed = seed * 1664525u + 1013904223u;
        const float f = float(seed >> 8) / 16777216.0f;
        std::memcpy(&x, &f, 4);
    }
    return w;
}

struct Data { // inputs kept alive for the whole run (Storage / Texture keep spans until EndFrame)
    std::vector<std::uint32_t> big = Words(1u << 25, 1);
    std::vector<float> image = [] {
        std::vector<float> v(2048u * 2048u * 4u);
        for (std::size_t i = 0; i < v.size(); ++i) { v[i] = float((i * 2654435761u) % 1000) / 1000.0f; }
        return v;
    }();
    std::vector<float> hdr = [] {
        std::vector<float> v(1920u * 1080u * 4u);
        for (std::size_t i = 0; i < v.size(); ++i) { v[i] = (i / 4) % 997 == 0 ? 8.0f : float((i * 40503u) % 1000) / 1500.0f; }
        return v;
    }();
    RtScene rt = [] {
        std::vector<Vec3> pos;
        std::uint32_t s = 12345;
        auto rnd = [&] { s = s * 1664525u + 1013904223u; return float(s >> 8) / 16777216.0f; };
        for (int t = 0; t < 20000; ++t) {
            const Vec3 c{rnd() * 8 - 4, rnd() * 8 - 4, rnd() * 8 - 12};
            for (int v = 0; v < 3; ++v) { pos.push_back(c + Vec3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f} * 0.5f); }
        }
        return RtScene::Build(pos);
    }();
    /// 1M small triangles in the same volume (built on first use: only rt.trace.1M's process pays for it)
    const RtScene& RtBig() {
        if (!rtBig) {
            std::vector<Vec3> pos;
            pos.reserve(3'000'000);
            std::uint32_t s = 777;
            auto rnd = [&] { s = s * 1664525u + 1013904223u; return float(s >> 8) / 16777216.0f; };
            for (int t = 0; t < 1'000'000; ++t) {
                const Vec3 c{rnd() * 8 - 4, rnd() * 8 - 4, rnd() * 8 - 12};
                for (int v = 0; v < 3; ++v) { pos.push_back(c + Vec3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f} * 0.08f); }
            }
            rtBig = std::make_unique<RtScene>(RtScene::Build(pos));
        }
        return *rtBig;
    }
    std::unique_ptr<RtScene> rtBig;
};

std::vector<BenchOp> MakeOps(Data& d) {
    std::vector<BenchOp> ops;
    const std::uint32_t kAluThreads = g_small ? 1u << 20 : 1u << 24, kAluIters = 128;
    ops.push_back({"alu.fma", "GFLOPS", double(kAluThreads) * kAluIters * 8 / 1e9, "1M (software) / 16M (GPU) threads x 128 float4 multiply-adds",
                   [kAluThreads](FrameBuilder& f) {
                       const StorageBuffer out[] = {f.Storage("op.alu.out", 65536, {}, 1)}; // (results overlap: the stores only keep the maths alive)
                       f.Compute("op.alu.fma", 1024, kAluThreads / 1024, {}, out, [](KernelContext& k) { // 2D: one side is capped
                           const Expr id = ToFloat(k.ThreadIndex());
                           const Expr v = k.Loop(int(kAluIters), Combine(id, id + 1.0f, id + 2.0f, id + 3.0f) * 1e-6f,
                                                 // (acc * acc.wxyz + c: no fast-maths compiler can fold an unrolled chain of these, as Metal
                                                 // did with acc * k + c - the M1 then "ran" at 120% of its peak)
                                                 [](Expr, Expr acc) { return acc * acc.Swz(3, 0, 1, 2) + 0.37f; });
                           return k.StoreWord(0, IAnd(k.ThreadIndex(), Bits(65535u)), v.x() + v.y() + v.z() + v.w());
                       });
                   }});
    const std::uint32_t copyWords = g_small ? 1u << 22 : 1u << 25;
    ops.push_back({"mem.copy", "GB/s", double(copyWords) * 8 / 1e9, "16 MB (software) / 128 MB (GPU) buffer to buffer, float4 per thread",
                   [&d, copyWords](FrameBuilder& f) {
                       const std::uint32_t n = copyWords;
                       const std::span<const std::uint32_t> in(d.big.data(), n);
                       const StorageBuffer bufs[] = {f.Storage("op.copy.in", n, in, 1), f.Storage("op.copy.out", n, {}, 1)};
                       f.Compute("op.mem.copy", 1024, n / 4 / 1024, {}, bufs, [](KernelContext& k) {
                           const Expr i = IMul(k.ThreadIndex(), Bits(4u));
                           return k.Store(1, i, k.Load(0, i));
                       });
                   }});
    ops.push_back({"mem.copy4", "GB/s", double(copyWords) * 8 / 1e9, "the same copy, 4 independent float4 per thread (loads in flight together)",
                   [&d, copyWords](FrameBuilder& f) {
                       const std::uint32_t n = copyWords, quarter = n / 4; // thread t copies float4 t of each quarter
                       const std::span<const std::uint32_t> in(d.big.data(), n);
                       const StorageBuffer bufs[] = {f.Storage("op.copy.in", n, in, 1), f.Storage("op.copy.out", n, {}, 1)};
                       f.Compute("op.mem.copy4", 1024, n / 16 / 1024, {}, bufs, [quarter](KernelContext& k) {
                           Expr at[4], v[4];
                           for (std::uint32_t q = 0; q < 4; ++q) { at[q] = IAdd(IMul(k.ThreadIndex(), Bits(4u)), Bits(q * quarter)), v[q] = k.Load(0, at[q]); }
                           Expr last;
                           for (std::uint32_t q = 0; q < 4; ++q) { last = k.Store(1, at[q], v[q]); }
                           return last;
                       });
                   }});
    ops.push_back({"mem.copy8", "GB/s", double(copyWords) * 8 / 1e9, "the same copy, CopyStorage's kernel: 8 float4 per thread, workgroup-strided (one stream)",
                   [&d, copyWords](FrameBuilder& f) {
                       const std::span<const std::uint32_t> in(d.big.data(), copyWords);
                       f.CopyStorage("op.mem.copy8", f.Storage("op.copy.in", copyWords, in, 1), f.Storage("op.copy.out", copyWords, {}, 1), copyWords, false);
                   }});
    ops.push_back({"mem.copy.driver", "GB/s", double(copyWords) * 8 / 1e9, "the same copy through the driver (vkCmdCopyBuffer / Metal blit; the kernel elsewhere)",
                   [&d, copyWords](FrameBuilder& f) {
                       const std::span<const std::uint32_t> in(d.big.data(), copyWords);
                       f.CopyStorage("op.mem.copy.driver", f.Storage("op.copy.in", copyWords, in, 1), f.Storage("op.copy.out", copyWords, {}, 1), copyWords);
                   }});
    ops.push_back({"tex.sample", "GB/s", 2048.0 * 2048 * 16 / 1e9, "2048x2048 RGBA32F bilinear samples (one per texel)",
                   [&d](FrameBuilder& f) {
                       const Image tex = f.Texture("op.tex", ImageDesc{2048, 2048, Format::RGBA32F}, d.image, 1);
                       const Image imgs[] = {tex};
                       const StorageBuffer out[] = {f.Storage("op.tex.out", 2048 * 2048, {}, 1)};
                       f.Compute("op.tex.sample", 2048, 2048, imgs, out, [](KernelContext& k) {
                           const Expr id = k.ThreadId();
                           const Expr uv = Combine((ToFloat(id.x()) + 0.5f) / 2048.0f, (ToFloat(id.y()) + 0.5f) / 2048.0f, 0.0f, 0.0f);
                           const Expr s = k.SampleUV(0, uv);
                           return k.StoreWord(0, k.ThreadIndex(), s.x() + s.y() + s.z() + s.w());
                       });
                   }});
    const std::uint32_t redWords = g_small ? 1u << 22 : 1u << 25;
    ops.push_back({"shared.reduce", "GB/s", double(redWords) * 4 / 1e9, "4M (software) / 32M (GPU) words summed per 64-thread group in workgroup memory",
                   [&d, redWords](FrameBuilder& f) {
                       const std::uint32_t n = redWords;
                       const StorageBuffer bufs[] = {f.Storage("op.red.in", n, std::span<const std::uint32_t>(d.big.data(), n), 1), f.Storage("op.red.out", n / 64, {}, 1)};
                       f.Compute("op.shared.reduce", 4096, n / 4096, {}, bufs, [](KernelContext& k) {
                           k.Shared(64);
                           const int sh = KernelContext::kShared;
                           const Expr tid = k.ThreadIndex(), l = IAnd(tid, Bits(63u)); // (rows of 4096: groups never straddle)
                           k.StoreWord(sh, l, k.LoadWord(0, tid));
                           k.Loop(6, Expr(0.0f), [&](Expr i, Expr acc) {
                               const Expr stride = IShr(Bits(32u), ToInt(i));
                               const Expr a = k.LoadWord(sh, l), b = k.LoadWord(sh, IAdd(l, stride));
                               k.StoreWord(sh, l, Select(Less(ToFloat(l), ToFloat(stride)), a + b, a));
                               return acc;
                           });
                           return k.StoreWord(1, Select(Less(ToFloat(l), Expr(0.5f)), IShr(tid, Bits(6u)), Bits(0xFFFFFFF0u)), k.LoadWord(sh, Bits(0u)));
                       });
                   }});
    ops.push_back({"shared.reduce.sg", "GB/s", double(redWords) * 4 / 1e9, "A/B: the same sums with subgroup arithmetic first (one shared word per subgroup), where the GPU has it",
                   [&d, redWords](FrameBuilder& f) {
                       const std::uint32_t n = redWords, sg = g_subgroupSize;
                       const StorageBuffer bufs[] = {f.Storage("op.red.in", n, std::span<const std::uint32_t>(d.big.data(), n), 1), f.Storage("op.red.out", n / 64, {}, 1)};
                       f.Compute("op.shared.reduce.sg", 4096, n / 4096, {}, bufs, [sg](KernelContext& k) {
                           k.Shared(64);
                           const int sh = KernelContext::kShared;
                           const Expr tid = k.ThreadIndex(), l = IAnd(tid, Bits(63u));
                           const Expr v = k.LoadWord(0, tid);
                           if (sg == 0 || 64 % sg != 0) { // (no subgroups here: plain shared-memory tree)
                               k.StoreWord(sh, l, v);
                               k.Loop(6, Expr(0.0f), [&](Expr i, Expr acc) {
                                   const Expr stride = IShr(Bits(32u), ToInt(i));
                                   const Expr a = k.LoadWord(sh, l), b = k.LoadWord(sh, IAdd(l, stride));
                                   k.StoreWord(sh, l, Select(Less(ToFloat(l), ToFloat(stride)), a + b, a));
                                   return acc;
                               });
                               return k.StoreWord(1, Select(Less(ToFloat(l), Expr(0.5f)), IShr(tid, Bits(6u)), Bits(0xFFFFFFF0u)), k.LoadWord(sh, Bits(0u)));
                           }
                           const Expr part = k.SubgroupAdd(Combine(v, v, v, v)).x();
                           const Expr lane = IAnd(l, Bits(sg - 1));
                           k.StoreWord(sh, Select(Less(ToFloat(lane), Expr(0.5f)), IDiv(l, Bits(sg)), Bits(0xFFFFFFF0u)), part); // (lane 0 of each subgroup)
                           Expr total = Expr(0.0f);
                           for (std::uint32_t g = 0; g < 64 / sg; ++g) { total = total + k.LoadWord(sh, Bits(g)); }
                           return k.StoreWord(1, Select(Less(ToFloat(l), Expr(0.5f)), IShr(tid, Bits(6u)), Bits(0xFFFFFFF0u)), total);
                       });
                   }});
    const std::uint32_t atomics = g_small ? 1u << 20 : 1u << 24;
    ops.push_back({"atomic.add", "Gops/s", double(atomics) / 1e9, "1M (software) / 16M (GPU) atomic adds into 256 counters (contended)",
                   [atomics](FrameBuilder& f) {
                       const StorageBuffer bins[] = {f.Storage("op.atomic.bins", 256, {}, 1)};
                       f.Compute("op.atomic.add", 1024, atomics / 1024, {}, bins, [](KernelContext& k) {
                           return k.Atomic(AtomicOp::Add, 0, IAnd(k.ThreadIndex(), Bits(255u)), Bits(1u));
                       });
                   }});
    const std::uint32_t mm = g_small ? 512 : 2048;
    ops.push_back({"lib.matmul", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "512^3 (software) / 2048^3 (GPU) float MatMul (the selected kernel)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mm.a", mm * mm, a, 1), f.Storage("op.mm.b", mm * mm, b, 1), f.Storage("op.mm.c", mm * mm, {}, 1)};
                       lib::MatMul(f, "op.lib.matmul", mm, mm, mm, bufs);
                   }});
    ops.push_back({"lib.matmul.t32", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "A/B: the same fp32 MatMul on the 32x32 kernel (accumulators in shared memory, not the 64x64 register-blocked one)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mm.a", mm * mm, a, 1), f.Storage("op.mm.b", mm * mm, b, 1), f.Storage("op.mm.c", mm * mm, {}, 1)};
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Tiled32);
                       lib::MatMul(f, "op.lib.matmul.t32", mm, mm, mm, bufs);
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
                   }});
    ops.push_back({"lib.matmul.t128", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "A/B: fp32 MatMul, 128x64 per group (16x8 per thread: half the workgroup-memory reads per multiply-add)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mm.a", mm * mm, a, 1), f.Storage("op.mm.b", mm * mm, b, 1), f.Storage("op.mm.c", mm * mm, {}, 1)};
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Tiled128);
                       lib::MatMul(f, "op.lib.matmul.t128", mm, mm, mm, bufs);
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
                   }});
    ops.push_back({"lib.matmul.tensor32", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "A/B: fp32 MatMul on Metal 4 tensor ops (where the GPU has them; else the selected kernel)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mm.a", mm * mm, a, 1), f.Storage("op.mm.b", mm * mm, b, 1), f.Storage("op.mm.c", mm * mm, {}, 1)};
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Tensor);
                       lib::MatMul(f, "op.lib.matmul.tensor32", mm, mm, mm, bufs);
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
                   }});
    ops.push_back({"lib.matmul.f16", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "the same MatMul with fp16 inputs, fp32 accumulation (matrix units where the GPU has them)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mmh.a", mm * mm, a, 1), f.Storage("op.mmh.b", mm * mm, b, 1), f.Storage("op.mmh.c", mm * mm, {}, 1)};
                       lib::MatMul(f, "op.lib.matmul.f16", mm, mm, mm, bufs, true);
                   }});
    ops.push_back({"lib.matmul.mu64", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "fp16 inputs, 64x64 per group as 16 MatMulTile tiles carried in registers (matrix units where the GPU has them)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mmh.a", mm * mm, a, 1), f.Storage("op.mmh.b", mm * mm, b, 1), f.Storage("op.mmh.c", mm * mm, {}, 1)};
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Matrix64);
                       lib::MatMul(f, "op.lib.matmul.mu64", mm, mm, mm, bufs, true);
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
                   }});
    ops.push_back({"lib.matmul.mu", "GFLOPS", 2.0 * mm * mm * mm / 1e9, "A/B: fp16 inputs on the matrix-unit path (16x16 tile per group, accumulators through shared memory)",
                   [&d, mm](FrameBuilder& f) {
                       const std::span<const std::uint32_t> a(d.big.data(), mm * mm), b(d.big.data() + mm * mm, mm * mm);
                       const StorageBuffer bufs[] = {f.Storage("op.mmh.a", mm * mm, a, 1), f.Storage("op.mmh.b", mm * mm, b, 1), f.Storage("op.mmh.c", mm * mm, {}, 1)};
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Matrix);
                       lib::MatMul(f, "op.lib.matmul.mu", mm, mm, mm, bufs, true);
                       lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
                   }});
    const std::uint32_t scanWords = g_small ? 1u << 20 : 1u << 24;
    ops.push_back({"lib.scan", "GB/s", double(scanWords) * 8 / 1e9, "1M (software) / 16M (GPU) word inclusive prefix scan",
                   [&d, scanWords](FrameBuilder& f) {
                       const std::uint32_t n = scanWords;
                       const StorageBuffer bufs[] = {f.Storage("op.scan.in", n, std::span<const std::uint32_t>(d.big.data(), n), 1), f.Storage("op.scan.out", n, {}, 1),
                                                     f.Storage("op.scan.sums", (n + 1023) / 1024, {}, 1)};
                       lib::PrefixScan(f, "op.lib.scan", n, bufs);
                   }});
    ops.push_back({"rt.trace", "Mrays/s", double(g_raySide) * g_raySide / 1e6, "primary rays (1024^2 GPU, 256^2 software) into a 20k-triangle BVH (compute, no RT cores)",
                   [&d](FrameBuilder& f) {
                       const RtBuffers rt = RtUpload(f, "op.rt", d.rt, 1);
                       const StorageBuffer bufs[] = {rt.nodes, rt.triangles, f.Storage("op.rt.out", std::uint32_t(g_raySide * g_raySide), {}, 1)};
                       f.Compute("op.rt.trace", g_raySide, g_raySide, {}, bufs, [](KernelContext& k) {
                           const Expr id = k.ThreadId();
                           const float side = float(g_raySide);
                           const Expr dir = Combine((ToFloat(id.x()) / side - 0.5f) * 1.2f, (ToFloat(id.y()) / side - 0.5f) * 1.2f, Expr(-1.0f), Expr(0.0f));
                           const Expr hit = RtTrace(k, 0, 1, Combine(0.0f, 0.0f, 0.0f, 0.0f), dir / Sqrt(Dot3(dir, dir)), 100.0f);
                           return k.StoreWord(2, k.ThreadIndex(), hit.x());
                       });
                   }});
    ops.push_back({"rt.shadow", "Mrays/s", double(g_raySide) * g_raySide / 1e6, "any-hit (shadow) rays into the same BVH",
                   [&d](FrameBuilder& f) {
                       const RtBuffers rt = RtUpload(f, "op.rt", d.rt, 1);
                       const StorageBuffer bufs[] = {rt.nodes, rt.triangles, f.Storage("op.rts.out", std::uint32_t(g_raySide * g_raySide), {}, 1)};
                       f.Compute("op.rt.shadow", g_raySide, g_raySide, {}, bufs, [](KernelContext& k) {
                           const Expr id = k.ThreadId();
                           const float side = float(g_raySide);
                           const Expr dir = Combine((ToFloat(id.x()) / side - 0.5f) * 1.2f, (ToFloat(id.y()) / side - 0.5f) * 1.2f, Expr(-1.0f), Expr(0.0f));
                           const Expr hit = RtTrace(k, 0, 1, Combine(0.0f, 0.0f, 0.0f, 0.0f), dir / Sqrt(Dot3(dir, dir)), 100.0f, true);
                           return k.StoreWord(2, k.ThreadIndex(), hit.y());
                       });
                   }});
    // Ray tracing as the renderer meets it (GLM audit 2026-12-22): many rays per launch (launch overhead out of the
    // number), incoherent directions (shadow / AO / bounce rays), and a scene too big for the caches.
    const int bundle = g_small || g_cpuDevice ? 64 : 1024; // threads per side; 16 rays each
    auto rtOp = [&d, bundle](const char* name, const RtScene* (*scene)(Data&), bool diffuse, bool anyHit) {
        return [&d, bundle, name, scene, diffuse, anyHit](FrameBuilder& f) {
            const RtBuffers rt = RtUpload(f, std::string("op.") + name, *scene(d), 1);
            const StorageBuffer bufs[] = {rt.nodes, rt.triangles, f.Storage(std::string("op.") + name + ".out", std::uint32_t(bundle * bundle), {}, 1)};
            f.Compute(std::string("op.") + name, std::uint32_t(bundle), std::uint32_t(bundle), {}, bufs, [bundle, diffuse, anyHit](KernelContext& k) {
                const Expr id = k.ThreadId();
                const float side = float(bundle);
                const Expr sum = k.Loop(16, Expr(0.0f), [&](Expr j, Expr acc) {
                    Expr dir, origin;
                    if (diffuse) { // from the middle of the field, a direction per (thread, ray) from an integer hash
                        Expr h = IXor(IMul(IAdd(IMul(k.ThreadIndex(), Bits(16u)), ToInt(j)), Bits(0x9E3779B1u)), Bits(0x85EBCA6Bu));
                        h = IXor(h, IShr(h, Bits(15u)));
                        h = IMul(h, Bits(0x2C1B3C6Du));
                        const Expr u = ToFloat(IAnd(h, Bits(0xFFFFu))) / 65536.0f, w = ToFloat(IAnd(IShr(h, Bits(16u)), Bits(0xFFFFu))) / 65536.0f;
                        const Expr z = u * 2.0f - 1.0f, r = Sqrt(Max(Expr(1.0f) - z * z, Expr(0.0f))), phi = w * 6.2831853f;
                        dir = Combine(r * Cos(phi), r * Sin(phi), z, Expr(0.0f)), origin = Combine(Expr(0.0f), Expr(0.0f), Expr(-8.0f), Expr(0.0f));
                    } else { // a camera's rays, 4x4 sub-pixel offsets
                        const Expr sx = (ToFloat(id.x()) + (j - Floor(j / 4.0f) * 4.0f + 0.5f) / 4.0f) / side, sy = (ToFloat(id.y()) + (Floor(j / 4.0f) + 0.5f) / 4.0f) / side;
                        const Expr dv = Combine((sx - 0.5f) * 1.2f, (sy - 0.5f) * 1.2f, Expr(-1.0f), Expr(0.0f));
                        dir = dv / Sqrt(Dot3(dv, dv)), origin = Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f));
                    }
                    const Expr hit = RtTrace(k, 0, 1, origin, dir, 100.0f, anyHit);
                    return acc + (anyHit ? hit.y() : hit.x());
                });
                return k.StoreWord(2, k.ThreadIndex(), sum);
            });
        };
    };
    const double rays16 = double(bundle) * bundle * 16 / 1e6;
    ops.push_back({"rt.trace.x16", "Mrays/s", rays16, "16 camera rays per thread (16M GPU / 64k software) into the 20k-triangle BVH",
                   rtOp("rt.trace.x16", [](Data& dd) -> const RtScene* { return &dd.rt; }, false, false)});
    ops.push_back({"rt.trace.diffuse", "Mrays/s", rays16, "16 random-direction rays per thread from inside the 20k-triangle field (incoherent)",
                   rtOp("rt.trace.diffuse", [](Data& dd) -> const RtScene* { return &dd.rt; }, true, false)});
    ops.push_back({"rt.shadow.diffuse", "Mrays/s", rays16, "the incoherent rays as any-hit (AO / shadow-like)",
                   rtOp("rt.shadow.diffuse", [](Data& dd) -> const RtScene* { return &dd.rt; }, true, true)});
    ops.push_back({"rt.trace.1M", "Mrays/s", rays16, "16 camera rays per thread into a 1M-triangle BVH (beyond the caches)",
                   rtOp("rt.trace.1M", [](Data& dd) -> const RtScene* { return &dd.RtBig(); }, false, false)});
    // Storage dtypes (lib/Dtypes.cpp): typed loads decoded to f32 (GB/s of the stored type), one typed store, and
    // GGUF dequantisation (GB/s of the quantised bytes read)
    const std::uint32_t dtElems = g_small ? 1u << 22 : 1u << 25;
    for (const Dtype t : {Dtype::F16, Dtype::BF16, Dtype::FP8_E4M3, Dtype::U8}) {
        static std::string names[int(Dtype::Count)];
        names[int(t)] = "dtype.load." + std::string(DtypeName(t));
        ops.push_back({names[int(t)].c_str(), "GB/s", double(dtElems) * DtypeBits(t) / 8 / 1e9, "elements of the type decoded to f32 and summed in groups of 4",
                       [&d, t, dtElems](FrameBuilder& f) {
                           const std::uint32_t words = dtElems * DtypeBits(t) / 32;
                           const StorageBuffer bufs[] = {f.Storage("op.dt.in", words, std::span<const std::uint32_t>(d.big.data(), words), 1), f.Storage("op.dt.out", dtElems / 4, {}, 1)};
                           f.Compute("op." + names[int(t)], 1024, dtElems / 4 / 1024, {}, bufs, [t](KernelContext& k) {
                               const Expr v = LoadAs4(k, 0, t, IMul(k.ThreadIndex(), Bits(4)));
                               return k.StoreWord(1, k.ThreadIndex(), v.x() + v.y() + v.z() + v.w());
                           });
                       }});
    }
    ops.push_back({"dtype.store.fp8e4m3", "GB/s", double(dtElems / 4) / 1e9, "f32 -> e4m3 stores (two atomics each: neighbours share words)",
                   [dtElems](FrameBuilder& f) {
                       const StorageBuffer bufs[] = {f.Storage("op.dts.out", dtElems / 16, {}, 1)};
                       f.Compute("op.dtype.store.fp8e4m3", 1024, dtElems / 4 / 1024, {}, bufs, [](KernelContext& k) {
                           return StoreAs(k, 0, Dtype::FP8_E4M3, k.ThreadIndex(), ToFloat(k.ThreadIndex()) * 0.001f);
                       });
                   }});
    ops.push_back({"dtype.store4.fp8e4m3", "GB/s", double(dtElems) / 1e9, "f32 -> e4m3, 4 per thread packed into one word store (no atomics)",
                   [dtElems](FrameBuilder& f) {
                       const StorageBuffer bufs[] = {f.Storage("op.dts4.out", dtElems / 4, {}, 1)};
                       f.Compute("op.dtype.store4.fp8e4m3", 1024, dtElems / 4 / 1024, {}, bufs, [](KernelContext& k) {
                           const Expr i = IMul(k.ThreadIndex(), Bits(4));
                           const Expr v = ToFloat(i) * 0.001f;
                           return StoreAs4(k, 0, Dtype::FP8_E4M3, i, Combine(v, v + 0.25f, v + 0.5f, v + 0.75f));
                       });
                   }});
    for (const QuantFormat q : {QuantFormat::Q4_0, QuantFormat::Q8_0, QuantFormat::MXFP4, QuantFormat::Q4_K, QuantFormat::Q6_K}) {
        static std::string names[int(QuantFormat::Count)];
        names[int(q)] = "quant." + std::string(QuantName(q));
        const double bytes = double(dtElems) / QuantBlockElements(q) * QuantBlockBytes(q);
        ops.push_back({names[int(q)].c_str(), "GB/s", bytes / 1e9, "GGUF blocks dequantised to f32 (4 elements per thread)",
                       [&d, q, dtElems](FrameBuilder& f) {
                           const std::uint32_t words = std::uint32_t(std::uint64_t(dtElems) / QuantBlockElements(q) * QuantBlockBytes(q) / 4 + 1);
                           const StorageBuffer bufs[] = {f.Storage("op.q.in", words, std::span<const std::uint32_t>(d.big.data(), words), 1), f.Storage("op.q.out", dtElems / 4, {}, 1)};
                           f.Compute("op." + names[int(q)], 1024, dtElems / 4 / 1024, {}, bufs, [q](KernelContext& k) {
                               const Expr v = LoadQuant4(k, 0, q, IMul(k.ThreadIndex(), Bits(4)));
                               return k.StoreWord(1, k.ThreadIndex(), v.x() + v.y() + v.z() + v.w());
                           });
                       }});
    }
    // A/B: the same rays through the compute BVH walk on GPUs that trace them with hardware ray queries above
    for (const bool shadow : {false, true}) {
        ops.push_back({shadow ? "rt.shadow.compute" : "rt.trace.compute", "Mrays/s", double(g_raySide) * g_raySide / 1e6,
                       "the rt op above through the compute BVH walk (only where it used hardware ray queries)",
                       [&d, shadow](FrameBuilder& f) {
                           f.SetHardwareRayQuery(false);
                           const RtBuffers rt = RtUpload(f, "op.rtc", d.rt, 1);
                           const StorageBuffer bufs[] = {rt.nodes, rt.triangles, f.Storage("op.rtc.out", std::uint32_t(g_raySide * g_raySide), {}, 1)};
                           f.Compute(shadow ? "op.rt.shadow.compute" : "op.rt.trace.compute", g_raySide, g_raySide, {}, bufs, [shadow](KernelContext& k) {
                               const Expr id = k.ThreadId();
                               const float side = float(g_raySide);
                               const Expr dir = Combine((ToFloat(id.x()) / side - 0.5f) * 1.2f, (ToFloat(id.y()) / side - 0.5f) * 1.2f, Expr(-1.0f), Expr(0.0f));
                               const Expr hit = RtTrace(k, 0, 1, Combine(0.0f, 0.0f, 0.0f, 0.0f), dir / Sqrt(Dot3(dir, dir)), 100.0f, shadow);
                               return k.StoreWord(2, k.ThreadIndex(), shadow ? hit.y() : hit.x());
                           });
                       }, true});
    }
    ops.push_back({"fx.bloom", "", 0.0, "bloom on a 1920x1080 HDR image (6 levels; all its steps)",
                   [&d](FrameBuilder& f) {
                       // Bloom gets a rendered view in apps (a heap image), not a texture: copy the texture into one
                       // first (on GPUs that copy is inside the timed frame: ~1 full-screen pass).
                       const Image tex = f.Texture("input.hdr", ImageDesc{1920, 1080, Format::RGBA32F}, d.hdr, 1);
                       const Image in = f.Kernel("input.view", {tex}, ImageDesc{1920, 1080, Format::RGBA32F}, [](KernelContext& k) { return k.Sample(0); });
                       f.Present(Bloom(f, in, {.name = "op.fx.bloom", .levels = 6}));
                   }});
    // Radiance sweeping: 10,000 lights + scattered pillars in a 64 x 16 x 64 grid (software: 32 x 8 x 32), one bounce.
    // Cost is the grid's: the lights only change the CPU-side injection (not timed: the cells are static here).
    {
        static gfx::lib::RadianceGrid grid;
        grid.nx = g_small ? 32 : 64, grid.ny = g_small ? 8 : 16, grid.nz = g_small ? 32 : 64, grid.cell = g_small ? 1.0f : 0.5f;
        static std::vector<std::uint32_t> cellWords, albedoWords;
        gfx::lib::RadianceCells cells(grid);
        std::uint32_t s = 4242;
        auto rnd = [&] { s = s * 1664525u + 1013904223u; return float(s >> 8) / 16777216.0f; };
        const float sx = float(grid.nx) * grid.cell, sy = float(grid.ny) * grid.cell, sz = float(grid.nz) * grid.cell;
        for (int i = 0; i < 10000; ++i) { cells.AddLight({rnd() * sx, rnd() * sy * 0.5f, rnd() * sz}, {rnd() * 0.05f, rnd() * 0.05f, rnd() * 0.05f}, grid.cell * 1.5f); }
        for (int i = 0; i < 64; ++i) {
            const float x = rnd() * sx, z = rnd() * sz;
            cells.AddBox({x, 0, z}, {x + grid.cell * 2, sy * 0.8f, z + grid.cell * 2}, 40.0f, {rnd(), rnd(), rnd()});
        }
        cellWords.resize(cells.data.size()), albedoWords.resize(cells.albedo.size());
        std::memcpy(cellWords.data(), cells.data.data(), cellWords.size() * 4), std::memcpy(albedoWords.data(), cells.albedo.data(), albedoWords.size() * 4);
        const double work = double(grid.Cells()) * gfx::lib::kSweepDirections * 2 / 1e6; // (two sweeps: direct + bounce)
        ops.push_back({"fx.radiance.sweep", "Mcell-dirs/s", work, "radiance sweeping: 64x16x64 grid (software 32x8x32), 48 directions, 10k lights, 1 bounce",
                       [](FrameBuilder& f) {
                           const StorageBuffer in = f.Storage("op.rs.cells", std::uint32_t(cellWords.size()), cellWords, 1);
                           const StorageBuffer alb = f.Storage("op.rs.albedo", std::uint32_t(albedoWords.size()), albedoWords, 1);
                           f.Present(gfx::lib::SweepRadiance(f, "op.fx.radiance", grid, in, alb, 1));
                       }});
    }
    return ops;
}

struct Result {
    std::string op, backend, device, unit, what;
    double medianMs = 0, minMs = 0, madMs = 0, throughput = 0, compileMs = 0;
    int iterations = 0;
    bool ok = true;
    std::string timing;
    double peakShare = 0;
    std::vector<FrameStats::StepTime> steps; ///< the op's steps in the last timed frame (multi-step ops: where the time goes)
    std::string note;
};

Result RunOp(const BenchOp& op, Backend backend, int reps, double seconds, IJobSystem* jobs) {
    Result res{op.name, backend == Backend::Software ? "software" : "gpu", "", op.unit, op.what};
    Renderer r(jobs, CompileOptions{.replay = true, .skipUnchanged = false, .debug = std::getenv("OP_BENCH_PLAN") ? 1 : 0}, backend);
    if (backend != Backend::Software && !r.BackendError().empty()) { res.ok = false, res.note = "no GPU backend here: " + r.BackendError(); return res; }
    res.device = r.Capabilities().device;
    if (op.onlyWithHardwareRt && !r.BeginFrame().HardwareRayQuery()) { res.ok = false, res.note = "no hardware ray queries here (the op above already walked the BVH)"; return res; }
    lib::SelectKernels(r);
    g_subgroupSize = r.Capabilities().subgroupSize;
    std::vector<double> ms;
    const auto start = std::chrono::steady_clock::now();
    const std::string prefix = std::string("op.") + op.name;
    for (int frame = 0;; ++frame) {
        FrameBuilder& f = r.BeginFrame();
        op.record(f);
        // A 1x1 readback makes EndFrame wait until the GPU has finished the frame: on GPU backends the result is
        // EndFrame's wall time (their steps carry CPU-side times only), on the software backend the op's own steps.
        const Image sync = f.Kernel("sync", {}, ImageDesc{1, 1, Format::RGBA32F}, [](KernelContext&) { return Expr(1.0f); });
        f.Readback(sync);
        const auto t0 = std::chrono::steady_clock::now();
        const FrameStats st = r.EndFrame();
        const double wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (frame == 0) { res.compileMs = st.compileMs; }
        if (frame >= 1 && frame <= 4 && std::getenv("OP_BENCH_STEPS")) { // per-step breakdown of one timed frame
            for (const auto& s : st.steps) { std::printf("  step %-40s %8.3f ms\n", s.name.c_str(), s.ms); }
        }
        double t = 0;
        bool found = false, ran = false;
        if (frame >= 2) { res.steps.clear(); }
        for (const auto& s : st.steps) { ran = ran || s.name.rfind("[cpu] frame ", 0) != 0; } // (the renderer's own two lines)
        if (!ran) { res.ok = false, res.note = "the backend skipped the frame (too big for this device? see the log)"; return res; }
        for (const auto& s : st.steps) {
            if (s.name.find(prefix) != std::string::npos || s.name.find(op.name) != std::string::npos) {
                t += s.ms, found = true;
                if (frame >= 2) {
                    if (res.steps.size() > 64) { res.steps.clear(); }
                    res.steps.push_back(s);
                }
            }
        }
        if (!found) { t = wallMs; } // (no per-step GPU timestamps on this device: the frame's wall time, incl. submit + wait)
        res.timing = found ? (backend == Backend::Software ? "cpu steps" : "gpu timestamps") : "frame wall time";
        if (frame >= 2) { ms.push_back(t); } // two warm-up frames: compile, upload, pipeline creation
        ++res.iterations;
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (int(ms.size()) >= reps && elapsed >= seconds) { break; }
        if (elapsed > std::max(seconds * 2, 60.0)) { break; }
    }
    std::sort(ms.begin(), ms.end());
    if (ms.empty() || ms.back() <= 0.0) { res.ok = false, res.note = "the op never ran (frame skipped? see the log)"; return res; }
    res.medianMs = ms[ms.size() / 2], res.minMs = ms.front();
    std::vector<double> dev;
    for (double v : ms) { dev.push_back(std::fabs(v - res.medianMs)); }
    std::sort(dev.begin(), dev.end());
    res.madMs = dev[dev.size() / 2];
    if (op.work > 0 && res.medianMs > 0) { res.throughput = op.work / (res.medianMs / 1000.0); }
    for (const Peak& p : kPeaks) {
        if (res.device.find(p.match) == std::string::npos) { continue; }
        if (res.unit == "GFLOPS") { res.peakShare = res.throughput / (p.tflops * 1000.0); }
        if (res.unit == "GB/s" && std::string(op.name) == "mem.copy") { res.peakShare = res.throughput / p.gbps; }
    }
    return res;
}

/// CPU ops (backend "cpu"): engine CPU kernels (core/simd), timed with the wall clock.
struct CpuOp { const char* name; const char* unit; double work; const char* what; std::function<void()> run; };

std::vector<CpuOp> MakeCpuOps(IJobSystem* jobs) {
    static std::vector<float> a(1024 * 1024), b(1024 * 1024), c(1024 * 1024);
    static const bool filled = [] {
        for (std::size_t i = 0; i < a.size(); ++i) { a[i] = float(i % 97) * 0.01f, b[i] = float(i % 89) * 0.01f; }
        return true;
    }();
    (void)filled;
    return {
        {"cpu.sgemm", "GFLOPS", 2.0 * 1024 * 1024 * 1024 / 1e9, "1024^3 fp32 SGEMM on every thread (core/simd/Gemm)",
         [jobs] { Sgemm(1024, 1024, 1024, a.data(), 1024, b.data(), 1024, c.data(), 1024, false, jobs); }},
        {"cpu.sgemm.1t", "GFLOPS", 2.0 * 512 * 512 * 512 / 1e9, "512^3 fp32 SGEMM on one thread",
         [] { Sgemm(512, 512, 512, a.data(), 512, b.data(), 512, c.data(), 512, false, nullptr); }},
        {"cpu.f32tof16", "GB/s", 1024.0 * 1024 * 6 / 1e9, "1M floats to f16 (bytes read + written), one thread",
         [] { static std::vector<std::uint16_t> h(1024 * 1024); F32ToF16(a.data(), h.data(), h.size()); }},
        {"cpu.f16tof32", "GB/s", 1024.0 * 1024 * 6 / 1e9, "1M f16 to floats, one thread",
         [] { static std::vector<std::uint16_t> h(1024 * 1024, 0x3C00); F16ToF32(h.data(), c.data(), h.size()); }},
        {"cpu.splat.sort", "Msplats/s", 1.048576, "Gaussian splats: 1M centres depth-sorted back to front with view culling (16-bit counting sort, one thread)",
         [] {
             static const std::vector<Vec3> pos = [] {
                 std::vector<Vec3> p(1 << 20);
                 std::uint32_t s = 99;
                 auto rnd = [&] { s = s * 1664525u + 1013904223u; return float(s >> 8) / 16777216.0f; };
                 for (Vec3& v : p) { v = {rnd() * 10 - 5, rnd() * 3, rnd() * 10 - 5}; }
                 return p;
             }();
             static std::vector<std::uint32_t> order;
             static const Mat4 view = Mat4::LookAt({0, 2, 8}, {0, 1, 0}), proj = Mat4::Perspective(0.9f, 16.0f / 9.0f, 0.1f, 100.0f);
             SortSplatsBackToFront(pos, view, proj, order);
         }},
        {"cpu.dot.i8", "Gops/s", 4.0 * 1024 * 1024 / 1e9, "int8 dot product of 4 MB (multiply-adds), one thread",
         [] { static std::vector<std::int8_t> x(4 << 20, 3), y(4 << 20, -2); static volatile std::int32_t sink; sink = DotI8(x.data(), y.data(), x.size()); }},
    };
}

Result RunCpuOp(const CpuOp& op, int reps, double seconds) {
    Result res{op.name, "cpu", std::string(SgemmKernelName()) + "; " + ConvertKernelNames() + "; " + CpuFeatureSummary(), op.unit, op.what};
    std::vector<double> ms;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0;; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        op.run();
        const double t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (i >= 1) { ms.push_back(t); }
        ++res.iterations;
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (int(ms.size()) >= reps && elapsed >= seconds) { break; }
        if (elapsed > std::max(seconds * 2, 60.0)) { break; }
    }
    std::sort(ms.begin(), ms.end());
    res.medianMs = ms[ms.size() / 2], res.minMs = ms.front();
    std::vector<double> dev;
    for (double v : ms) { dev.push_back(std::fabs(v - res.medianMs)); }
    std::sort(dev.begin(), dev.end());
    res.madMs = dev[dev.size() / 2];
    res.throughput = op.work / (res.medianMs / 1000.0);
    res.timing = "wall clock";
    return res;
}

std::string Escape(const std::string& s) {
    std::string o;
    for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; } o += c; }
    return o;
}

std::string StepsJson(const Result& r) {
    if (r.steps.size() < 2) { return ""; }
    std::string o;
    for (const auto& s : r.steps) {
        char ms[32];
        std::snprintf(ms, sizeof(ms), "%.4f", s.ms);
        o += (o.empty() ? "" : ", ") + std::string("[\"") + Escape(s.name) + "\", " + ms + "]";
    }
    return o;
}

} // namespace

int main(int argc, char** argv) {
    std::string backendArg = "all", opArg, jsonPath;
    int reps = 15;
    double seconds = 0;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--backend") { backendArg = next(); }
        else if (a == "--op") { opArg = next(); }
        else if (a == "--reps") { reps = std::max(3, std::atoi(next().c_str())); }
        else if (a == "--seconds") { seconds = std::atof(next().c_str()); }
        else if (a == "--json") { jsonPath = next(); }
        else if (a == "--list") { list = true; }
        else { std::printf("usage: op_bench [--list] [--backend software|gpu|all] [--op a,b] [--reps N] [--seconds S] [--json FILE]\n"); return a == "--help" ? 0 : 2; }
    }
    Data data;
    std::vector<BenchOp> ops = MakeOps(data);
    if (list) {
        for (const BenchOp& op : ops) { std::printf("%-14s %s\n", op.name, op.what); }
        for (const CpuOp& op : MakeCpuOps(nullptr)) { std::printf("%-14s %s (cpu)\n", op.name, op.what); }
        return 0;
    }
    std::vector<Backend> backends;
    if (backendArg == "software" || backendArg == "all") { backends.push_back(Backend::Software); }
    if (backendArg == "gpu" || backendArg == "all") { backends.push_back(kGpu); }
    const bool cpuOps = backendArg == "cpu" || backendArg == "all";
    // The software backend splits steps over worker threads, as it does in apps (one per core beside the caller).
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(cores > 1 ? cores - 1 : 0);
    std::vector<Result> results;
    for (Backend b : backends) {
        g_raySide = b == Backend::Software ? 256 : 1024;
        g_small = b == Backend::Software || std::getenv("OP_BENCH_SMALL"); // (small sizes on a GPU: CPU emulations with small heaps)
        if (b != Backend::Software) { Renderer probe(nullptr, CompileOptions{}, b); g_cpuDevice = probe.Capabilities().cpu; }
        ops = MakeOps(data); // (work sizes that depend on the backend)
        for (const BenchOp& op : ops) {
            if (!opArg.empty() && ("," + opArg + ",").find(std::string(",") + op.name + ",") == std::string::npos) { continue; }
            const Result r = RunOp(op, b, reps, seconds, jobs.get());
            results.push_back(r);
            if (!r.ok) { std::printf("op %s (%s): skipped - %s\n", r.op.c_str(), r.backend.c_str(), r.note.c_str()); continue; }
            std::printf("op %s (%s): %.3f ms median, min %.3f, mad %.3f", r.op.c_str(), r.backend.c_str(), r.medianMs, r.minMs, r.madMs);
            if (r.throughput > 0) { std::printf(", %.2f %s", r.throughput, r.unit.c_str()); }
            if (r.peakShare > 0) { std::printf(" (%.0f%% of peak)", r.peakShare * 100.0); }
            std::printf(" {%s}", r.timing.c_str());
            std::printf(" [%d runs, %s]\n", r.iterations, r.device.c_str());
        }
    }
    if (cpuOps) {
        for (const CpuOp& op : MakeCpuOps(jobs.get())) {
            if (!opArg.empty() && ("," + opArg + ",").find(std::string(",") + op.name + ",") == std::string::npos) { continue; }
            const Result r = RunCpuOp(op, reps, seconds);
            results.push_back(r);
            std::printf("op %s (cpu): %.3f ms median, min %.3f, mad %.3f, %.2f %s [%d runs, %s]\n", r.op.c_str(), r.medianMs, r.minMs, r.madMs, r.throughput,
                        r.unit.c_str(), r.iterations, r.device.c_str());
        }
    }
    if (!jsonPath.empty()) {
        if (std::FILE* f = std::fopen(jsonPath.c_str(), "wb")) {
            std::fprintf(f, "{\"schema\": 1, \"ops\": [\n");
            for (std::size_t i = 0; i < results.size(); ++i) {
                const Result& r = results[i];
                std::fprintf(f, "  {\"op\": \"%s\", \"backend\": \"%s\", \"device\": \"%s\", \"ok\": %s, \"median_ms\": %.6f, \"min_ms\": %.6f, "
                                "\"mad_ms\": %.6f, \"throughput\": %.4f, \"unit\": \"%s\", \"iterations\": %d, \"first_frame_compile_ms\": %.3f, \"timing\": \"%s\", \"peak_share\": %.4f, \"what\": \"%s\", \"steps\": [%s]}%s\n",
                             r.op.c_str(), r.backend.c_str(), Escape(r.device).c_str(), r.ok ? "true" : "false", r.medianMs, r.minMs, r.madMs,
                             r.throughput, r.unit.c_str(), r.iterations, r.compileMs, r.timing.c_str(), r.peakShare, Escape(r.what).c_str(), StepsJson(r).c_str(), i + 1 < results.size() ? "," : "");
            }
            std::fprintf(f, "]}\n");
            std::fclose(f);
        }
    }
    return 0;
}
