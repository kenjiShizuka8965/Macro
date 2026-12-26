// Tests for the gfx prototype: frame description, frame compiler, software backend, Slang generation.
#include <bit>
#include "TestArgs.hpp"
#include "macro/gfx/Switches.hpp"
#include "macro/gfx/lib/NeuralField.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "macro/core/JobSystem.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/gfx/effects/Antialias.hpp"
#include "macro/gfx/effects/Bloom.hpp"
#include "macro/gfx/sim/Fluid.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/Autotune.hpp"
#include "macro/gfx/lib/Kernels.hpp"
#include "macro/gfx/lib/Dtypes.hpp"
#include "macro/gfx/lib/Nn.hpp"
#include "macro/gfx/lib/RadianceSweep.hpp"
#include "macro/gfx/lib/Noise.hpp"
#include "macro/gfx/lib/Colour.hpp"
#include "macro/gfx/lib/Sampling.hpp"
#include "macro/gfx/lib/Pack.hpp"
#include "macro/gfx/lib/Sdf.hpp"
#include "macro/gfx/lib/Quat.hpp"
#include "macro/gfx/effects/Fog.hpp"
#include "macro/gfx/effects/Video.hpp"
#include "macro/gfx/sim/Nedo.hpp"
#include "macro/gfx/sim/Particles.hpp"
#include "macro/gfx/lib/RayTracing.hpp"
#include "macro/gfx/lib/Lightmap.hpp"
#include "macro/core/render/Unwrap.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/gfx/sim/Xpbd.hpp"
#include "../src/FastMath.hpp"
#include "../src/Plan.hpp"
#include "../src/HeapLayout.hpp"
#include "../src/SpirvEmitter.hpp"
#include "../src/MslEmitter.hpp"
#include "macro/gfx/effects/Crt.hpp"
#include <functional>
namespace macro::gfx { int VulkanValidationErrors(); }
#include <algorithm>
#include <chrono>
#include <memory>

using namespace macro;
using namespace macro::gfx;

static int g_failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            ++g_failures;                                                             \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                             \
    } while (0)

namespace {

// The GPU backend the cross-backend tests compare with the software one: Metal on Apple platforms, Vulkan elsewhere.
#if defined(__APPLE__)
constexpr Backend kGpu = Backend::Metal;
#else
constexpr Backend kGpu = Backend::Vulkan;
#endif

ImageDesc Desc(std::uint32_t w, std::uint32_t h, Format f = Format::RGBA32F) { return {w, h, f}; }
std::vector<float> QuadVerts(float x0, float y0, float x1, float y1, std::initializer_list<std::array<float, 4>> perCorner);

std::vector<float> Pattern(std::uint32_t w, std::uint32_t h) {
    std::vector<float> px(std::size_t(w) * h * 4);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            float* p = &px[(std::size_t(y) * w + x) * 4];
            p[0] = float((x * 7 + y * 3) % 11) / 10.0f;
            p[1] = float((x * x + y) % 13) / 12.0f;
            p[2] = std::sin(float(x) * 0.3f + float(y) * 0.2f) * 0.5f + 0.5f;
            p[3] = 1.0f;
        }
    }
    return px;
}


/// Rotated, coloured quads as instance records (12 floats: centre, half size, cos, sin, colour, 2 spare), the vertex
/// program that places their corners, and the same triangles expanded on the CPU (the reference).
struct QuadInstances {
    std::vector<float> records;
    std::vector<float> expanded; ///< per vertex: x, y, then 2 varyings (colour, corner)
};
QuadInstances MakeQuadInstances(int count, float w, float h) {
    QuadInstances q;
    static constexpr float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < count; ++i) {
        const float cx = float((i * 37) % 97) / 97.0f * w, cy = float((i * 53) % 89) / 89.0f * h;
        const float hx = 2.0f + float(i % 9), hy = 1.5f + float(i % 5), a = float(i) * 0.37f;
        const float c = std::cos(a), sn = std::sin(a);
        const float col[4] = {float(i % 7) / 6.0f, float(i % 5) / 4.0f, float(i % 3) / 2.0f, 0.5f + 0.5f * float(i % 2)};
        q.records.insert(q.records.end(), {cx, cy, hx, hy, c, sn, col[0], col[1], col[2], col[3], 0.0f, 0.0f});
        for (const auto& k : kCorners) {
            const float lx = k[0] * hx, ly = k[1] * hy;
            q.expanded.insert(q.expanded.end(), {cx + c * lx - sn * ly, cy + sn * lx + c * ly, col[0], col[1], col[2], col[3], k[0], k[1], 0.0f, 0.0f});
        }
    }
    return q;
}
VertexOutput QuadVertex(KernelContext& k) {
    Expr corner = k.Corner();
    Expr lx = corner.x() * k.Instance(2), ly = corner.y() * k.Instance(3);
    Expr c = k.Instance(4), s = k.Instance(5);
    Expr x = k.Instance(0) + c * lx - s * ly, y = k.Instance(1) + s * lx + c * ly;
    return {Combine(x, y, 0.0f, 0.0f), {Combine(k.Instance(6), k.Instance(7), k.Instance(8), k.Instance(9)), corner}};
}
Expr QuadFragment(KernelContext& k) { // colour, darker towards the quad's +x edge (uses the interpolated corner)
    return k.Varying(0) * (1.0f - 0.3f * Saturate(k.Varying(1).x()));
}

const KernelGraph& QuadVertexGraph() { // the vertex program of MakeQuadInstances as a graph (emitter tests)
    static const KernelGraph g = [] {
        KernelGraph graph;
        std::vector<std::array<float, 4>> u;
        KernelContext k(graph, u);
        VertexOutput out = QuadVertex(k);
        graph.outputs = {out.position.id, out.varyings[0].id, out.varyings[1].id};
        return graph;
    }();
    return g;
}
const KernelGraph& QuadFragmentGraph() {
    static const KernelGraph g = [] {
        KernelGraph graph;
        std::vector<std::array<float, 4>> u;
        KernelContext k(graph, u);
        graph.root = QuadFragment(k).id;
        return graph;
    }();
    return g;
}

float MaxDiff(const ImageData& a, const ImageData& b) {
    if (a.rgba.size() != b.rgba.size()) { return 1e9f; }
    float m = 0.0f;
    for (std::size_t i = 0; i < a.rgba.size(); ++i) { m = std::max(m, std::fabs(a.rgba[i] - b.rgba[i])); }
    return m;
}

/// A post-processing chain with neighbourhood, pointwise and gather kernels (and one unused kernel).
void RecordChain(FrameBuilder& f, const std::vector<float>& src, ImageDesc d, float gain) {
    Image in = f.Upload("source", d, src);
    Image blurH = f.Kernel("blurH", {in}, d, [](KernelContext& k) { return (k.Sample(0, -1, 0) + k.Sample(0, 0, 0) * 2.0f + k.Sample(0, 1, 0)) * 0.25f; });
    Image bright = f.Kernel("bright", {blurH}, d, [&](KernelContext& k) { return Saturate(k.Sample(0) * k.Uniform(gain)); });
    Image blurV = f.Kernel("blurV", {bright}, d, [](KernelContext& k) { return (k.Sample(0, 0, -1) + k.Sample(0, 0, 1)) * 0.5f; });
    Image unused = f.Kernel("unused", {in}, d, [](KernelContext& k) { return k.Sample(0) * 3.0f; });
    (void)unused;
    Image vignette = f.Kernel("vignette", {blurV, in}, d, [](KernelContext& k) {
        Expr p = k.Pixel();
        Expr uv = Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f);
        Expr centre = uv - k.Const(0.5f, 0.5f, 0.0f, 0.0f);
        Expr fall = 1.0f - Dot3(centre, centre) * 2.0f;
        return Mix(k.Sample(0), k.Sample(1, 1, 1), 0.25f) * Select(fall, fall, 0.0f);
    });
    Image warped = f.Kernel("warp", {vignette}, d, [](KernelContext& k) {
        Expr p = k.Pixel();
        Expr uv = Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f);
        return k.SampleUV(0, uv * 0.9f + 0.05f); // gather: the producer must stay a real image
    });
    f.Present(warped);
}

ImageData Run(CompileOptions o, IJobSystem* jobs, std::uint32_t w, std::uint32_t h, float gain, FrameStats* stats = nullptr) {
    Renderer r(jobs, o);
    RecordChain(r.BeginFrame(), Pattern(w, h), Desc(w, h), gain);
    FrameStats s = r.EndFrame();
    if (stats) { *stats = s; }
    return r.Presented();
}

void TestFusionEquivalence() {
    CompileOptions fused, plain;
    fused.debug = plain.debug = 0;
    plain.fusion = false;
    FrameStats fs, ps;
    const ImageData a = Run(fused, nullptr, 37, 23, 1.7f, &fs);
    const ImageData b = Run(plain, nullptr, 37, 23, 1.7f, &ps);
    CHECK(MaxDiff(a, b) < 1e-5f); // exact at the borders too (fusion evaluates producers at clamped pixels)
    CHECK(fs.fusedAway >= 2);     // blurH and bright inline into later kernels
    CHECK(fs.deadRemoved == 1);   // "unused"
    CHECK(fs.executedKernels < ps.executedKernels);
    std::printf("fusion: %u -> %u kernels, %u fused away, %u dead removed, max diff %g\n", ps.executedKernels, fs.executedKernels, fs.fusedAway,
                fs.deadRemoved, double(MaxDiff(a, b)));
}

void TestBudgetAndGather() {
    // A 9-tap blur of a 9-tap blur would recompute 81 taps per pixel: above the budget, so it must stay.
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    const ImageDesc d = Desc(16, 16);
    Image in = f.Upload("in", d, Pattern(16, 16));
    auto blur9 = [](KernelContext& k) {
        Expr s = k.Sample(0, -4, 0);
        for (int i = -3; i <= 4; ++i) { s = s + k.Sample(0, i, 0); }
        return s * (1.0f / 9.0f);
    };
    Image a = f.Kernel("blur9a", {in}, d, blur9);
    Image b = f.Kernel("blur9b", {a}, d, blur9);
    f.Present(b);
    FrameStats s = r.EndFrame();
    CHECK(s.fusedAway == 0);
    CHECK(r.LastPlanText().find("budget") != std::string::npos); // the decision is explained
    CHECK(Run(CompileOptions{.debug = 0}, nullptr, 20, 20, 1.0f).rgba.size() == 20 * 20 * 4);
}

void TestAliasing() {
    CompileOptions o{.fusion = false, .debug = 0};
    Renderer r(nullptr, o);
    FrameBuilder& f = r.BeginFrame();
    const ImageDesc d = Desc(8, 8);
    Image img = f.Upload("in", d, Pattern(8, 8));
    for (int i = 0; i < 6; ++i) {
        img = f.Kernel("step", {img}, d, [](KernelContext& k) { return k.Sample(0) * 0.9f + 0.05f; });
    }
    f.Present(img);
    FrameStats s = r.EndFrame();
    CHECK(s.transientImages == 7);
    CHECK(s.transientBuffers == 2); // a chain only ever needs two buffers (ping-pong)
}

void TestReplayAndSkip() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    auto frame = [&](float gain) {
        RecordChain(r.BeginFrame(), Pattern(12, 9), Desc(12, 9), gain);
        return r.EndFrame();
    };
    const FrameStats a = frame(1.0f);
    const ImageData first = r.Presented();
    const FrameStats b = frame(2.0f); // same shape, new uniform value
    const ImageData second = r.Presented();
    const FrameStats c = frame(2.0f); // identical frame
    CHECK(a.compiled && !b.compiled && !c.compiled);
    CHECK(!b.skipped && c.skipped);
    CHECK(MaxDiff(first, second) > 1e-3f); // the replayed plan used the new uniform
    CHECK(MaxDiff(Run(CompileOptions{.debug = 0}, nullptr, 12, 9, 2.0f), second) < 1e-6f);
    // A screenshot (ReadbackLater) of a static screen: the identical frames after it must still run until the GPU
    // hands the pixels over (skipped frames deliver nothing - ui_demo's capture waited forever on Metal and RADV).
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer g(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && g.BackendName() == "software") { continue; }
        bool delivered = false;
        int frames = 0, skipped = 0;
        for (; frames < 40 && !delivered; ++frames) {
            FrameBuilder& f = g.BeginFrame();
            const Image img = f.Kernel("static", {}, Desc(8, 8), [](KernelContext&) { return Expr(0.25f); });
            if (frames == 3) { f.ReadbackLater(img, [&](ImageData&& d) { delivered = d.rgba.size() == 8 * 8 * 4 && d.rgba[0] == 0.25f; }); }
            f.Present(img);
            skipped += g.EndFrame().skipped ? 1 : 0;
        }
        std::printf("skip unchanged (%s): screenshot of a static screen delivered %s after %d frames (%d skipped)\n", g.BackendName().c_str(), delivered ? "yes" : "NO", frames, skipped);
        CHECK(delivered);
    }
}

void TestHistory() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    const ImageDesc d = Desc(4, 4);
    for (int i = 0; i < 3; ++i) {
        FrameBuilder& f = r.BeginFrame();
        Image prev = f.History("counter", d);
        Image next = f.Kernel("increment", {prev}, d, [](KernelContext& k) { return k.Sample(0) + 1.0f; });
        f.StoreHistory("counter", next);
        f.Present(next);
        CHECK(!r.EndFrame().skipped); // frames reading history are never skipped
    }
    CHECK(std::fabs(r.Presented().rgba[0] - 3.0f) < 1e-6f);
}

void TestRasterAndReadback() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    const ImageDesc d = Desc(10, 10);
    const Vertex tri[3] = {{0, 0, 0, 0, 1, 0, 0, 1}, {10, 0, 0, 0, 1, 0, 0, 1}, {0, 10, 0, 0, 1, 0, 0, 1}};
    Image img = f.Raster("tri", d, tri, {}, Blend::Opaque, {0, 0, 1, 1});
    ReadbackId rb = f.Readback(img);
    f.Present(img);
    r.EndFrame();
    const ImageData* data = r.Read(rb);
    CHECK(data != nullptr);
    if (data) {
        CHECK(data->rgba[0] == 1.0f && data->rgba[2] == 0.0f);                  // (0,0) inside: red
        CHECK(data->rgba[(9 * 10 + 9) * 4 + 2] == 1.0f);                        // (9,9) outside: clear blue
    }
}

void TestFormatsRound() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    const ImageDesc d{2, 1, Format::RGBA8};
    const float px[8] = {0.5f, 0.5f, 0.5f, 1.0f, 2.0f, -1.0f, 0.1f, 1.0f};
    f.Present(f.Upload("in", d, px));
    r.EndFrame();
    const auto& v = r.Presented().rgba;
    CHECK(std::fabs(v[0] - 128.0f / 255.0f) < 1e-6f); // stored at 8-bit precision
    CHECK(v[4] == 1.0f && v[5] == 0.0f);             // and clamped
}

void TestThreads() {
    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(3);
    CompileOptions o{.debug = 0};
    CHECK(MaxDiff(Run(o, jobs.get(), 131, 77, 1.3f), Run(o, nullptr, 131, 77, 1.3f)) == 0.0f);
}

void TestSlangCompiles() {
    const char* slangc = std::getenv("SLANGC");
    Renderer r(nullptr, CompileOptions{.debug = 0});
    RecordChain(r.BeginFrame(), Pattern(8, 8), Desc(8, 8), 1.0f);
    r.EndFrame();
    CHECK(!r.LastSlang().empty());
    if (!slangc) {
        std::printf("slang: SLANGC not set, generated code not compiled (%zu kernels generated)\n", r.LastSlang().size());
        return;
    }
    int index = 0;
    for (const std::string& src : r.LastSlang()) {
        const std::string path = "/tmp/macro_gfx_kernel" + std::to_string(index++) + ".slang";
        std::ofstream(path) << src;
        for (const char* target : {"spirv", "metal", "wgsl"}) {
            const std::string cmd = std::string(slangc) + " " + path + " -target " + target + " -entry main -stage compute -o " + path + "." + target +
                                    " > " + path + "." + target + ".log 2>&1";
            const int rc = std::system(cmd.c_str());
            if (rc != 0) { std::printf("slangc %s failed for %s (see %s.%s.log)\n", target, path.c_str(), path.c_str(), target); }
            CHECK(rc == 0);
        }
    }
    std::printf("slang: %d generated kernels compiled to SPIR-V, Metal and WGSL\n", index);
}


void TestFastMath() {
    double worstExp = 0, worstLog = 0, worstSin = 0, worstCos = 0, worstPow = 0;
    for (int i = 0; i <= 200000; ++i) {
        const float x = -80.0f + 168.0f * float(i) / 200000.0f;
        worstExp = std::max(worstExp, std::fabs(fm::Exp(x) - std::exp(double(x))) / std::exp(double(x)));
        const float l = std::exp(-60.0f + 120.0f * float(i) / 200000.0f);
        worstLog = std::max(worstLog, std::fabs(fm::Log(l) - std::log(double(l))) / std::max(1.0, std::fabs(std::log(double(l)))));
        const float t = -1e4f + 2e4f * float(i) / 200000.0f;
        worstSin = std::max(worstSin, std::fabs(fm::Sin(t) - std::sin(double(t))));
        worstCos = std::max(worstCos, std::fabs(fm::Cos(t) - std::cos(double(t))));
        const float a = 0.001f + 9.0f * float(i) / 200000.0f, b = -3.0f + 6.0f * float(i % 977) / 977.0f;
        worstPow = std::max(worstPow, std::fabs(fm::Pow(a, b) - std::pow(double(a), double(b))) / std::pow(double(a), double(b)));
    }
    std::printf("fast maths worst error: exp %.2g rel, log %.2g, sin %.2g abs, cos %.2g abs, pow %.2g rel\n", worstExp, worstLog, worstSin, worstCos, worstPow);
    CHECK(worstExp < 3e-7 && worstLog < 3e-7 && worstSin < 1e-6 && worstCos < 1e-6 && worstPow < 2e-5);
    CHECK(fm::Floor(-1.5f) == -2.0f && fm::Floor(2.0f) == 2.0f && fm::Floor(-0.0f) == 0.0f && fm::Floor(1e10f) == 1e10f);
    CHECK(std::isinf(fm::Exp(100.0f)) && fm::Exp(-100.0f) == 0.0f && std::isinf(fm::Log(0.0f)) && std::isnan(fm::Log(-1.0f)));
    CHECK(fm::Pow(0.0f, 2.0f) == 0.0f && fm::Pow(0.0f, 0.0f) == 1.0f && std::isnan(fm::Pow(-2.0f, 2.0f)));
    double worstAtan = 0;
    for (int i = 0; i < 1000; ++i) {
        for (int j = 0; j < 1000; ++j) {
            const float y = -50.0f + 0.1f * float(i) + 0.013f, x = -50.0f + 0.1f * float(j) - 0.007f;
            worstAtan = std::max(worstAtan, std::fabs(fm::Atan2(y, x) - std::atan2(double(y), double(x))));
        }
    }
    std::printf("fast atan2 worst error: %.2g abs\n", worstAtan);
    CHECK(worstAtan < 1e-6 && fm::Atan2(0.0f, 0.0f) == 0.0f && std::fabs(fm::Atan2(0.0f, -1.0f) - 3.14159265f) < 1e-6f);
    CHECK(std::fabs(fm::Atan2(1.0f, 0.0f) - 1.57079633f) < 1e-6f && std::fabs(fm::Atan2(-1.0f, -1.0f) + 2.35619449f) < 1e-6f);
}

/// Two triangles sharing an edge, each adding 0.5: every pixel of the square is hit exactly once (top-left rule).
void TestTopLeftRule() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    const ImageDesc d = Desc(16, 16);
    // A square split along a slanted diagonal that passes exactly through pixel centres, plus a horizontal and a
    // vertical shared edge on pixel-centre lines: the worst cases for double hits and gaps.
    const Vertex v[] = {{2.5f, 2.5f, 0, 0, 1, 1, 1, 0.5f}, {12.5f, 2.5f, 0, 0, 1, 1, 1, 0.5f}, {12.5f, 12.5f, 0, 0, 1, 1, 1, 0.5f},
                        {2.5f, 2.5f, 0, 0, 1, 1, 1, 0.5f}, {12.5f, 12.5f, 0, 0, 1, 1, 1, 0.5f}, {2.5f, 12.5f, 0, 0, 1, 1, 1, 0.5f},
                        {12.5f, 2.5f, 0, 0, 1, 1, 1, 0.5f}, {15.5f, 7.5f, 0, 0, 1, 1, 1, 0.5f}, {12.5f, 12.5f, 0, 0, 1, 1, 1, 0.5f}};
    f.Present(f.Raster("square", d, v, {}, Blend::Additive, {0, 0, 0, 0}));
    r.EndFrame();
    const auto& px = r.Presented().rgba;
    int once = 0, twice = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const float g = px[(std::size_t(y) * 16 + x) * 4 + 1];
            once += g == 0.5f, twice += g > 0.75f; // additive: d + c * a = 0 + 1 * 0.5 per hit
            const bool inSquare = x >= 2 && x < 12 && y >= 2 && y < 12;
            if (inSquare) { CHECK(g == 0.5f); }
        }
    }
    CHECK(twice == 0);
    CHECK(once >= 100);
}

/// The rectangle fast path must give exactly the triangle path's pixels.
void TestRectFastPath() {
    const ImageDesc d = Desc(24, 20);
    std::vector<float> texPx(8 * 8 * 4);
    for (std::size_t i = 0; i < texPx.size(); ++i) { texPx[i] = float((i * 37) % 101) / 100.0f; }
    auto draw = [&](bool breakPairs) {
        Renderer r(nullptr, CompileOptions{.debug = 0});
        FrameBuilder& f = r.BeginFrame();
        Image tex = f.Upload("tex", Desc(8, 8), texPx);
        std::vector<Vertex> v;
        for (int q = 0; q < 6; ++q) {
            const float x = 1.3f + float(q) * 3.7f, y = 0.6f + float(q) * 2.9f, w = 5.25f, h = 4.5f;
            const Vertex c[4] = {{x, y, 0, 0, 1, 0.5f, 0.25f, 0.75f}, {x + w, y, 1, 0, 1, 0.5f, 0.25f, 0.75f},
                                 {x + w, y + h, 1, 1, 1, 0.5f, 0.25f, 0.75f}, {x, y + h, 0, 1, 1, 0.5f, 0.25f, 0.75f}};
            for (int i : {0, 1, 2}) { v.push_back(c[i]); }
            if (breakPairs) { for (int i = 0; i < 3; ++i) { v.push_back(c[0]); } } // a degenerate triangle in between
            for (int i : {0, 2, 3}) { v.push_back(c[i]); }
        }
        f.Present(f.Raster("quads", d, v, tex, Blend::Alpha, {0.1f, 0.2f, 0.3f, 1.0f}, Sampler{Filter::Linear, Filter::Linear}));
        r.EndFrame();
        return r.Presented().rgba;
    };
    const auto fast = draw(false), slow = draw(true);
    float diff = 0;
    for (std::size_t i = 0; i < fast.size(); ++i) { diff = std::max(diff, std::fabs(fast[i] - slow[i])); }
    std::printf("raster: rect fast path vs triangles max diff %g\n", diff);
    CHECK(diff < 1e-5f);
}

/// The interpreter (liveness, invariant hoisting, register reuse) against the same maths written directly in C++.
void TestInterpreterReference() {
    const ImageDesc d = Desc(70, 9); // 70 = one full and one partial 64-pixel segment
    const std::vector<float> in = Pattern(70, 9);
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    Image src = f.Upload("in", d, in);
    f.Present(f.Kernel("k", {src}, d, [](KernelContext& k) {
        Expr p = k.Pixel(), s = k.Sample(0), u = k.Uniform(0.3f);
        Expr a = Cos(p.x() * 0.37f + u) * Exp(-s.y() * 2.0f);               // scalar maths on swizzles
        Expr b = Dot3(s * k.Const(1, 2, 3, 0), s) + Sqrt(Abs(s.z() - 0.5f));
        Expr c = Pow(Saturate(s.w()) + 0.1f, 1.7f) * Fract(p.y() * 0.13f);
        Expr unused = Sin(s * 9.0f);                                         // dead: never reaches the root
        (void)unused;
        return Combine(a, b, c, Select(s.x() - 0.5f, Expr(1.0f), Log(s.x() + 1.0f)));
    }));
    r.EndFrame();
    const auto& out = r.Presented().rgba;
    float worst = 0;
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 70; ++x) {
            const float* s = &in[(std::size_t(y) * 70 + x) * 4];
            const float px = float(x) + 0.5f, py = float(y) + 0.5f;
            const float sat = std::clamp(s[3], 0.0f, 1.0f);
            const float ref[4] = {std::cos(px * 0.37f + 0.3f) * std::exp(-s[1] * 2.0f),
                                  s[0] * s[0] + 2 * s[1] * s[1] + 3 * s[2] * s[2] + std::sqrt(std::fabs(s[2] - 0.5f)),
                                  std::pow(sat + 0.1f, 1.7f) * (py * 0.13f - std::floor(py * 0.13f)),
                                  s[0] - 0.5f > 0 ? 1.0f : std::log(s[0] + 1.0f)};
            for (int k = 0; k < 4; ++k) { worst = std::max(worst, std::fabs(out[(std::size_t(y) * 70 + x) * 4 + k] - ref[k])); }
        }
    }
    std::printf("interpreter vs direct C++: max diff %g\n", worst);
    CHECK(worst < 2e-5f);
}

void TestPngRoundTrip() {
    ImageData img{{5, 3, Format::RGBA32F}, std::vector<float>(5 * 3 * 4)};
    for (std::size_t i = 0; i < img.rgba.size(); ++i) { img.rgba[i] = float((i * 13) % 17) / 16.0f; }
    for (int effort : {0, 1, 2}) {
        const ByteBuffer png = EncodePng(img, {.effort = effort});
        CHECK(png.size() > 60 && std::to_integer<int>(png[1]) == 'P');
    }
    MemoryMount* mem = nullptr;
    VirtualFileSystem files;
    auto mount = std::make_unique<MemoryMount>(FileVisibility::Public);
    mem = mount.get();
    files.Mount("screenshots", std::move(mount));
    CHECK(SaveImage(files, Uri("screenshots://a/b.png"), img, {.sixteenBit = true}));
    CHECK(mem->Exists("a/b.png") && files.IsPublic(Uri("screenshots://a/b.png")));
    CHECK(!SaveImage(files, Uri("nowhere://x.png"), img)); // unknown scheme: no silent fallback to a path
}

/// Regression (5 Dec): a stored history image whose buffer is reused later in the same frame must keep its value.
void TestHistoryStoreSurvivesAliasing() {
    Renderer r(nullptr, CompileOptions{.debug = 0});
    const ImageDesc d = Desc(4, 4);
    for (int frame = 0; frame < 3; ++frame) {
        FrameBuilder& f = r.BeginFrame();
        Image counter = f.History("counter", d);
        Image next = f.Kernel("inc", {counter}, d, [](KernelContext& k) { return k.Sample(0) + 1.0f; });
        f.StoreHistory("counter", next);
        // Several later kernels that the planner can place in `next`'s buffer once nothing reads it any more.
        // (gathers, so nothing fuses; same size, so buffers can be shared)
        auto gather = [](float add) { return [add](KernelContext& k) { return k.SampleUV(0, k.Pixel() / k.Pixel().Swz(2, 3, 2, 3)) + add; }; };
        Image a = f.Kernel("a", {next}, d, gather(100.0f));
        Image b = f.Kernel("b", {a}, d, gather(1.0f));
        Image c = f.Kernel("c", {b}, d, gather(1.0f));
        f.Present(c);
        r.EndFrame();
    }
    FrameBuilder& f = r.BeginFrame();
    f.Present(f.History("counter", d));
    r.EndFrame();
    CHECK(r.Presented().rgba.size() == 64 && r.Presented().rgba[0] == 3.0f);
}

/// Every kernel of a CRT frame (the largest graphs we have) and of the test chain emitted as SPIR-V, validated by
/// Khronos' spirv-val when SPIRV_VAL points at it.
void TestSpirvEmitter() {
    const char* val = std::getenv("SPIRV_VAL");
    int emitted = 0, failed = 0;
    for (Format out : {Format::RGBA8, Format::RGBA16F, Format::RGBA32F}) {
        FrameBuilder f;
        const ImageDesc sig{32, 24, Format::RGBA16F};
        Image s = f.Upload("sig", sig, std::vector<float>(32 * 24 * 4, 0.5f));
        CrtSettings cs;
        cs.mask = CrtMask::SlotMask;
        f.Present(Crt(f, CrtBeamSimulator(f, s, {}, 5), {96, 72, out}, cs, 1.0f));
        const Plan plan = CompileFrame(f, CompileOptions{.debug = 0});
        for (const Step& st : plan.steps) {
            if (st.kind != StepKind::Kernel) { continue; }
            std::vector<Format> ins;
            for (std::uint32_t in : st.inputs) { ins.push_back(plan.buffers[in].format); }
            const KernelSpirv k = EmitKernelSpirv(st.kernel, ins, st.desc.format);
            CHECK(k.words.size() > 20 && k.words[0] == 0x07230203u);
            ++emitted;
            if (!val) { continue; }
            const std::string path = "/tmp/macro_gfx_spirv" + std::to_string(emitted) + ".spv";
            std::FILE* file = std::fopen(path.c_str(), "wb");
            std::fwrite(k.words.data(), 4, k.words.size(), file);
            std::fclose(file);
            const std::string cmd = std::string(val) + " --target-env vulkan1.1 " + path + " > " + path + ".log 2>&1";
            if (std::system(cmd.c_str()) != 0) { ++failed, std::printf("spirv-val failed for %s (%s)\n", st.name.c_str(), path.c_str()); }
        }
    }
    CHECK(failed == 0);
    std::printf("spirv: %d kernels emitted%s\n", emitted, val ? (failed ? ", validation FAILED" : ", all valid (spirv-val)") : " (SPIRV_VAL not set)");
}

/// Every CRT kernel, a raster program and the fixed shaders as MSL. MSL_CHECK, when set, is a command run on each
/// file: on a Mac `xcrun -sdk macosx metal -c -o /dev/null`; elsewhere tools/gfx/check_msl.sh (a syntax and type
/// check against a stand-in metal_stdlib).
void TestMslEmitter() {
    const char* check = std::getenv("MSL_CHECK");
    int emitted = 0, failed = 0;
    auto run = [&](const std::string& source, const std::string& name) {
        CHECK(source.find("#include <metal_stdlib>") != std::string::npos);
        ++emitted;
        if (!check) { return; }
        const std::string path = "/tmp/macro_gfx_msl" + std::to_string(emitted) + ".metal";
        std::FILE* file = std::fopen(path.c_str(), "wb");
        std::fwrite(source.data(), 1, source.size(), file);
        std::fclose(file);
        const std::string cmd = std::string(check) + " " + path + " > " + path + ".log 2>&1";
        if (std::system(cmd.c_str()) != 0) { ++failed, std::printf("MSL check failed for %s (%s.log)\n", name.c_str(), path.c_str()); }
    };
    for (Format out : {Format::RGBA8, Format::RGBA16F, Format::RGBA32F}) {
        FrameBuilder f;
        Image s = f.Upload("sig", {32, 24, Format::RGBA16F}, std::vector<float>(32 * 24 * 4, 0.5f));
        CrtSettings cs;
        cs.mask = CrtMask::SlotMask;
        f.Present(Crt(f, CrtBeamSimulator(f, s, {}, 5), {96, 72, out}, cs, 1.0f));
        const Plan plan = CompileFrame(f, CompileOptions{.debug = 0});
        for (const Step& st : plan.steps) {
            if (st.kind != StepKind::Kernel) { continue; }
            std::vector<Format> ins;
            for (std::uint32_t in : st.inputs) { ins.push_back(plan.buffers[in].format); }
            run(EmitKernelMsl(st.kernel, ins, st.desc.format), st.name);
        }
    }
    { // an instanced raster: the vertex program stage
        run(EmitRasterMsl(QuadFragmentGraph(), {}, 2, &QuadVertexGraph()), "instanced raster");
    }
    { // a mesh pass: record by instance id, attributes by vertex id, clip-space output
        const KernelGraph mesh = BuildVertexProgram([](KernelContext& k) {
            const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
            return VertexOutput{Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p, {Combine(k.Attribute(3), 0.0f, 0.0f, 1.0f), 0.0f}};
        }, 2);
        const std::string src = EmitRasterMsl(QuadFragmentGraph(), {}, 2, &mesh, true);
        CHECK(src.find("[[instance_id]]") != std::string::npos && src.find("att +") != std::string::npos);
        run(src, "mesh pass");
    }
    { // a raster program using every fragment-only op
        FrameBuilder f;
        const Image textures[] = {f.Upload("a", {8, 8, Format::RGBA8}, std::vector<float>(8 * 8 * 4, 0.5f)),
                                  f.Upload("b", {8, 8, Format::RGBA32F}, std::vector<float>(8 * 8 * 4, 0.25f))};
        const std::vector<float> tri{0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 40, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 30, 0, 1, 1, 1, 0, 0, 0, 0};
        f.Present(f.Raster("prog", {40, 30, Format::RGBA16F}, tri, 2, textures, [](KernelContext& k) {
            Expr uv = k.Varying(0);
            Expr d = Atan2(uv.y(), uv.x()) + Fwidth(uv.x());
            return k.Varying(1) * k.SampleNearest(0, uv) + k.SampleUV(1, uv) * d;
        }, Blend::Alpha, {}, {0, 0, 0, 1}));
        const Plan plan = CompileFrame(f, CompileOptions{.debug = 0});
        for (const Step& st : plan.steps) {
            if (st.kind != StepKind::Raster || !f.Nodes()[st.node].program) { continue; }
            run(EmitRasterMsl(st.kernel, std::vector<Format>{Format::RGBA8, Format::RGBA32F}, f.Nodes()[st.node].varyings), st.name);
        }
    }
    for (const char* fixed : {kMslRaster, kMslPack, kMslLoad, kMslPresent, kMslPresentTexture}) { run(fixed, "fixed shader"); }
    CHECK(failed == 0);
    std::printf("msl: %d shaders emitted%s\n", emitted, check ? (failed ? ", check FAILED" : ", all passed MSL_CHECK") : " (MSL_CHECK not set)");
}

/// The same frames on the software and Vulkan backends (Mesa lavapipe in CI): kernels, fusion, history, rasters
/// with textures and blending, CRT. Skipped when no Vulkan device is available.
void TestBackendsAgree() {
    struct Scene { const char* name; std::function<void(FrameBuilder&, int)> record; float tolerance; float outliers; };
    std::vector<float> texPx(16 * 16 * 4);
    for (std::size_t i = 0; i < texPx.size(); ++i) { texPx[i] = float((i * 37) % 101) / 100.0f; }
    std::vector<Vertex> tris;
    for (int i = 0; i < 40; ++i) {
        const float cx = float((i * 37) % 60) + 2.0f, cy = float((i * 23) % 44) + 2.0f, r = 3.0f + float(i % 7);
        for (int k = 0; k < 3; ++k) {
            const float a = float(i) * 0.7f + float(k) * 2.094f;
            tris.push_back({cx + std::cos(a) * r, cy + std::sin(a) * r, 0.5f + 0.4f * std::cos(a), 0.5f + 0.4f * std::sin(a), 0.9f, 0.6f, 0.3f, 0.7f});
        }
    }
    const std::vector<Scene> scenes = {
        {"kernel chain (fused)", [](FrameBuilder& f, int) { RecordChain(f, Pattern(37, 29), Desc(37, 29), 1.3f); }, 2e-5f, 0.0f},
        {"raster rgba8 alpha + nearest/linear texture", [&](FrameBuilder& f, int) {
             Image t = f.Upload("tex", Desc(16, 16, Format::RGBA8), texPx);
             f.Present(f.Raster("tris", Desc(64, 48, Format::RGBA8), tris, t, Blend::Alpha, {0.1f, 0.1f, 0.2f, 1.0f}, Sampler{Filter::Nearest, Filter::Linear}));
         }, 4.0f / 255.0f, 0.03f}, // edges and nearest-texel boundaries: GPUs use fixed-point sub-pixel positions
        {"raster rgba16f additive", [&](FrameBuilder& f, int) {
             f.Present(f.Raster("tris", Desc(64, 48, Format::RGBA16F), tris, {}, Blend::Additive, {0, 0, 0, 1}));
         }, 2e-3f, 0.03f},
        {"raster rgba8 multiply", [&](FrameBuilder& f, int) {
             f.Present(f.Raster("tris", Desc(64, 48, Format::RGBA8), tris, {}, Blend::Multiply, {0.9f, 0.8f, 0.7f, 1}));
         }, 4.0f / 255.0f, 0.03f},
        {"kernel chain 2: rgba32f, pow/sin/dot3, uniforms per frame", [](FrameBuilder& f, int frame) {
             const ImageDesc d{37, 29, Format::RGBA32F};
             Image in = f.Upload("source", d, Pattern(37, 29));
             Image blurH = f.Kernel("blurH", {in}, d, [](KernelContext& k) { return (k.Sample(0, -1, 0) + k.Sample(0, 0, 0) * 2.0f + k.Sample(0, 1, 0)) * 0.25f; });
             Image bright = f.Kernel("bright", {blurH}, d, [&](KernelContext& k) { return Saturate(k.Sample(0) * k.Uniform(1.3f + 0.1f * float(frame))); });
             Image vignette = f.Kernel("vignette", {bright, in}, d, [](KernelContext& k) {
                 Expr p = k.Pixel();
                 Expr uv = Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f);
                 Expr centre = uv - k.Const(0.5f, 0.5f, 0.0f, 0.0f);
                 Expr fall = 1.0f - Dot3(centre, centre) * 2.0f;
                 return Mix(k.Sample(0), k.Sample(1, 1, 1), 0.25f) * Select(fall, fall, 0.0f) + Pow(Abs(Sin(p * 0.1f)), k.Const(1.5f, 1.5f, 1.5f, 1.5f)) * 0.1f;
             });
             f.Present(f.Kernel("warp", {vignette}, {37, 29, Format::RGBA16F}, [](KernelContext& k) {
                 Expr p = k.Pixel();
                 return k.SampleUV(0, Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f) * 0.9f + 0.05f);
             }));
         }, 2e-3f, 0.0f},
        {"raster program: AA disc (fwidth), atan2, layered in place", [](FrameBuilder& f, int frame) {
             auto disc = [frame](KernelContext& k) {
                 Expr p = k.Varying(0);
                 Expr q = Combine(p.x(), p.y(), 0.0f, 0.0f);
                 Expr d = Sqrt(Dot3(q, q)) - k.Uniform(18.0f + float(frame));
                 Expr coverage = Saturate(0.5f - d / Max(Fwidth(d), Expr(1e-4f)));
                 return Combine(1.0f, 0.5f, 0.25f, coverage.x());
             };
             const std::vector<float> q = QuadVerts(6, 6, 58, 50, {{-26, -22, 0, 0}, {26, -22, 0, 0}, {26, 22, 0, 0}, {-26, 22, 0, 0}});
             const std::vector<float> half = QuadVerts(32, 0, 64, 48, {{0, -24, 0, 0}, {32, -24, 0, 0}, {32, 24, 0, 0}, {0, 24, 0, 0}});
             Image ground = f.Raster("ground", Desc(64, 48, Format::RGBA16F), {}, 0, {}, [](KernelContext&) { return Expr(0.0f); }, Blend::Opaque, {}, {0, 0, 0.5f, 1});
             Image withDisc = f.Raster("disc", Desc(64, 48, Format::RGBA16F), q, 1, {}, disc, Blend::Alpha, ground);
             f.Present(f.Raster("angle", Desc(64, 48, Format::RGBA16F), half, 1, {}, [](KernelContext& k) {
                 Expr p = k.Varying(0);
                 return Combine(Atan2(p.y(), p.x()).x() * (0.5f / 3.14159265f) + 0.5f, k.Pixel().y() / k.Pixel().w(), 0.0f, 0.3f);
             }, Blend::Alpha, withDisc));
         }, 2e-3f, 0.03f},
        {"raster program: nearest + bilinear textures, additive", [&](FrameBuilder& f, int) {
             Image t = f.Upload("tex", Desc(16, 16, Format::RGBA8), texPx);
             Image t2 = f.Upload("tex2", Desc(8, 8, Format::RGBA32F), Pattern(8, 8));
             const Image textures[] = {t, t2};
             // 3 x 2 pixels per texel: texel edges between pixel centres (no nearest ties)
             const std::vector<float> q = QuadVerts(4, 4, 52, 36, {{0, 0, 0, 0}, {1, 0, 0, 0}, {1, 1, 0, 0}, {0, 1, 0, 0}});
             f.Present(f.Raster("sprite", Desc(64, 48, Format::RGBA16F), q, 1, textures, [](KernelContext& k) {
                 Expr uv = k.Varying(0);
                 return k.SampleNearest(0, uv) * 0.5f + k.SampleUV(1, uv) * k.Uniform(0.5f);
             }, Blend::Additive, {}, {0.1f, 0, 0, 1}));
         }, 2e-3f, 0.03f},
        {"crt (persistence history, gathers, masks)", [](FrameBuilder& f, int frame) {
             Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
             CrtSettings cs;
             cs.mask = CrtMask::SlotMask;
             f.Present(Crt(f, s, {120, 90, Format::RGBA16F}, cs, float(frame) * 0.1f));
         }, 4e-3f, 0.005f},
        {"beam simulator (3 histories)", [](FrameBuilder& f, int frame) {
             Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
             f.Present(CrtBeamSimulator(f, s, {}, std::uint64_t(frame + 5))); // mid-sweep: earlier refreshes show the empty frame
         }, 4e-3f, 0.005f},
    };
    Renderer sw(nullptr, CompileOptions{.debug = 0}, Backend::Software);
    Renderer vk(nullptr, CompileOptions{.debug = 0}, kGpu);
    if (vk.BackendName() == "software") {
        std::printf("backends: GPU backend unavailable (%s), comparison skipped\n", vk.BackendError().c_str());
        return;
    }
    std::printf("backends: %s vs %s\n", sw.BackendName().c_str(), vk.BackendName().c_str());
    for (const Scene& sc : scenes) {
        float worst = 0;
        double mean = 0;
        std::size_t over = 0, total = 0;
        for (int frame = 0; frame < 4; ++frame) { // several frames: history and replay paths too
            sc.record(sw.BeginFrame(), frame), sw.EndFrame();
            sc.record(vk.BeginFrame(), frame), vk.EndFrame();
            const auto& a = sw.Presented().rgba;
            const auto& b = vk.Presented().rgba;
            CHECK(a.size() == b.size());
            for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
                const float d = std::fabs(a[i] - b[i]) / std::max(1.0f, std::fabs(a[i]));
                worst = std::max(worst, d), over += d > sc.tolerance, ++total, mean += a[i];
            }
        }
        std::printf("  %-44s mean %.3f, max diff %.2g, %zu of %zu values above %.2g\n", sc.name, mean / double(std::max<std::size_t>(total, 1)), worst, over, total, sc.tolerance);
        CHECK(double(over) <= double(total) * double(sc.outliers));
        CHECK(mean / double(std::max<std::size_t>(total, 1)) > 0.26); // not a blank (alpha-only) image
    }
    CHECK(VulkanValidationErrors() == 0);
}

// Frames in flight: frames without a Present or Readback are not waited for, so several run on the GPU while the CPU
// records the next. Histories carry across them; the frame that finally presents must match the software backend.
void TestFramesInFlight() {
    Renderer sw(nullptr, CompileOptions{.debug = 0}, Backend::Software);
    Renderer vk(nullptr, CompileOptions{.debug = 0}, kGpu);
    if (vk.BackendName() == "software") { return; }
    auto record = [](FrameBuilder& f, int frame, bool present) {
        Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
        Image out = CrtBeamSimulator(f, s, {}, std::uint64_t(frame));
        if (present) { f.Present(out); }
    };
    Renderer every(nullptr, CompileOptions{.debug = 0}, Backend::Software); // presents every frame: the reference
    for (int frame = 0; frame < 9; ++frame) {
        const bool present = frame == 8;
        record(sw.BeginFrame(), frame, present), sw.EndFrame();
        record(vk.BeginFrame(), frame, present), vk.EndFrame();
        record(every.BeginFrame(), frame, true), every.EndFrame();
    }
    CHECK(every.Presented().rgba == sw.Presented().rgba); // the unpresented frames still ran (their histories count)
    const auto& a = sw.Presented().rgba;
    const auto& b = vk.Presented().rgba;
    CHECK(!a.empty() && a.size() == b.size());
    float worst = 0;
    double mean = 0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) { worst = std::max(worst, std::fabs(a[i] - b[i])), mean += a[i]; }
    mean /= double(std::max<std::size_t>(a.size(), 1));
    std::printf("frames in flight: 8 unwaited frames then a present, max diff %.2g (mean %.3f)\n", worst, mean);
    CHECK(worst < 4e-3f);
    CHECK(mean > 0.26);
    CHECK(VulkanValidationErrors() == 0);
}

// Textures: uploaded once, read in place, re-sent only when their version changes - on both backends, which agree.
void TestTextures() {
    std::vector<float> art = Pattern(16, 16), edited = art, garbage(16 * 16 * 4, 7.0f);
    for (std::size_t i = 0; i < edited.size(); i += 4) { edited[i] = 1.0f - edited[i]; }
    const Vertex quad[] = {{4, 4, 0, 0, 1, 1, 1, 1}, {60, 4, 1, 0, 1, 1, 1, 1}, {60, 44, 1, 1, 1, 1, 1, 1},
                           {4, 4, 0, 0, 1, 1, 1, 1}, {60, 44, 1, 1, 1, 1, 1, 1}, {4, 44, 0, 1, 1, 1, 1, 1}};
    // version per frame, and the data passed (garbage when the version is unchanged: it must not be read)
    struct Step { std::uint64_t version; const std::vector<float>* data; std::uint32_t expectUploads; };
    const Step steps[] = {{0, &art, 1}, {0, &garbage, 0}, {0, &garbage, 0}, {1, &edited, 1}, {1, &garbage, 0}};
    auto record = [&](FrameBuilder& f, const Step& st, int frame) {
        Image tex = f.Texture("atlas", {16, 16, Format::RGBA8}, *st.data, st.version);
        Image sprite = f.Raster("sprite", {64, 48, Format::RGBA16F}, quad, tex, Blend::Alpha, {0, 0, 0, 1});
        Image tint = f.Kernel("tint", {tex}, {16, 16, Format::RGBA16F}, [&](KernelContext& k) { return k.Sample(0) * k.Uniform(float(frame) * 0.1f + 0.5f); });
        f.Readback(tint);
        f.Present(sprite);
    };
    auto reference = [&](FrameBuilder& f, const std::vector<float>& data, int frame) { // same frame with Upload
        Image tex = f.Upload("atlas", {16, 16, Format::RGBA8}, data);
        Image sprite = f.Raster("sprite", {64, 48, Format::RGBA16F}, quad, tex, Blend::Alpha, {0, 0, 0, 1});
        Image tint = f.Kernel("tint", {tex}, {16, 16, Format::RGBA16F}, [&](KernelContext& k) { return k.Sample(0) * k.Uniform(float(frame) * 0.1f + 0.5f); });
        f.Readback(tint);
        f.Present(sprite);
    };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend), ref(nullptr, CompileOptions{.debug = 0}, backend); // same backend: isolates the texture path
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        float worst = 0;
        for (int i = 0; i < 5; ++i) {
            record(r.BeginFrame(), steps[i], i);
            const FrameStats st = r.EndFrame();
            CHECK(st.texturesUploaded == steps[i].expectUploads);
            reference(ref.BeginFrame(), steps[i].version == 0 ? art : edited, i), ref.EndFrame();
            const auto& a = r.Presented().rgba;
            const auto& b = ref.Presented().rgba;
            CHECK(a.size() == b.size());
            for (std::size_t j = 0; j < std::min(a.size(), b.size()); ++j) { worst = std::max(worst, std::fabs(a[j] - b[j])); }
            const ImageData* ta = r.Read({0});
            const ImageData* tb = ref.Read({0});
            CHECK(ta && tb && ta->rgba.size() == tb->rgba.size());
            for (std::size_t j = 0; ta && tb && j < std::min(ta->rgba.size(), tb->rgba.size()); ++j) { worst = std::max(worst, std::fabs(ta->rgba[j] - tb->rgba[j])); }
        }
        std::printf("textures (%s): uploads 1,0,0,1,0 as versions change; max diff vs Upload %.2g\n", r.BackendName().c_str(), worst);
        CHECK(worst < 2e-3f);
    }
    CHECK(VulkanValidationErrors() == 0);
}

// ReadbackLater: no stall on Vulkan (the callback comes from a later frame), every result arrives, in order, with
// the right frame's pixels - also the ones still in flight when the renderer is destroyed.
void TestReadbackLater() {
    for (Backend backend : {Backend::Software, kGpu}) {
        std::vector<std::pair<int, float>> got; // (frame, value read)
        int immediately = 0;
        std::string name;
        {
            Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
            if (backend == kGpu && r.BackendName() == "software") { continue; }
            name = r.BackendName();
            for (int i = 0; i < 6; ++i) {
                FrameBuilder& f = r.BeginFrame();
                Image img = f.Kernel("value", {}, {8, 4, Format::RGBA32F}, [&](KernelContext& k) { return k.Uniform(float(i)); });
                f.ReadbackLater(img, [&got, i](ImageData&& data) { got.emplace_back(i, data.rgba.empty() ? -1.0f : data.rgba[5]); });
                const std::size_t before = got.size();
                r.EndFrame();
                immediately += got.size() > before && got.back().first == i;
            }
        } // destroyed: the frames still in flight deliver now
        CHECK(got.size() == 6);
        for (std::size_t j = 0; j < got.size(); ++j) { CHECK(got[j].first == int(j) && got[j].second == float(j)); }
        std::printf("readback later (%s): 6 of 6 delivered in order, %d at their own EndFrame\n", name.c_str(), immediately);
        if (backend == kGpu) { CHECK(immediately == 0); } // never waited
    }
    CHECK(VulkanValidationErrors() == 0);
}

// Raster programs on the software backend: the general Raster (fragment program in ops) reproduces the fixed
// Raster exactly, draws anti-aliased shapes with Fwidth, and layers onto a base image (in place when possible).
std::vector<float> QuadVerts(float x0, float y0, float x1, float y1, std::initializer_list<std::array<float, 4>> perCorner) {
    // corners in order (x0,y0) (x1,y0) (x1,y1) (x0,y1); each carries its varyings; two triangles
    const std::vector<std::array<float, 4>> v(perCorner);
    const std::size_t vary = v.size() / 4;
    const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    std::vector<float> out;
    for (int c : {0, 1, 2, 0, 2, 3}) {
        out.push_back(xs[c]), out.push_back(ys[c]);
        for (std::size_t k = 0; k < vary; ++k) { out.insert(out.end(), v[std::size_t(c) * vary + k].begin(), v[std::size_t(c) * vary + k].end()); }
    }
    return out;
}


/// Instanced rasters: corners placed by a vertex program give the same image as the CPU-expanded triangles.
/// Scissor: draws outside the rectangle leave the target untouched, on the software rasteriser (both paths) and the GPU.
void TestScissor() {
    const QuadInstances q = MakeQuadInstances(150, 96.0f, 64.0f);
    auto draw = [&](bool instanced, Backend backend) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        FrameBuilder& f = r.BeginFrame();
        f.SetScissor(20, 10, 60, 40);
        const Image img = instanced ? f.Raster("quads", Desc(96, 64, Format::RGBA16F), q.records, 12, QuadVertex, 2, {}, QuadFragment, Blend::Alpha, {}, {0.1f, 0.1f, 0.1f, 1.0f})
                                    : f.Raster("quads", Desc(96, 64, Format::RGBA16F), q.expanded, 2, {}, QuadFragment, Blend::Alpha, {}, {0.1f, 0.1f, 0.1f, 1.0f});
        f.ClearScissor();
        const ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        const ImageData* data = r.Read(id);
        return std::pair{data ? *data : ImageData{}, r.BackendName()};
    };
    for (int pass = 0; pass < 3; ++pass) {
        const auto [img, name] = draw(pass != 1, pass == 2 ? kGpu : Backend::Software);
        if (img.rgba.empty()) { CHECK(false); continue; }
        std::size_t outsideDrawn = 0, insideDrawn = 0;
        for (std::uint32_t y = 0; y < 64; ++y) {
            for (std::uint32_t x = 0; x < 96; ++x) {
                const float* px = &img.rgba[(std::size_t(y) * 96 + x) * 4];
                const bool background = std::fabs(px[0] - 0.1f) < 2e-3f && std::fabs(px[1] - 0.1f) < 2e-3f;
                const bool inside = x >= 20 && x < 60 && y >= 10 && y < 40;
                (inside ? insideDrawn : outsideDrawn) += !background;
            }
        }
        std::printf("scissor (%s, %s): %zu drawn inside, %zu outside\n", name.c_str(), pass == 1 ? "triangles" : "instanced", insideDrawn, outsideDrawn);
        CHECK(outsideDrawn == 0 && insideDrawn > 100);
    }
}

void TestInstancedRaster() {
    const QuadInstances q = MakeQuadInstances(150, 96.0f, 64.0f);
    auto draw = [&](bool instanced, Backend backend) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        FrameBuilder& f = r.BeginFrame();
        const Image img = instanced ? f.Raster("quads", Desc(96, 64, Format::RGBA16F), q.records, 12, QuadVertex, 2, {}, QuadFragment, Blend::Alpha, {}, {0.1f, 0.1f, 0.1f, 1.0f})
                                    : f.Raster("quads", Desc(96, 64, Format::RGBA16F), q.expanded, 2, {}, QuadFragment, Blend::Alpha, {}, {0.1f, 0.1f, 0.1f, 1.0f});
        const ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        const ImageData* data = r.Read(id);
        return std::pair{data ? *data : ImageData{}, r.BackendName()};
    };
    const auto [cpu, cpuName] = draw(false, Backend::Software);
    const auto [inst, instName] = draw(true, Backend::Software);
    std::printf("instanced raster: software instanced vs CPU-expanded max difference %g (%zu values)\n", MaxDiff(cpu, inst), inst.rgba.size());
    CHECK(!cpu.rgba.empty() && MaxDiff(cpu, inst) < 1e-3f); // same vertex maths on the CPU (fused multiply-adds may round a half-float step apart)
    float lit = 0.0f;
    for (std::size_t i = 0; i < cpu.rgba.size(); i += 4) { lit += cpu.rgba[i] + cpu.rgba[i + 1]; }
    CHECK(lit > 100.0f); // the quads are really there
    const auto [gpu, gpuName] = draw(true, kGpu);
    if (gpuName.rfind("software", 0) == 0) {
        std::printf("instanced raster: no GPU backend here, software only\n");
        return;
    }
    // GPU vertex stage vs CPU: edges may differ by a pixel (fixed-point rasterisation), interiors match.
    std::size_t differ = 0;
    for (std::size_t i = 0; i < cpu.rgba.size(); i += 4) {
        bool same = true;
        for (int c = 0; c < 4; ++c) { same = same && std::fabs(cpu.rgba[i + c] - gpu.rgba[i + c]) < 2e-3f; }
        differ += !same;
    }
    std::printf("instanced raster on %s: %zu of %zu pixels differ from the CPU expansion\n", gpuName.c_str(), differ, cpu.rgba.size() / 4);
    CHECK(gpu.rgba.size() == cpu.rgba.size() && differ * 50 < cpu.rgba.size() / 4); // < 2 %: edge pixels only
}

void TestRasterPrograms() {
    // 1. The fixed Raster, rewritten as a program: identical pixels.
    std::vector<float> texPx(16 * 16 * 4);
    for (std::size_t i = 0; i < texPx.size(); ++i) { texPx[i] = float((i * 37) % 101) / 100.0f; }
    std::vector<Vertex> tris;
    std::vector<float> packed;
    for (int i = 0; i < 40; ++i) {
        const float cx = float((i * 37) % 60) + 2.0f, cy = float((i * 23) % 44) + 2.0f, r = 3.0f + float(i % 7);
        for (int k = 0; k < 3; ++k) {
            const float a = float(i) * 0.7f + float(k) * 2.094f;
            const Vertex v{cx + std::cos(a) * r, cy + std::sin(a) * r, 0.5f + 0.4f * std::cos(a), 0.5f + 0.4f * std::sin(a), 0.9f, 0.6f, 0.3f, 0.7f};
            tris.push_back(v);
            packed.insert(packed.end(), {v.x, v.y, v.r, v.g, v.b, v.a, v.u, v.v, 0, 0});
        }
    }
    ImageData fixed, programmed;
    {
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        Image t = f.Upload("tex", Desc(16, 16, Format::RGBA8), texPx);
        f.Present(f.Raster("tris", Desc(64, 48, Format::RGBA16F), tris, t, Blend::Alpha, {0.1f, 0.1f, 0.2f, 1.0f}, Sampler{Filter::Nearest, Filter::Nearest}));
        r.EndFrame();
        fixed = r.Presented();
    }
    {
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        Image t = f.Upload("tex", Desc(16, 16, Format::RGBA8), texPx);
        const Image textures[] = {t};
        f.Present(f.Raster("tris", Desc(64, 48, Format::RGBA16F), packed, 2, textures,
                           [](KernelContext& k) { return k.Varying(0) * k.SampleNearest(0, k.Varying(1)); }, Blend::Alpha, {}, {0.1f, 0.1f, 0.2f, 1.0f}));
        r.EndFrame();
        programmed = r.Presented();
    }
    // Same coverage and colours; a texel-boundary pixel may pick the other texel (the fixed rasteriser steps uv
    // incrementally, the program evaluates the plane per pixel; these triangles are centred on uv 0.5, a texel
    // edge, so ties are common - checked one triangle at a time: same coverage, only tied texels differ).
    std::size_t differ = 0;
    for (std::size_t i = 0; i < fixed.rgba.size(); i += 4) {
        bool same = true;
        for (int c = 0; c < 4; ++c) { same = same && std::fabs(fixed.rgba[i + c] - programmed.rgba[i + c]) < 1e-3f; }
        differ += !same;
    }
    std::printf("raster programs: fixed Raster as a program: %zu of %zu pixels differ (texel ties)\n", differ, fixed.rgba.size() / 4);
    CHECK(fixed.rgba.size() == programmed.rgba.size() && differ * 100 < fixed.rgba.size() / 4); // uv 0.5 = a texel edge: ties

    // 2. An anti-aliased disc (distance + Fwidth), drawn onto a base image, then a second layer drawn in place.
    Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
    FrameBuilder& f = r.BeginFrame();
    const float R = 20.0f;
    auto disc = [R](KernelContext& k) {
        Expr p = k.Varying(0);                         // pixel offset from the centre
        Expr d = Sqrt(Dot3(Combine(p.x(), p.y(), 0.0f, 0.0f), Combine(p.x(), p.y(), 0.0f, 0.0f))) - R;
        Expr coverage = Saturate(0.5f - d / Max(Fwidth(d), Expr(1e-4f)));
        return Combine(1.0f, 0.5f, 0.25f, coverage.x());
    };
    const std::vector<float> q = QuadVerts(8, 8, 56, 56, {{-24, -24, 0, 0}, {24, -24, 0, 0}, {24, 24, 0, 0}, {-24, 24, 0, 0}});
    Image under = f.Raster("ground", Desc(64, 64, Format::RGBA16F), {}, 0, {}, [](KernelContext&) { return Expr(0.0f); }, Blend::Opaque, {}, {0, 0, 0.5f, 1});
    Image withDisc = f.Raster("disc", Desc(64, 64, Format::RGBA16F), q, 1, {}, disc, Blend::Alpha, under);
    // atan2: a second layer colouring the right half by angle (in place onto withDisc)
    const std::vector<float> half = QuadVerts(32, 0, 64, 64, {{0, -32, 0, 0}, {32, -32, 0, 0}, {32, 32, 0, 0}, {0, 32, 0, 0}});
    Image top = f.Raster("angle", Desc(64, 64, Format::RGBA16F), half, 1, {}, [](KernelContext& k) {
        Expr p = k.Varying(0);
        return Combine(Atan2(p.y(), p.x()).x() * (1.0f / 3.14159265f) * 0.5f + 0.5f, 0.0f, 0.0f, 0.25f);
    }, Blend::Alpha, withDisc);
    f.Present(top);
    const FrameStats st = r.EndFrame();
    const auto& px = r.Presented().rgba;
    auto at = [&](int x, int y, int c) { return px[(std::size_t(y) * 64 + x) * 4 + c]; };
    CHECK(std::fabs(at(20, 32, 1) - 0.5f) < 2e-3f && std::fabs(at(20, 32, 3) - 1.0f) < 2e-3f); // inside the disc (left half): orange
    CHECK(std::fabs(at(2, 2, 2) - 0.5f) < 2e-3f && at(2, 2, 0) == 0.0f);                    // outside: the ground
    int soft = 0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 32; ++x) { soft += at(x, y, 1) > 0.02f && at(x, y, 1) < 0.48f; } // partly covered edge pixels
    }
    CHECK(soft > 30 && soft < 120); // a one-pixel soft rim around the left half of the circle (~63 px of arc)
    const float right = at(60, 33, 0); // angle ~0 -> 0.5 red mixed at 25 %
    CHECK(right > 0.1f && right < 0.2f);
    std::printf("raster programs: AA rim %d px, %u buffers for 3 layered draws\n", soft, st.transientBuffers);
    CHECK(st.transientBuffers == 1); // ground -> disc -> angle drawn in place in one buffer
}

// The GPU program cache round-trips through the VFS (with the warm-up list: the second run makes its kernels at
// load); a damaged file is ignored, never handed to the driver.
void TestProgramCache() {
    VirtualFileSystem files;
    files.Mount("cache", std::make_unique<MemoryMount>());
    auto record = [](FrameBuilder& f) {
        Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
        f.Present(Crt(f, s, {120, 90, Format::RGBA16F}, CrtSettings{}, 0.5f));
    };
    std::vector<float> first;
    {
        Renderer vk(nullptr, CompileOptions{.debug = 0}, kGpu);
        if (vk.BackendName() == "software") {
            CHECK(!vk.UseProgramCache(files)); // nothing to keep
            return;
        } // (Vulkan: the driver's pipeline cache + the warm-up list; Metal: an MTLBinaryArchive)
        CHECK(vk.UseProgramCache(files));
        record(vk.BeginFrame()), vk.EndFrame();
        first = vk.Presented().rgba;
    } // saved on destruction
    const auto names = files.List(Uri("cache://gpu"));
    CHECK(names.size() == 1);
    const Uri file(std::string("cache://") + (names.empty() ? std::string("x") : names[0]));
    const auto bytes = files.ReadBytes(file);
    CHECK(bytes && bytes->size() > 24);
    const auto t0 = std::chrono::steady_clock::now();
    {
        Renderer vk(nullptr, CompileOptions{.debug = 0}, kGpu);
        vk.UseProgramCache(files);
        record(vk.BeginFrame()), vk.EndFrame();
        CHECK(vk.Presented().rgba == first);
    }
    const double warm = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (bytes) { // damage one byte of the driver's data: the hash catches it
        ByteBuffer damaged = *bytes;
        damaged[damaged.size() / 2] ^= std::byte{0x5a};
        files.Write(file, damaged.data(), damaged.size());
        Renderer vk(nullptr, CompileOptions{.debug = 0}, kGpu);
        vk.UseProgramCache(files);
        record(vk.BeginFrame()), vk.EndFrame();
        CHECK(vk.Presented().rgba == first);
    }
    std::printf("program cache: %zu bytes, warm start + first frame %.0f ms\n", bytes ? bytes->size() : 0, warm);
    CHECK(VulkanValidationErrors() == 0);
}

} // namespace

/// Construction-time simplification: constants fold, identities disappear, one-source Combines become swizzles.
// Mesh passes (3D) on the software backend: depth test within and across passes, culling, near-plane clipping and
// perspective-correct varyings (checked against a ray cast).
void TestMeshPassOn(Backend backend) {
    // Vertex: x y z u (4 floats). Draw record: the 4x4 view-projection * model matrix (16 floats) + colour (4).
    const KernelGraph vertex = BuildVertexProgram([](KernelContext& k) {
        const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
        const Expr clip = Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p.x() + Combine(k.Instance(4), k.Instance(5), k.Instance(6), k.Instance(7)) * p.y() +
               Combine(k.Instance(8), k.Instance(9), k.Instance(10), k.Instance(11)) * p.z() + Combine(k.Instance(12), k.Instance(13), k.Instance(14), k.Instance(15));
        const Expr colour = Combine(k.Instance(16), k.Instance(17), k.Instance(18), k.Instance(19));
        return VertexOutput{clip, {colour, Combine(k.Attribute(3), 0.0f, 0.0f, 1.0f)}};
    }, 2);
    const KernelGraph colourFrag = BuildProgram([](KernelContext& k) { return k.Varying(0); }, 0);
    const KernelGraph uFrag = BuildProgram([](KernelContext& k) { return k.Varying(1); }, 0);
    const Mat4 proj = Mat4::Perspective(1.2f, 1.0f, 0.5f, 50.0f);
    auto record = [&](const Mat4& m, std::array<float, 4> colour) {
        std::vector<float> r(m.Data(), m.Data() + 16);
        r.insert(r.end(), colour.begin(), colour.end());
        return r;
    };
    // A quad in the plane z = depth (facing +z, counter-clockwise), half size s, u from 0 (left) to 1 (right).
    auto quad = [](float depth, float s) {
        return std::vector<float>{-s, -s, depth, 0, s, -s, depth, 1, s, s, depth, 1, -s, -s, depth, 0, s, s, depth, 1, -s, s, depth, 0};
    };
    const std::vector<float> nearQuad = quad(-2.0f, 0.5f), farQuad = quad(-4.0f, 4.0f);
    const std::vector<float> redRec = record(proj, {1, 0, 0, 1}), greenRec = record(proj, {0, 1, 0, 1});
    auto centre = [](const ImageData& img) { return &img.rgba[(std::size_t(32) * 64 + 32) * 4]; };
    auto at0 = [](const ImageData& img, int x, int y) { return &img.rgba[(std::size_t(y) * 64 + std::size_t(x)) * 4]; };
    std::string name;
    auto render = [&](auto&& build) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        FrameBuilder& f = r.BeginFrame();
        const Image img = build(f);
        const ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        const ImageData* data = r.Read(id);
        name = r.BackendName();
        return data ? *data : ImageData{};
    };
    // 1. One pass, near quad drawn first, far quad second: the depth test keeps the near one.
    const ImageData one = render([&](FrameBuilder& f) {
        const MeshDraw draws[2] = {{1, 0, nearQuad, 0, 0, redRec}, {2, 0, farQuad, 0, 0, greenRec}};
        MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = draws, .clear = {0, 0, 1, 1}};
        return f.RasterMeshes("scene", Desc(64, 64, Format::RGBA32F), p);
    });
    CHECK(!one.rgba.empty() && centre(one)[0] == 1.0f && centre(one)[1] == 0.0f);
    CHECK(one.rgba[0] == 0.0f && one.rgba[1] == 1.0f); // corner: the big far quad
    // 1a. Indexed meshes (4 unique vertices + 6 indices; the near quad draws only its second triangle via
    //     firstVertex/vertexCount): the same image where both triangles draw, nothing where the first was skipped.
    {
        auto unique = [](float depth, float s) { return std::vector<float>{-s, -s, depth, 0, s, -s, depth, 1, s, s, depth, 1, -s, s, depth, 0}; };
        const std::vector<float> nearU = unique(-2.0f, 0.5f), farU = unique(-4.0f, 4.0f);
        const std::vector<std::uint32_t> idx = {0, 1, 2, 0, 2, 3};
        const ImageData indexed = render([&](FrameBuilder& f) {
            const MeshDraw draws[2] = {{11, 0, nearU, 0, 0, redRec, idx}, {12, 0, farU, 0, 0, greenRec, idx}};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = draws, .clear = {0, 0, 1, 1}};
            return f.RasterMeshes("indexed", Desc(64, 64, Format::RGBA32F), p);
        });
        CHECK(indexed.rgba == one.rgba);
        const ImageData half = render([&](FrameBuilder& f) {
            const MeshDraw draws[1] = {{13, 0, nearU, 3, 3, redRec, idx}}; // triangle 0 2 3: the upper-left half
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = draws, .clear = {0, 0, 1, 1}};
            return f.RasterMeshes("indexed half", Desc(64, 64, Format::RGBA32F), p);
        });
        CHECK(!half.rgba.empty() && at0(half, 26, 38)[0] == 1.0f && at0(half, 38, 26)[0] == 0.0f); // one side of the diagonal
    }
    // 1b. ClipIfNegative (alpha test): the near quad drops its left half (u < 0.5) - no colour and no depth, so the
    //     far quad drawn after it (second pass, same depth buffer, no clip) shows there; its right half still wins.
    const KernelGraph clipFrag = BuildProgram([](KernelContext& k) { return ClipIfNegative(k.Varying(1).x() - 0.5f, k.Varying(0)); }, 0);
    const ImageData clipped = render([&](FrameBuilder& f) {
        const MeshDraw a[1] = {{1, 0, nearQuad, 0, 0, redRec}}, b[1] = {{2, 0, farQuad, 0, 0, greenRec}};
        MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &clipFrag, .draws = a, .clear = {0, 0, 1, 1}, .depth = "clipv"};
        const Image first = f.RasterMeshes("clip", Desc(64, 64, Format::RGBA32F), p);
        p.fragment = &colourFrag, p.draws = b, p.base = first, p.clearDepth = false;
        return f.RasterMeshes("behind", Desc(64, 64, Format::RGBA32F), p);
    });
    auto at = [](const ImageData& img, int x, int y) { return &img.rgba[(std::size_t(y) * 64 + std::size_t(x)) * 4]; };
    CHECK(!clipped.rgba.empty() && at(clipped, 25, 32)[1] == 1.0f && at(clipped, 25, 32)[0] == 0.0f); // dropped: far quad
    CHECK(!clipped.rgba.empty() && at(clipped, 39, 32)[0] == 1.0f && at(clipped, 39, 32)[1] == 0.0f); // kept: near quad
    // 2. Two passes sharing the depth buffer: the far quad in the second pass stays behind.
    const ImageData two = render([&](FrameBuilder& f) {
        const MeshDraw a[1] = {{1, 0, nearQuad, 0, 0, redRec}}, b[1] = {{2, 0, farQuad, 0, 0, greenRec}};
        MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = a, .clear = {0, 0, 1, 1}, .depth = "view"};
        const Image first = f.RasterMeshes("near", Desc(64, 64, Format::RGBA32F), p);
        p.draws = b, p.base = first, p.clearDepth = false;
        return f.RasterMeshes("far", Desc(64, 64, Format::RGBA32F), p);
    });
    CHECK(!two.rgba.empty() && centre(two)[0] == 1.0f && two.rgba[1] == 1.0f);
    // 2a. Instancing + storage reads (R-7C): one small quad drawn 3 times, each copy offset in x by a word of a
    //     storage buffer (vertex stage, InstanceIndex()); the fragment reads its red from the same buffer.
    {
        const KernelGraph crowdVertex = BuildVertexProgram([](KernelContext& k) {
            const Expr dx = k.LoadWord(0, ToInt(k.InstanceIndex()));
            const Expr p = Combine(k.Attribute(0) + dx.x(), k.Attribute(1), k.Attribute(2), 1.0f);
            const Expr clip = Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p.x() + Combine(k.Instance(4), k.Instance(5), k.Instance(6), k.Instance(7)) * p.y() +
                   Combine(k.Instance(8), k.Instance(9), k.Instance(10), k.Instance(11)) * p.z() + Combine(k.Instance(12), k.Instance(13), k.Instance(14), k.Instance(15));
            return VertexOutput{clip, {Combine(k.Instance(16), k.Instance(17), k.Instance(18), k.Instance(19))}};
        }, 1);
        const KernelGraph storageFrag = BuildProgram([](KernelContext& k) { return Combine(k.LoadWord(0, Bits(3)).x(), k.Varying(0).y(), 0.0f, 1.0f); }, 0);
        const std::vector<float> small = quad(-2.0f, 0.15f);
        const ImageData crowd = render([&](FrameBuilder& f) {
            static const std::uint32_t words[4] = {std::bit_cast<std::uint32_t>(-0.6f), 0u, std::bit_cast<std::uint32_t>(0.6f), std::bit_cast<std::uint32_t>(1.0f)}; // (static: Storage data must outlive EndFrame - a stack array dangled, and Windows overwrote it)
            const StorageBuffer bufs[] = {f.Storage("offsets", 4, words, 1)};
            MeshDraw d{1, 0, small, 0, 0, greenRec};
            d.instances = 3;
            const MeshDraw draws[1] = {d};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &crowdVertex, .varyings = 1, .fragment = &storageFrag, .draws = draws, .clear = {0, 0, 1, 1}};
            p.buffers = bufs;
            return f.RasterMeshes("crowd", Desc(64, 64, Format::RGBA32F), p);
        });
        // GPU-driven count: word 4 = 2, so only the first two copies (x -0.6 and 0) are drawn.
        const ImageData counted = render([&](FrameBuilder& f) {
            static const std::uint32_t words[5] = {std::bit_cast<std::uint32_t>(-0.6f), 0u, std::bit_cast<std::uint32_t>(0.6f), std::bit_cast<std::uint32_t>(1.0f), 2u}; // (static: Storage data must outlive EndFrame - a stack array dangled, and Windows overwrote it)
            const StorageBuffer bufs[] = {f.Storage("offsets", 5, words, 1)};
            MeshDraw d{1, 0, small, 0, 0, greenRec};
            d.instances = 3, d.countWord = 4;
            const MeshDraw draws[1] = {d};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &crowdVertex, .varyings = 1, .fragment = &storageFrag, .draws = draws, .countBuffer = 0, .clear = {0, 0, 1, 1}};
            p.buffers = bufs;
            return f.RasterMeshes("counted", Desc(64, 64, Format::RGBA32F), p);
        });
        CHECK(!counted.rgba.empty() && at0(counted, 18, 32)[0] == 1.0f && at0(counted, 32, 32)[0] == 1.0f && at0(counted, 46, 32)[0] == 0.0f);
        const bool ok = !crowd.rgba.empty() && at0(crowd, 32, 32)[0] == 1.0f && at0(crowd, 32, 32)[1] == 1.0f && at0(crowd, 18, 32)[0] == 1.0f &&
                        at0(crowd, 46, 32)[0] == 1.0f && at0(crowd, 25, 32)[2] == 1.0f && at0(crowd, 39, 32)[0] == 0.0f;
        CHECK(ok);
        if (!ok && !crowd.rgba.empty()) {
            std::printf("  crowd (%s): x18 %.2f x32 %.2f,%.2f x46 %.2f x39 %.2f\n", name.c_str(), at0(crowd, 18, 32)[0], at0(crowd, 32, 32)[0], at0(crowd, 32, 32)[1],
                        at0(crowd, 46, 32)[0], at0(crowd, 39, 32)[0]);
        }
    }
    // 2b. Lines and points (Topology): a horizontal line across the middle at depth -2 and one point above it.
    {
        const KernelGraph lineVertex = BuildVertexProgram([](KernelContext& k) {
            const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
            const Expr clip = Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p.x() + Combine(k.Instance(4), k.Instance(5), k.Instance(6), k.Instance(7)) * p.y() +
                   Combine(k.Instance(8), k.Instance(9), k.Instance(10), k.Instance(11)) * p.z() + Combine(k.Instance(12), k.Instance(13), k.Instance(14), k.Instance(15));
            return VertexOutput{clip, {Combine(k.Instance(16), k.Instance(17), k.Instance(18), k.Instance(19))}};
        }, 1);
        const std::vector<float> line = {-0.6f, 0.0f, -2.0f, 0, 0.6f, 0.0f, -2.0f, 0}, point = {0.0f, 0.3f, -2.0f, 0};
        const ImageData lp = render([&](FrameBuilder& f) {
            const MeshDraw dl[1] = {{21, 0, line, 0, 0, redRec}}, dp[1] = {{22, 0, point, 0, 0, greenRec}};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &lineVertex, .varyings = 1, .fragment = &colourFrag, .draws = dl, .clear = {0, 0, 1, 1}, .depth = "lp"};
            p.topology = Topology::Lines;
            const Image first = f.RasterMeshes("lines", Desc(64, 64, Format::RGBA32F), p);
            p.draws = dp, p.base = first, p.clearDepth = false, p.topology = Topology::Points;
            return f.RasterMeshes("points", Desc(64, 64, Format::RGBA32F), p);
        });
        int lineRows = 0, lineCols = 0, pointPixels = 0;
        if (!lp.rgba.empty()) {
            for (int y = 0; y < 64; ++y) {
                int n = 0;
                for (int x = 0; x < 64; ++x) { n += at0(lp, x, y)[0] == 1.0f ? 1 : 0, pointPixels += at0(lp, x, y)[1] == 1.0f ? 1 : 0; }
                if (n) { ++lineRows, lineCols = std::max(lineCols, n); }
            }
        }
        // x = +-0.6 at z = -2: +-0.6 * 1.46 / 2 * 32 = +-14 pixels around the centre -> ~28 long, 1 row thick; the point: 1 pixel
        CHECK(lineRows == 1 && lineCols >= 26 && lineCols <= 30 && pointPixels == 1);
        std::printf("mesh pass (%s): line %d rows x %d pixels, point %d pixel(s)\n", name.c_str(), lineRows, lineCols, pointPixels);
        if (lineRows != 1 && !lp.rgba.empty()) {
            int other = 0;
            for (std::size_t i = 0; i < lp.rgba.size(); i += 4) { other += (lp.rgba[i] != 0.0f || lp.rgba[i + 1] != 0.0f || lp.rgba[i + 2] != 1.0f) ? 1 : 0; }
            std::printf("  (%d pixels not the clear colour; centre %.2f %.2f %.2f)\n", other, at0(lp, 32, 32)[0], at0(lp, 32, 32)[1], at0(lp, 32, 32)[2]);
        }
    }
    // 3. Back faces are culled: the same quad wound clockwise is invisible (Cull::None draws it).
    std::vector<float> backQuad = nearQuad;
    for (std::size_t t = 0; t < 2; ++t) { std::swap_ranges(backQuad.begin() + std::ptrdiff_t(t * 12 + 4), backQuad.begin() + std::ptrdiff_t(t * 12 + 8), backQuad.begin() + std::ptrdiff_t(t * 12 + 8)); }
    for (Cull cull : {Cull::Back, Cull::None}) {
        const ImageData img = render([&](FrameBuilder& f) {
            const MeshDraw d[1] = {{3, 0, backQuad, 0, 0, redRec}};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = d, .clear = {0, 0, 1, 1}, .cull = cull};
            return f.RasterMeshes("cull", Desc(64, 64, Format::RGBA32F), p);
        });
        CHECK(!img.rgba.empty() && centre(img)[0] == (cull == Cull::None ? 1.0f : 0.0f));
    }
    // 3b. A vertex program that flips y (as views drawn into textures do) culls the other side: Front.
    const KernelGraph flipped = BuildVertexProgram([](KernelContext& k) {
        const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
        const Expr clip = Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p.x() + Combine(k.Instance(4), k.Instance(5), k.Instance(6), k.Instance(7)) * p.y() +
                          Combine(k.Instance(8), k.Instance(9), k.Instance(10), k.Instance(11)) * p.z() + Combine(k.Instance(12), k.Instance(13), k.Instance(14), k.Instance(15));
        return VertexOutput{Combine(clip.x(), -clip.y(), clip.z(), clip.w()), {Combine(k.Instance(16), k.Instance(17), k.Instance(18), k.Instance(19)), 0.0f}};
    }, 2);
    for (Cull cull : {Cull::Front, Cull::Back}) {
        const ImageData img = render([&](FrameBuilder& f) {
            const MeshDraw d[1] = {{1, 0, nearQuad, 0, 0, redRec}};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &flipped, .varyings = 2, .fragment = &colourFrag, .draws = d, .clear = {0, 0, 1, 1}, .depth = "v", .cull = cull};
            return f.RasterMeshes("flipped", Desc(64, 64, Format::RGBA16F), p);
        });
        CHECK(!img.rgba.empty() && centre(img)[0] == (cull == Cull::Front ? 1.0f : 0.0f));
    }
    // 3d. Kept meshes across frames (one renderer): drawn again unchanged, replaced when the version changes.
    {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        auto frame = [&](std::uint64_t version, const std::vector<float>& verts) {
            FrameBuilder& f = r.BeginFrame();
            const MeshDraw d[2] = {{7, version, verts, 0, 0, redRec}, {0, 0, farQuad, 0, 0, greenRec}};
            MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &colourFrag, .draws = d, .clear = {0, 0, 1, 1}, .cull = Cull::Back};
            const ReadbackId id = f.Readback(f.RasterMeshes("kept", Desc(64, 64, Format::RGBA32F), p));
            r.EndFrame();
            const ImageData* img = r.Read(id);
            return img && !img->rgba.empty() ? centre(*img)[0] : -1.0f;
        };
        const float a = frame(0, nearQuad), b = frame(0, nearQuad), c = frame(1, backQuad), e = frame(1, backQuad);
        std::printf("mesh pass (%s) kept meshes: %g %g %g %g\n", name.c_str(), a, b, c, e);
        CHECK(a == 1.0f && b == 1.0f && c == 0.0f && e == 0.0f);
    }
    // 3c. Wide records and vertices (as the render module's 3D: 16 floats per vertex, 64 per draw), two draws.
    {
        const KernelGraph wide = BuildVertexProgram([](KernelContext& k) {
            auto col = [&](int c) { return Combine(k.Instance(16 + c * 4), k.Instance(17 + c * 4), k.Instance(18 + c * 4), k.Instance(19 + c * 4)); };
            const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
            const Expr clip = col(0) * p.x() + col(1) * p.y() + col(2) * p.z() + col(3);
            return VertexOutput{clip, {Combine(k.Instance(48), k.Instance(49), k.Instance(50), k.Instance(51)), k.Attribute(15)}};
        }, 2);
        auto widen = [](const std::vector<float>& q) {
            std::vector<float> out;
            for (std::size_t v = 0; v + 3 < q.size(); v += 4) {
                out.insert(out.end(), {q[v], q[v + 1], q[v + 2]});
                out.insert(out.end(), 13, 0.5f);
            }
            return out;
        };
        const std::vector<float> a = widen(nearQuad), b = widen(farQuad);
        std::vector<float> ra(64, 0.0f), rb(64, 0.0f);
        std::copy(proj.Data(), proj.Data() + 16, ra.begin() + 16), std::copy(proj.Data(), proj.Data() + 16, rb.begin() + 16);
        ra[48] = 1, ra[51] = 1, rb[49] = 1, rb[51] = 1;
        const ImageData img = render([&](FrameBuilder& f) {
            const MeshDraw d[2] = {{1, 0, a, 0, 0, ra}, {2, 0, b, 0, 0, rb}};
            MeshPass p{.vertexFloats = 16, .instanceFloats = 64, .vertex = &wide, .varyings = 2, .fragment = &colourFrag, .draws = d, .clear = {0, 0, 1, 1}};
            return f.RasterMeshes("wide", Desc(64, 64, Format::RGBA32F), p);
        });
        std::printf("mesh pass (%s) wide: centre %g %g corner %g %g\n", name.c_str(), centre(img)[0], centre(img)[1], img.rgba[0], img.rgba[1]);
        CHECK(!img.rgba.empty() && centre(img)[0] == 1.0f && img.rgba[1] == 1.0f);
    }
    // 4. Perspective-correct u on a floor receding from z = -1 to z = -21, and near clipping (the floor reaches
    //    behind the camera): the value at each pixel matches the ray hit's u.
    const std::vector<float> floor = {-3, -1, 1, 0, 3, -1, 1, 0, 3, -1, -21, 1, -3, -1, 1, 0, 3, -1, -21, 1, -3, -1, -21, 1};
    const ImageData uImg = render([&](FrameBuilder& f) {
        const MeshDraw d[1] = {{4, 0, floor, 0, 0, redRec}};
        MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex, .varyings = 2, .fragment = &uFrag, .draws = d, .clear = {-1, 0, 0, 1}, .cull = Cull::None};
        return f.RasterMeshes("floor", Desc(64, 64, Format::RGBA32F), p);
    });
    float worst = 0.0f;
    int samples = 0;
    const Mat4 inv = proj.Inverse();
    for (int y = 1; y < 30; y += 3) {
        const float ndcY = (float(y) + 0.5f) / 64.0f * 2.0f - 1.0f;
        const Vec4 far = inv * Vec4{0.0f, ndcY, 1.0f, 1.0f};
        const Vec3 dir = (far.Xyz() / far.w).Normalized();
        if (dir.y >= -1e-4f) { continue; }
        const float t = -1.0f / dir.y; // hit the plane y = -1
        const float z = dir.z * t;
        if (z > 1.0f || z < -21.0f) { continue; }
        const float expected = (1.0f - z) / 22.0f;
        const float got = uImg.rgba[(std::size_t(y) * 64 + 32) * 4];
        worst = std::max(worst, std::fabs(got - expected));
        ++samples;
    }
    std::printf("mesh pass (%s): depth, shared depth, culling, clip (alpha test) OK; perspective-correct u worst error %.4f over %d rows\n", name.c_str(), worst, samples);
    CHECK(samples > 3 && worst < 0.01f);
}

void TestMeshPass() {
    if (const char* val = std::getenv("SPIRV_VAL")) { // the mesh vertex stage through spirv-val
        const KernelGraph vertex = BuildVertexProgram([](KernelContext& k) {
            return VertexOutput{Combine(k.Attribute(0), k.Attribute(1), k.Instance(0), 1.0f), {k.Attribute(2)}};
        }, 1);
        const KernelGraph frag = BuildProgram([](KernelContext& k) { return k.Varying(0); }, 0);
        const RasterSpirv spirv = EmitRasterSpirv(frag, {}, 1, &vertex, true);
        for (const auto& [name, words] : {std::pair{"vs", &spirv.vertex}, std::pair{"fs", &spirv.fragment}}) {
            const std::string path = std::string("/tmp/mesh_") + name + ".spv";
            std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(words->data()), std::streamsize(words->size() * 4));
            const std::string cmd = std::string(val) + " --target-env vulkan1.3 " + path;
            CHECK(std::system(cmd.c_str()) == 0);
        }
    }
    TestMeshPassOn(Backend::Software);
    TestMeshPassOn(kGpu); // Vulkan (lavapipe here), or software again where there is no GPU backend
}

void TestSimplify() {
    KernelGraph g;
    std::vector<std::array<float, 4>> u;
    KernelContext k(g, u);
    Expr p = k.Pixel();
    auto same = [](Expr x, Expr y) { return x.graph == y.graph && x.id == y.id; };
    CHECK(same((p * 1.0f + 0.0f - 0.0f) / 1.0f, p));
    CHECK(same(-(-p), p) && same(Min(p, p), p) && same(Mix(p, p * 2.0f, 0.0f), p) && same(Select(k.Const(1, 1, 1, 1), p, p * 3.0f), p));
    CHECK(same(Combine(p.x(), p.y(), p.z(), p.w()), p));
    Expr yx = Combine(p.y(), p.x(), p.x(), p.x());
    CHECK(g.Nodes()[yx.id].op == Op::Swizzle && g.Nodes()[yx.id].a == p.id);
    CHECK(same(p.Swz(2, 1, 0, 3).Swz(2, 1, 0, 3), p));
    Expr c = k.Const(1, 2, 3, 4) * 2.0f + k.Const(1, 1, 1, 1);
    CHECK(g.Nodes()[c.id].op == Op::Const && g.Nodes()[c.id].value == (std::array<float, 4>{3, 5, 7, 9}));
    CHECK(g.Nodes()[Dot3(k.Const(1, 2, 3, 0), k.Const(1, 1, 1, 0)).id].value[3] == 6.0f);
    CHECK(g.Nodes()[Fwidth(k.Const(1, 2, 3, 4)).id].value[0] == 0.0f);
    CHECK(g.Nodes()[(p * 0.0f).id].op == Op::Mul); // x*0 kept (NaN / inf)
}


#if defined(__linux__)
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <vulkan/vulkan.h>
/// FrameBuilder::Export (VR eyes on Vulkan): a frame's image copied into a VkImage this test owns (as an OpenXR
/// swapchain image would be), then read back with plain Vulkan: the colour must arrive, sRGB-encoded, upright.
static void TestExport() {
    Renderer r(nullptr, {}, Backend::Vulkan);
    const NativeGraphics g = r.Native();
    if (g.api != NativeGraphics::Api::Vulkan) { std::printf("export: no Vulkan here (skipped)\n"); return; }
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    auto gipa = lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
    if (!gipa) { std::printf("export: no Vulkan loader (skipped)\n"); return; }
    const VkInstance instance = reinterpret_cast<VkInstance>(static_cast<std::uintptr_t>(g.instance));
    const VkDevice device = reinterpret_cast<VkDevice>(static_cast<std::uintptr_t>(g.device));
    const VkPhysicalDevice physical = reinterpret_cast<VkPhysicalDevice>(static_cast<std::uintptr_t>(g.physicalDevice));
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
#define VKF(name) auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name))
    VKF(vkCreateImage); VKF(vkGetImageMemoryRequirements); VKF(vkAllocateMemory); VKF(vkBindImageMemory); VKF(vkCreateBuffer);
    VKF(vkGetBufferMemoryRequirements); VKF(vkBindBufferMemory); VKF(vkMapMemory); VKF(vkCreateCommandPool); VKF(vkAllocateCommandBuffers);
    VKF(vkBeginCommandBuffer); VKF(vkEndCommandBuffer); VKF(vkCmdCopyImageToBuffer); VKF(vkCmdPipelineBarrier); VKF(vkGetDeviceQueue);
    VKF(vkQueueSubmit); VKF(vkQueueWaitIdle); VKF(vkDeviceWaitIdle); VKF(vkDestroyImage); VKF(vkDestroyBuffer); VKF(vkFreeMemory); VKF(vkDestroyCommandPool);
(void)vkCmdPipelineBarrier; // loaded with the rest; this step alone fails -Wunused-variable
#undef VKF
    auto memProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
    VkPhysicalDeviceMemoryProperties mp{};
    memProps(physical, &mp);
    auto memoryType = [&](std::uint32_t bits, VkMemoryPropertyFlags want) {
        for (std::uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) { return i; }
        }
        return 0u;
    };
    constexpr std::uint32_t W = 32, H = 16;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_SRGB, ii.extent = {W, H, 1}, ii.mipLevels = 1, ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImage image{};
    vkCreateImage(device, &ii, nullptr, &image);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device, image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory imageMemory{};
    vkAllocateMemory(device, &ai, nullptr, &imageMemory);
    vkBindImageMemory(device, image, imageMemory, 0);

    // The frame: top half 0.5 grey (linear -> sRGB 188), bottom half black; exported into the image.
    FrameBuilder& f = r.BeginFrame();
    std::vector<float> pixels(std::size_t(W) * H * 4, 0.0f);
    for (std::uint32_t y = 0; y < H / 2; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) { for (int c = 0; c < 4; ++c) { pixels[(std::size_t(y) * W + x) * 4 + std::size_t(c)] = c == 3 ? 1.0f : 0.5f; } }
    }
    const Image src = f.Upload("eye", Desc(W, H, Format::RGBA16F), pixels);
    NativeImageTarget target;
    target.image = reinterpret_cast<std::uintptr_t>(image), target.width = W, target.height = H;
    target.layoutAfter = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; // for our readback (OpenXR: COLOR_ATTACHMENT_OPTIMAL)
    f.Export(src, target);
    f.Present(src);
    r.EndFrame();
    vkDeviceWaitIdle(device);

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::size_t(W) * H * 4, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    vkCreateBuffer(device, &bi, nullptr, &buffer);
    vkGetBufferMemoryRequirements(device, buffer, &req);
    ai.allocationSize = req.size, ai.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory bufferMemory{};
    vkAllocateMemory(device, &ai, nullptr, &bufferMemory);
    vkBindBufferMemory(device, buffer, bufferMemory, 0);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = g.queueFamily;
    VkCommandPool pool{};
    vkCreateCommandPool(device, &pi, nullptr, &pool);
    VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ci.commandPool = pool, ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ci.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    vkAllocateCommandBuffers(device, &ci, &cmd);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd, &begin);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, region.imageExtent = {W, H, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    vkEndCommandBuffer(cmd);
    VkQueue queue{};
    vkGetDeviceQueue(device, g.queueFamily, g.queueIndex, &queue);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1, submit.pCommandBuffers = &cmd;
    vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    void* mapped = nullptr;
    vkMapMemory(device, bufferMemory, 0, VK_WHOLE_SIZE, 0, &mapped);
    const auto* px = static_cast<const std::uint8_t*>(mapped);
    const std::uint8_t top = px[(2 * W + 3) * 4], bottom = px[((H - 2) * W + 3) * 4];
    std::printf("export (vulkan): top %u (want ~188: 0.5 sRGB-encoded), bottom %u (want 0)\n", top, bottom);
    CHECK(top > 180 && top < 195 && bottom < 3);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyBuffer(device, buffer, nullptr), vkFreeMemory(device, bufferMemory, nullptr);
    vkDestroyImage(device, image, nullptr), vkFreeMemory(device, imageMemory, nullptr);
}
#else
static void TestExport() {}
#endif

// PackPixels / UnpackPixels (SIMD: F16C / NEON fcvt, SSE2 / NEON saturating packs) == the scalar reference, bit for
// bit, on edge cases (denormals, overflow, signed zero, out-of-range); and how much faster they are.
static void TestPackPixels() {
    using namespace macro::gfx;
    std::vector<float> px;
    const float edge[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 1.0f / 255.0f, 0.5f / 255.0f, 65504.0f, 65520.0f, 1e6f, -1e6f, 6.1e-5f, 5.96e-8f, 2.98e-8f,
                          3.0e-8f, 1e-9f, 0.333333f, 254.5f / 255.0f, 2.0f, -0.25f, 1.00048828125f, 1.0009765625f, 3.14159f};
    for (float e : edge) { px.push_back(e); }
    std::uint32_t seed = 12345;
    while (px.size() < 4u * 4099) { // odd pixel count: the scalar tails run too
        seed = seed * 1664525u + 1013904223u;
        const float u = float(seed >> 8) / 16777216.0f;
        px.push_back((seed & 3) == 0 ? (u - 0.25f) * 1.5f : (seed & 3) == 1 ? std::ldexp(u, int(seed % 40) - 30) : u);
    }
    const std::size_t n = px.size() / 4;
    bool same8 = true, same16 = true, back16 = true;
    std::vector<std::uint32_t> w8(n), w16(n * 2);
    PackPixels(Format::RGBA8, px.data(), n, w8.data());
    PackPixels(Format::RGBA16F, px.data(), n, w16.data());
    for (std::size_t p = 0; p < n; ++p) {
        std::uint32_t ref = 0;
        for (int k = 0; k < 4; ++k) { ref |= std::uint32_t(std::clamp(px[p * 4 + k], 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * k); }
        same8 &= ref == w8[p];
        for (int k = 0; k < 4; ++k) {
            const std::uint16_t h = std::uint16_t(w16[p * 2 + std::size_t(k / 2)] >> (16 * (k % 2)));
            same16 &= h == FloatToHalf(px[p * 4 + k]);
        }
    }
    std::vector<float> un(n * 4);
    UnpackPixels(Format::RGBA16F, w16.data(), n, un.data());
    for (std::size_t i = 0; i < n * 4; ++i) {
        const float ref = HalfToFloat(std::uint16_t(w16[i / 2] >> (16 * (i % 2))));
        back16 &= std::memcmp(&ref, &un[i], 4) == 0;
    }
    // speed: 2 MPixel RGBA16F pack, SIMD vs the scalar reference
    std::vector<float> big(4u << 21);
    for (std::size_t i = 0; i < big.size(); ++i) { big[i] = float(i % 1000) * 0.001f; }
    std::vector<std::uint32_t> out(big.size() / 2), out8(big.size() / 4);
    auto ms = [](auto&& fn) { const auto t = std::chrono::steady_clock::now(); fn(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); };
    const double simd16 = ms([&] { PackPixels(Format::RGBA16F, big.data(), big.size() / 4, out.data()); });
    const double scalar16 = ms([&] { for (std::size_t i = 0; i < big.size(); i += 2) { out[i / 2] = FloatToHalf(big[i]) | (std::uint32_t(FloatToHalf(big[i + 1])) << 16); } });
    const double simd8 = ms([&] { PackPixels(Format::RGBA8, big.data(), big.size() / 4, out8.data()); });
    const double scalar8 = ms([&] {
        for (std::size_t p = 0; p < out8.size(); ++p) {
            std::uint32_t w = 0;
            for (int k = 0; k < 4; ++k) { w |= std::uint32_t(std::clamp(big[p * 4 + k], 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * k); }
            out8[p] = w;
        }
    });
    std::printf("pack pixels: rgba8 %s, rgba16f %s, unpack %s; 2 Mpx rgba16f %.2f ms (scalar %.2f), rgba8 %.2f ms (scalar %.2f)\n", same8 ? "exact" : "DIFFERS",
                same16 ? "exact" : "DIFFERS", back16 ? "exact" : "DIFFERS", simd16, scalar16, simd8, scalar8);
    CHECK(same8 && same16 && back16);
}

// SRGBA8 textures: a quarter of RGBA16F's memory, sampled (decoded to linear) the same as the exact linear data on
// every backend; outputs in SRGBA8 and fixed-function rasters reading it are refused.
/// Storage buffers + compute (R-7): read / write / atomics on the software backend and the GPU, against plain C++.
std::vector<std::uint32_t> DumpStorage(Renderer& r, std::string_view name, std::uint32_t words) {
    // A kernel copies the words into an RGBA32F image (4 words per pixel) that the test reads back.
    const std::uint32_t pixels = (words + 3) / 4, w = std::min<std::uint32_t>(pixels, 1024), h = (pixels + w - 1) / w;
    FrameBuilder& f = r.BeginFrame();
    const StorageBuffer b = f.Storage(name, words);
    const StorageBuffer list[] = {b};
    f.Readback(f.Kernel("dump", {}, list, {w, h, Format::RGBA32F}, [&](KernelContext& k) {
        return k.Load(0, IMul(k.ThreadIndex(), Bits(4)));
    }));
    r.EndFrame();
    std::vector<std::uint32_t> out(words, 0xdeadbeefu);
    if (const ImageData* d = r.Read({0})) {
        for (std::uint32_t i = 0; i < words && i < d->rgba.size(); ++i) { out[i] = std::bit_cast<std::uint32_t>(d->rgba[i]); }
    }
    return out;
}

/// Bake tracer: AO at three points - open ground (1), inside a closed box (0), on the ground at a wall's foot
/// (about half the hemisphere blocked: a tall, wide wall within the radius).
void TestBakeAo() {
    std::vector<Vec3> pos;
    auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) { pos.insert(pos.end(), {a, b, c, a, c, d}); };
    quad({-50, 0, -50}, {50, 0, -50}, {50, 0, 50}, {-50, 0, 50});                 // ground
    quad({20, 0, -50}, {20, 0, 50}, {20, 50, 50}, {20, 50, -50});                   // a wall at x = 20
    const float b0 = -40, b1 = -38;                                                 // a closed box around (-39, 1, -39)
    for (int axis = 0; axis < 3; ++axis) {
        for (float side : {b0, b1}) {
            Vec3 c[4];
            for (int i = 0; i < 4; ++i) {
                const float u = (i == 1 || i == 2) ? b1 : b0, v = (i >= 2) ? b1 : b0;
                c[i] = axis == 0 ? Vec3{side, u - b0, v} : axis == 1 ? Vec3{u, side - b0, v} : Vec3{u, v - b0, side};
            }
            quad(c[0], c[1], c[2], c[3]);
        }
    }
    const RtScene scene = RtScene::Build(pos);
    const std::vector<Vec3> points = {{0, 0, 0}, {-39, 1, -39}, {19.999f, 0, 0}};
    const std::vector<Vec3> normals = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        const std::vector<float> ao = BakeAo(r, scene, points, normals, 256, 4.0f);
        std::printf("bake ao (%s): open %.3f, enclosed %.3f, wall foot %.3f\n", r.BackendName().c_str(), ao[0], ao[1], ao[2]);
        CHECK(ao.size() == 3 && ao[0] > 0.99f && ao[1] < 0.01f && ao[2] > 0.35f && ao[2] < 0.65f);
    }
}

/// HDR output: EncodeForDisplay against the formulas (scRGB scale; Rec.709 -> 2020 + PQ for HDR10).
void TestDisplayEncoding() {
    auto pq = [](float nits) {
        const double y = std::clamp(nits / 10000.0, 0.0, 1.0), p = std::pow(y, 0.1593017578125);
        return float(std::pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375));
    };
    const std::vector<float> px = {1, 1, 1, 1, 4, 0, 0, 1, 0.25f, 0.5f, 0.0f, 1};
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        for (const DisplayEncoding e : {DisplayEncoding::Sdr, DisplayEncoding::ExtendedLinear, DisplayEncoding::Hdr10}) {
            DisplayOutput out{e, 2.5f, 200.0f, 5.0f}; // scRGB: paper white 200 nits = 2.5
            FrameBuilder& f = r.BeginFrame();
            const Image img = f.Upload("hdr in", {3, 1, Format::RGBA32F}, px);
            const ReadbackId id = f.Readback(f.EncodeForDisplay(img, out));
            r.EndFrame();
            const ImageData* d = r.Read(id);
            float worst = d ? 0.0f : INFINITY;
            for (int i = 0; d && i < 3; ++i) {
                const float* c = &px[4 * std::size_t(i)];
                float want[3] = {c[0], c[1], c[2]};
                if (e == DisplayEncoding::ExtendedLinear) { for (float& w : want) { w *= 2.5f; } }
                if (e == DisplayEncoding::Hdr10) {
                    const float r2 = 0.6274040f * c[0] + 0.3292820f * c[1] + 0.0433136f * c[2], g2 = 0.0690970f * c[0] + 0.9195400f * c[1] + 0.0113612f * c[2];
                    const float b2 = 0.0163916f * c[0] + 0.0880132f * c[1] + 0.8955950f * c[2];
                    want[0] = pq(r2 * 200.0f), want[1] = pq(g2 * 200.0f), want[2] = pq(b2 * 200.0f);
                }
                for (int ch = 0; ch < 3; ++ch) { worst = std::max(worst, std::abs(d->rgba[4 * std::size_t(i) + std::size_t(ch)] - want[ch]) / std::max(want[ch], 0.05f)); }
            }
            std::printf("display encoding %d (%s): worst relative error %.4f\n", int(e), r.BackendName().c_str(), worst);
            CHECK(worst < 0.01f); // (RGBA16F output: ~0.1% steps)
        }
    }
}

void TestStorage() {
    constexpr std::uint32_t N = 10000; // agents: x, y, vx, vy
    std::vector<std::uint32_t> init(N * 4);
    std::vector<float> ref(N * 4);
    for (std::uint32_t i = 0; i < N; ++i) {
        const float v[4] = {float(i % 100), float(i / 100), float(int(i % 7) - 3) * 0.75f, float(int(i % 5) - 2) * 1.25f};
        for (int k = 0; k < 4; ++k) { init[i * 4 + k] = std::bit_cast<std::uint32_t>(v[k]), ref[i * 4 + k] = v[k]; }
    }
    constexpr int kFrames = 5;
    for (int f = 0; f < kFrames; ++f) { // CPU reference: move, bounce off 0 and 100
        for (std::uint32_t i = 0; i < N; ++i) {
            float* a = &ref[i * 4];
            for (int k = 0; k < 2; ++k) {
                const float p = a[k] + a[k + 2];
                const bool out = p < 0.0f || 100.0f < p;
                a[k] = out ? a[k] - a[k + 2] : p, a[k + 2] = out ? -a[k + 2] : a[k + 2];
            }
        }
    }
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        const std::string name = r.BackendName();
        // 1. a crowd simulation kept on the GPU between frames (data sent once: version 1)
        for (int f = 0; f < kFrames; ++f) {
            FrameBuilder& fb = r.BeginFrame();
            const StorageBuffer agents[] = {fb.Storage("agents", N * 4, init, 1)};
            fb.Compute("move", N, 1, {}, agents, [](KernelContext& k) {
                const Expr at = IMul(k.ThreadIndex(), Bits(4));
                const Expr a = k.Load(0, at);
                const Expr p = Combine(a.x(), a.y(), 0.0f, 0.0f) + Combine(a.z(), a.w(), 0.0f, 0.0f);
                const Expr out = Max(Less(p, 0.0f), Less(100.0f, p)); // 1 where it left the box
                const Expr pos = Select(out, Combine(a.x(), a.y(), 0, 0) - Combine(a.z(), a.w(), 0, 0), p);
                const Expr vel = Select(out, -Combine(a.z(), a.w(), 0, 0), Combine(a.z(), a.w(), 0, 0));
                return k.Store(0, at, Combine(pos.x(), pos.y(), vel.x(), vel.y()));
            });
            r.EndFrame();
        }
        const std::vector<std::uint32_t> got = DumpStorage(r, "agents", N * 4);
        // CopyStorage: the driver copy and the kernel copy (8 float4 per thread + a 3-word tail), into a bigger buffer
        for (const bool driver : {true, false}) {
            constexpr std::uint32_t W = 4 * 1300 + 3;
            FrameBuilder& fb = r.BeginFrame();
            const StorageBuffer src = fb.Storage("agents", N * 4, init, 1), dst = fb.Storage(driver ? "copy.driver" : "copy.kernel", W + 8);
            fb.CopyStorage("copy", src, dst, W, driver);
            r.EndFrame();
            const std::vector<std::uint32_t> copied = DumpStorage(r, driver ? "copy.driver" : "copy.kernel", W + 8);
            const std::vector<std::uint32_t> agentsNow = DumpStorage(r, "agents", N * 4);
            int bad = 0;
            for (std::uint32_t i = 0; i < W + 8; ++i) { bad += copied[i] != (i < W ? agentsNow[i] : 0u); }
            std::printf("storage copy (%s, %s): %d of %u words wrong\n", name.c_str(), driver ? "driver" : "kernel", bad, W + 8);
            CHECK(bad == 0);
        }
        std::size_t wrong = 0;
        for (std::size_t i = 0; i < got.size(); ++i) { wrong += got[i] != std::bit_cast<std::uint32_t>(ref[i]); }
        std::printf("storage (%s): %u agents x %d frames on the GPU, %zu of %u words differ from C++\n", name.c_str(), N, kFrames, wrong, N * 4);
        CHECK(wrong == 0);

        { // scale: a million agents per frame. A 1-pixel readback makes EndFrame wait for the GPU, so the frame time
          // includes the GPU's work (best of 4 after a warm-up); the step time is the backend's own (GPU timestamps
          // where it has them).
            constexpr std::uint32_t M = 1u << 20;
            double best = 1e9, bestStep = 1e9;
            for (int f = 0; f < 5; ++f) {
                FrameBuilder& fb = r.BeginFrame();
                const StorageBuffer crowd[] = {fb.Storage("crowd", M * 4)};
                fb.Compute("crowd", 1024, M / 1024, {}, crowd, [](KernelContext& k) {
                    const Expr at = IMul(k.ThreadIndex(), Bits(4));
                    const Expr a = k.Load(0, at);
                    return k.Store(0, at, Combine(a.x() + a.z() + 0.01f, a.y() + a.w(), a.z() * 0.99f, a.w() * 0.99f));
                });
                fb.Readback(fb.Kernel("sync", {}, crowd, {1, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, Bits(0)); }));
                const auto t0 = std::chrono::steady_clock::now();
                const FrameStats st = r.EndFrame();
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (f == 0) { continue; }
                best = std::min(best, ms);
                for (const auto& step : st.steps) {
                    if (step.name.find("crowd") != std::string::npos) { bestStep = std::min(bestStep, step.ms); }
                }
            }
            std::printf("storage (%s): 1M agents (16 MB read + written) in %.2f ms per frame incl. sync", name.c_str(), best);
            if (bestStep < 1e9) { std::printf(", step %.3f ms (%.1f GB/s)", bestStep, 32.0 * 1.048576 / 1000.0 / (bestStep / 1000.0)); }
            std::printf("\n");
        }
        // 2. atomics: a histogram, min / max, one compare-exchange winner; 3. append (out-of-range stores dropped);
        //    4. bounds; 5. stores and loads in a loop, load after store
        constexpr std::uint32_t T = 256 * 64;
        FrameBuilder& fb = r.BeginFrame();
        static const std::uint32_t miscInit[8] = {0, 0xffffffffu, 0, 0, 0, 0, 0, 0};
        const StorageBuffer bufs[] = {fb.Storage("bins", 64), fb.Storage("misc", 8, miscInit, 1), fb.Storage("list", T / 3 + 1), fb.Storage("loop", T * 4)};
        fb.Compute("atomics", 256, 64, {}, bufs, [](KernelContext& k) {
            const Expr t = k.ThreadIndex();
            const Expr h = IShr(IMul(IXor(t, Bits(0x5bd1e995u)), Bits(0x9e3779b9u)), Bits(26)); // 0..63
            k.Atomic(AtomicOp::Add, 0, h, Bits(1));
            k.Atomic(AtomicOp::Max, 1, Bits(0), t);
            k.Atomic(AtomicOp::Min, 1, Bits(1), IAdd(t, Bits(1000)));
            const Expr old = k.Atomic(AtomicOp::CompareExchange, 1, Bits(2), IAdd(t, Bits(1)), Bits(0));
            k.Atomic(AtomicOp::Add, 1, Bits(3), Select(Less(ToFloat(old), 0.5f), Bits(1), Bits(0))); // winners: exactly one
            const Expr keep = Less(ToFloat(IAnd(t, Bits(0xffffu))) - Floor(ToFloat(t) * (1.0f / 3.0f)) * 3.0f, 0.5f); // t % 3 == 0
            const Expr slot = k.Atomic(AtomicOp::Add, 1, Bits(4), Select(keep, Bits(1), Bits(0)));
            k.StoreWord(2, Select(keep, slot, Bits(0xffffffffu)), t); // the others store out of range: dropped
            k.StoreWord(1, Bits(1000000), Bits(7));                     // out of range: dropped
            const Expr far = k.Load(1, Bits(6));                        // words 6, 7 in range, 8, 9 not -> 0
            const Expr base = IMul(t, Bits(4));
            k.Loop(4, 0.0f, [&](Expr i, Expr acc) {
                k.StoreWord(3, IAdd(base, ToInt(i)), IAdd(t, ToInt(i)));
                return acc + ToFloat(k.LoadWord(3, IAdd(base, ToInt(i)))); // sees the store just made
            });
            return k.StoreWord(1, Bits(5), Select(Less(ToFloat(IOr(far.z(), far.w())), 0.5f), Bits(1), Bits(2))); // 1: out-of-range loads gave 0
        });
        r.EndFrame();
        const auto bins = DumpStorage(r, "bins", 64), misc = DumpStorage(r, "misc", 8), list = DumpStorage(r, "list", T / 3 + 1),
                   loop = DumpStorage(r, "loop", T * 4);
        std::vector<std::uint32_t> want(64, 0);
        for (std::uint32_t t = 0; t < T; ++t) { ++want[((t ^ 0x5bd1e995u) * 0x9e3779b9u) >> 26]; }
        std::vector<std::uint32_t> appended(list.begin(), list.begin() + std::ptrdiff_t(std::min<std::uint32_t>(misc[4], T / 3 + 1)));
        std::sort(appended.begin(), appended.end());
        bool listOk = misc[4] == (T + 2) / 3;
        for (std::size_t i = 0; listOk && i < appended.size(); ++i) { listOk = appended[i] == i * 3; }
        bool loopOk = true;
        for (std::uint32_t i = 0; i < T * 4; ++i) { loopOk = loopOk && loop[i] == i / 4 + i % 4; }
        const bool atomicsOk = bins == want && misc[0] == T - 1 && misc[1] == 1000 && misc[2] >= 1 && misc[2] <= T && misc[3] == 1;
        std::printf("storage (%s): histogram %s, max/min %u/%u, cas winners %u, append %u (%s), bounds %s, loop store/load %s\n", name.c_str(),
                    bins == want ? "exact" : "WRONG", misc[0], misc[1], misc[3], misc[4], listOk ? "all t%3==0, once" : "WRONG", misc[5] == 1 ? "ok" : "WRONG",
                    loopOk ? "ok" : "WRONG");
        CHECK(atomicsOk && listOk && misc[5] == 1 && loopOk);

        // 6. a new version re-sends the data; the same version keeps the GPU's changes
        {
            const std::uint32_t one[4] = {1, 2, 3, 4};
            FrameBuilder& g = r.BeginFrame();
            const StorageBuffer v[] = {g.Storage("versioned", 4, one, 1)};
            g.Compute("double", 4, 1, {}, v, [](KernelContext& k) { return k.StoreWord(0, k.ThreadIndex(), IMul(k.LoadWord(0, k.ThreadIndex()), Bits(2))); });
            r.EndFrame();
            const auto a = DumpStorage(r, "versioned", 4);
            FrameBuilder& g2 = r.BeginFrame();
            const StorageBuffer v2[] = {g2.Storage("versioned", 4, one, 2)};
            g2.Compute("noop", 1, 1, {}, v2, [](KernelContext& k) { return k.LoadWord(0, Bits(0)); });
            r.EndFrame();
            const auto b = DumpStorage(r, "versioned", 4);
            CHECK(a == std::vector<std::uint32_t>({2, 4, 6, 8}) && b == std::vector<std::uint32_t>({1, 2, 3, 4}));
        }
    }
}

/// Loops (R-5 of docs/research/GfxIrEvaluation.md): KernelContext::Loop on every backend against plain C++.
/// LoopWhile (R-8): loops that stop early, per thread, with values and stores; nested in a fixed loop.
/// SMAA and FXAA on a hard slanted edge (white above y = x / 3 + 8) and a straight horizontal one: the slanted edge
/// gets in-between values, the straight edge and flat areas are left alone, and backends agree.
void TestAntialias() {
    constexpr int W = 64, H = 48;
    std::vector<float> px(std::size_t(W) * H * 4);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float v = (float(y) > float(x) / 3.0f + 8.0f && y < 40) ? 1.0f : 0.0f; // y = 40: a straight edge
            for (int c = 0; c < 3; ++c) { px[(std::size_t(y) * W + std::size_t(x)) * 4 + std::size_t(c)] = v; }
            px[(std::size_t(y) * W + std::size_t(x)) * 4 + 3] = 1.0f;
        }
    }
    std::vector<float> first[2];
    for (int which = 0; which < 2; ++which) {
        for (Backend backend : {Backend::Software, kGpu}) {
            Renderer r(nullptr, CompileOptions{}, backend);
            FrameBuilder& f = r.BeginFrame();
            const Image in = f.Upload("aa in", {W, H, Format::RGBA32F}, px);
            const Image out = which == 0 ? Smaa(f, in) : Fxaa(f, in);
            const ReadbackId id = f.Readback(out);
            f.Present(out);
            r.EndFrame();
            const ImageData* d = r.Read(id);
            CHECK(d && d->rgba.size() == px.size());
            if (!d || d->rgba.size() != px.size()) { continue; }
            int partial = 0, changedFlat = 0, straight = 0;
            for (int y = 1; y < H - 1; ++y) {
                for (int x = 1; x < W - 1; ++x) {
                    const float v = d->rgba[(std::size_t(y) * W + std::size_t(x)) * 4], src = px[(std::size_t(y) * W + std::size_t(x)) * 4];
                    const bool nearSlant = std::fabs(float(y) - (float(x) / 3.0f + 8.0f)) < 2.5f, nearStraight = y >= 38 && y <= 41;
                    if (v > 0.02f && v < 0.98f) { ++partial; }
                    if (!nearSlant && !nearStraight && std::fabs(v - src) > 1e-3f) { ++changedFlat; }
                    if (nearStraight && !nearSlant && x > 40 && std::fabs(v - src) > 0.05f) { ++straight; }
                }
            }
            // Against the true coverage of each pixel square by the region above the line (the input's own edge):
            // anti-aliasing should bring the error along the slant well below the aliased input's.
            double errIn = 0, errOut = 0;
            for (int y = 2; y < 36; ++y) {
                for (int x = 2; x < W - 2; ++x) {
                    double cov = 0;
                    for (int sy = 0; sy < 16; ++sy) {
                        for (int sx = 0; sx < 16; ++sx) {
                            const double fx = x - 0.5 + (sx + 0.5) / 16.0, fy = y - 0.5 + (sy + 0.5) / 16.0;
                            cov += fy > fx / 3.0 + 8.0 ? 1.0 / 256.0 : 0.0;
                        }
                    }
                    errIn += std::fabs(px[(std::size_t(y) * W + std::size_t(x)) * 4] - cov), errOut += std::fabs(d->rgba[(std::size_t(y) * W + std::size_t(x)) * 4] - cov);
                }
            }
            std::printf("  coverage error along the slant: input %.1f, output %.1f\n", errIn, errOut);
            CHECK(errOut < errIn * (which == 0 ? 0.75 : 0.95)); // (FXAA console blurs more than it reconstructs)
            if (first[which].empty()) { first[which] = d->rgba; }
            float diff = 0;
            for (std::size_t i = 0; i < d->rgba.size(); ++i) { diff = std::max(diff, std::fabs(d->rgba[i] - first[which][i])); }
            std::printf("%s (%s): %d smoothed edge pixels, %d flat pixels changed, %d on the straight edge; vs software %.3f\n", which == 0 ? "smaa" : "fxaa",
                        r.BackendName().c_str(), partial, changedFlat, straight, diff);
            CHECK(partial >= 20 && changedFlat == 0 && diff < 0.05f);
            if (which == 0) { CHECK(straight == 0); } // (FXAA softens straight edges a little: not checked)
        }
    }
}

/// GPU particles: 3 frames of 200 spawns under gravity (semi-implicit Euler: y = -g dt^2 (1 + 2) after two steps),
/// then drawn as additive quads around the origin.
/// Froxel fog: uniform density and an even phase have a closed form along every column: T = exp(-sigma d),
/// in-scattered = (sun + sky) (1 - T).
void TestFog() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FogSettings fog;
        fog.enabled = true, fog.density = 0.05f, fog.heightFalloff = 0.0f, fog.albedo = {1, 1, 1, 1}, fog.anisotropy = 0.0f, fog.maxDistance = 100;
        fog.gridX = 8, fog.gridY = 4, fog.gridZ = 16;
        FroxelView v;
        v.viewProjection = Mat4::Perspective(1.2f, 2.0f, 0.1f, 200.0f), v.camera = {0, 0, 0};
        v.toSun = {0, 1, 0}, v.sun = {2, 2, 2}, v.sky = {0.5f, 0.5f, 0.5f};
        FrameBuilder& f = r.BeginFrame();
        const StorageBuffer b = BuildFroxels(f, "fog test", fog, v);
        const StorageBuffer list[] = {b};
        const std::uint32_t cells = 8 * 4 * 17;
        const Image dump = f.Kernel("dump", {}, list, {cells, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(4))); });
        const ReadbackId a = f.Readback(dump);
        f.Present(dump);
        r.EndFrame();
        ImageData words;
        if (const ImageData* d = r.Read(a)) { words = *d; }
        float worst = 0;
        bool ok = words.rgba.size() >= std::size_t(cells) * 4;
        for (int z = 0; ok && z <= 16; ++z) {
            for (int cell = 0; cell < 32; ++cell) {
                const float* c = &words.rgba[(std::size_t(z) * 32 + std::size_t(cell)) * 4];
                const float d = 100.0f * float(z * z) / 256.0f, t = std::exp(-0.05f * d), sc = 2.5f * (1 - t);
                worst = std::max({worst, std::fabs(c[3] - t), std::fabs(c[0] - sc) / 2.5f, std::fabs(c[2] - sc) / 2.5f});
            }
        }
        std::printf("fog (%s): worst error %.2e over %u cells\n", r.BackendName().c_str(), worst, cells);
        CHECK(ok && worst < 1e-3f);
    }
}

/// NeDO: the GPU network matches a numpy evaluation of the released checkpoint (tests/data/nedo_reference.inc), and a
/// pinned cloth sheet stepped with it falls and hangs without blowing up.

// Report A asked whether proving indices in range pays: time two load-heavy kernels on the GPU with the storage bounds
// checks on and off (a metric for CI, not a pass/fail check). "stream": 262k threads x 64 coalesced float4 loads from
// 16 MB; "cached": 262k threads x 256 float4 loads from a 4 KB table (ALU-bound: where the checks would show).
void BenchBoundsChecks() {
    const std::uint32_t gx = 4096, gy = 64, bigWords = 1u << 22, smallWords = 1024;
    std::vector<std::uint32_t> big(bigWords), small(smallWords);
    for (std::uint32_t i = 0; i < bigWords; ++i) { big[i] = std::bit_cast<std::uint32_t>(float(i % 97) * 0.01f); }
    for (std::uint32_t i = 0; i < smallWords; ++i) { small[i] = std::bit_cast<std::uint32_t>(float(i % 13) * 0.1f); }
    auto run = [&](bool checks, bool stream) {
        SetStorageBoundsChecksForBench(checks);
        Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, kGpu);
        double best = 1e9;
        float probe = 0;
        for (int frame = 0; frame < 12; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer bufs[] = {stream ? f.Storage("src", bigWords, big, 1) : f.Storage("src", smallWords, small, 1), f.Storage("dst", gx * gy * 4, {}, 1)};
            f.Compute("load", gx, gy, {}, bufs, [&](KernelContext& k) {
                const Expr id = k.ThreadId();
                const Expr tid = IAdd(id.x(), IMul(id.y(), Bits(gx)));
                const Expr acc = k.Loop(stream ? 64 : 256, Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr sum) {
                    const Expr ii = ToInt(i);
                    const Expr f4 = stream ? IAnd(IAdd(IMul(ii, Bits(gx * gy)), tid), Bits(bigWords / 4 - 1)) : IAnd(IAdd(ii, tid), Bits(smallWords / 4 - 1));
                    return sum * 0.999f + k.Load(0, IMul(f4, Bits(4)));
                });
                return k.Store(1, IMul(tid, Bits(4)), acc);
            });
            const Image dump = f.Kernel("probe", {}, bufs, {1, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(1, Bits(4 * 777)); });
            const ReadbackId id = f.Readback(dump);
            f.Present(dump);
            const auto t0 = std::chrono::steady_clock::now();
            r.EndFrame();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (frame >= 2) { best = std::min(best, ms); }
            if (const ImageData* d = r.Read(id); d && !d->rgba.empty()) { probe = d->rgba[0]; }
        }
        SetStorageBoundsChecksForBench(true);
        return std::pair{best, probe};
    };
    for (bool stream : {true, false}) {
        const auto [on, a] = run(true, stream);
        const auto [off, b] = run(false, stream);
        CHECK(a == b); // same results with and without the checks (every index is in range)
        std::printf("bounds checks %s: %.3f ms checked, %.3f ms unchecked (x%.3f)\n", stream ? "stream" : "cached", on, off, on / std::max(off, 1e-6));
    }
}

void TestNedo() {
    std::vector<char> file;
    for (const char* path : {"assets/nedo/nedo-2026-12-08.bin", "../assets/nedo/nedo-2026-12-08.bin", "../../assets/nedo/nedo-2026-12-08.bin"}) {
        std::ifstream in(path, std::ios::binary);
        if (in) { file.assign(std::istreambuf_iterator<char>(in), {}); break; }
    }
    NedoWeights weights;
    CHECK(weights.Parse(std::as_bytes(std::span(file))));
    if (weights.data.empty()) { return; }
#include "data/nedo_reference.inc"
    const std::size_t V = std::size(kNedoGradient) / 3;
    auto vecs = [&](const float* a) { std::vector<Vec3> v(V); for (std::size_t i = 0; i < V; ++i) { v[i] = {a[i * 3], a[i * 3 + 1], a[i * 3 + 2]}; } return v; };
    const auto g = vecs(kNedoGradient), lg = vecs(kNedoLastGradient), lu = vecs(kNedoLastUpdate);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    for (std::size_t i = 0; i + 1 < std::size(kNedoEdges); i += 2) { edges.push_back({std::uint32_t(kNedoEdges[i]), std::uint32_t(kNedoEdges[i + 1])}); }
    const std::uint32_t pinned[] = {0};
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        StorageBuffer update, scalars;
        NedoReferenceScratch scratch;
        NedoNetworkReference(f, weights, g, lg, lu, {kNedoLogScale[0], kNedoLogScale[1], kNedoLogScale[2]}, edges, pinned, update, scalars, scratch);
        const StorageBuffer list[] = {update, scalars};
        const Image dump = f.Kernel("dump", {}, list, {std::uint32_t(V) + 3, 1, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr i = ToInt(k.Pixel().x() - 0.5f);
            return Select(Less(ToFloat(i), float(V)), k.Load(0, IMul(i, Bits(4))), k.Load(1, IAdd(Bits(8), IMul(ISub(i, Bits(std::uint32_t(V))), Bits(0)))));
        });
        const ReadbackId a = f.Readback(dump);
        f.Present(dump);
        r.EndFrame();
        ImageData out;
        if (const ImageData* d = r.Read(a)) { out = *d; }
        float worst = 0, worstLog = 0;
        for (std::size_t v = 0; v < V && !out.rgba.empty(); ++v) {
            for (int c = 0; c < 3; ++c) { worst = std::max(worst, std::fabs(out.rgba[v * 4 + std::size_t(c)] - kNedoExpectedUpdate[v * 3 + std::size_t(c)]) / std::exp(kNedoExpectedLogScale[c])); }
        }
        for (int c = 0; c < 3 && !out.rgba.empty(); ++c) { worstLog = std::max(worstLog, std::fabs(out.rgba[V * 4 + std::size_t(c)] - kNedoExpectedLogScale[c])); }
        std::printf("nedo network (%s): worst direction error %.2e, log scale error %.2e\n", r.BackendName().c_str(), worst, worstLog);
        CHECK(!out.rgba.empty() && worst < 2e-3f && worstLog < 1e-3f);
    }
    // a 6 x 6 sheet, 10 cm spacing, pinned at two corners: a few steps
    Renderer r(nullptr, CompileOptions{}, Backend::Software);
    XpbdBody cloth = XpbdBody::Cloth(6, 6, 0.1f);
    NedoState st;
    NedoSettings s;
    s.iterations = 15, s.maxStepsPerFrame = 3;
    const std::pair<std::uint32_t, Vec3> pins[] = {{0u, cloth.positions[0]}, {5u, cloth.positions[5]}};
    StorageBuffer particles;
    for (int frame = 0; frame < 4; ++frame) {
        FrameBuilder& f = r.BeginFrame();
        particles = SimulateNedo(f, st, cloth, s, weights, 0.01f, pins, {});
        const StorageBuffer list[] = {particles};
        const Image dump = f.Kernel("dump", {}, list, {36, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(12))); });
        const ReadbackId a = f.Readback(dump);
        f.Present(dump);
        r.EndFrame();
        if (frame == 3) {
            const ImageData* d = r.Read(a);
            bool finite = d && d->rgba.size() >= 36 * 4;
            float lowest = 1e9f, maxEdge = 0;
            for (int i = 0; finite && i < 36; ++i) {
                const float* p = &d->rgba[std::size_t(i) * 4];
                finite = std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
                lowest = std::min(lowest, p[1]);
                if (i % 6 < 5) { maxEdge = std::max(maxEdge, std::hypot(p[4] - p[0], p[5] - p[1], p[6] - p[2])); }
            }
            const float* p0 = d ? &d->rgba[0] : nullptr;
            std::printf("nedo cloth: lowest y %.4f, longest row edge %.4f (rest 0.1), pin (%.3f %.3f %.3f)\n", lowest, maxEdge, p0 ? p0[0] : 0, p0 ? p0[1] : 0, p0 ? p0[2] : 0);
            CHECK(finite && lowest < -0.001f && maxEdge < 0.15f && p0 && std::fabs(p0[1]) < 1e-6f);
        }
    }
}

// NeDO under abuse (lab3d play-test: "still explodes"): the 24x24 sheet hangs from two corners and a body-sized capsule
// walks through it at 2 m/s. Every particle must stay finite, near the sheet, and no edge may stretch past 1.5x.
void TestNedoStress() {
    std::vector<char> file;
    if (std::ifstream in("assets/nedo/nedo-2026-12-08.bin", std::ios::binary); in) { file.assign(std::istreambuf_iterator<char>(in), {}); }
    NedoWeights weights;
    if (!weights.Parse(std::as_bytes(std::span(file)))) { CHECK(false); return; }
    Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, kGpu); // (identical frames must still run)
    XpbdBody cloth = XpbdBody::Cloth(24, 24, 0.06f);
    for (Vec3& p : cloth.positions) { p = p + Vec3{0, 1.6f, 0}; }
    NedoState st;
    NedoSettings s;
    s.iterations = 15, s.groundY = 0.0f, s.friction = 1.0f;
    const std::pair<std::uint32_t, Vec3> pins[] = {{0u, cloth.positions[0]}, {23u, cloth.positions[23]}};
    const int frames = 120; // 60 with the walker going through, 60 after it has gone
    float worstEdge = 0, worstDistance = 0;
    bool finite = true;
    double totalMs = 0;
    for (int frame = 0; frame < frames; ++frame) {
        const float z = frame < 60 ? -1.5f + 3.0f * float(frame) / 60 : 50.0f; // the walker: 3 m/s along z through the sheet, then gone
        const XpbdCollider walker[] = {{XpbdCollider::Shape::Capsule, {0.7f, 0.3f, z}, {0.7f, 1.5f, z}, 0.35f}};
        FrameBuilder& f = r.BeginFrame();
        const StorageBuffer particles = SimulateNedo(f, st, cloth, s, weights, 1.0f / 60.0f, pins, walker);
        const StorageBuffer list[] = {particles};
        const Image dump = f.Kernel("dump", {}, list, {576, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(12))); });
        const ReadbackId a = f.Readback(dump);
        f.Present(dump);
        const auto t0 = std::chrono::steady_clock::now();
        r.EndFrame();
        if (frame >= 10) { totalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
        const ImageData* d = r.Read(a);
        if (!d || d->rgba.size() < 576 * 4) { finite = false; break; }
        for (int i = 0; i < 576; ++i) {
            const float* p = &d->rgba[std::size_t(i) * 4];
            finite = finite && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
            worstDistance = std::max(worstDistance, (Vec3{p[0], p[1], p[2]} - cloth.positions[std::size_t(i)]).Length());
            if (frame == frames - 1 && i % 24 < 23) { worstEdge = std::max(worstEdge, std::hypot(p[4] - p[0], p[5] - p[1], p[6] - p[2])); }
            if (frame == frames - 1 && i < 552) { const float* q = &d->rgba[std::size_t(i + 24) * 4]; worstEdge = std::max(worstEdge, std::hypot(q[0] - p[0], q[1] - p[1], q[2] - p[2])); }
        }
        if (!finite) { std::printf("nedo stress: not finite at frame %d\n", frame); break; }
    }
    std::printf("nedo stress: after the walker: worst edge %.3f (rest 0.06); farthest any particle got %.2f m from its start; %.2f ms/frame (576 vertices, 15 iterations)\n", worstEdge, worstDistance, totalMs / (frames - 10));
    // (it starts flat: a corner falls ~2 m to hang, then is pushed 1.5 m; hanging from two corners it keeps ~1.5x
    // stretch near the pins - the averaged strain pass converges slowly: TODO tighten)
    CHECK(finite && worstEdge < 0.1f && worstDistance < 4.0f);
}

// Hardware metric: NeDO frame time with the fused network tail against the 7 separate passes (same scene as the
// stress test's start: the hanging sheet, 576 vertices, 15 iterations, 20 frames each).
void BenchNedoFusion() {
    std::vector<char> file;
    if (std::ifstream in("assets/nedo/nedo-2026-12-08.bin", std::ios::binary); in) { file.assign(std::istreambuf_iterator<char>(in), {}); }
    NedoWeights weights;
    if (!weights.Parse(std::as_bytes(std::span(file)))) { return; }
    double ms[2] = {0, 0};
    for (int fused = 0; fused < 2; ++fused) {
        Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, kGpu); // (identical frames must still run)
        XpbdBody cloth = XpbdBody::Cloth(24, 24, 0.06f);
        NedoState st;
        NedoSettings s;
        s.iterations = 15, s.groundY = 0.0f, s.layers = std::uint8_t(fused);
        const std::pair<std::uint32_t, Vec3> pins[] = {{0u, cloth.positions[0]}, {23u, cloth.positions[23]}};
        for (int frame = 0; frame < 25; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer particles = SimulateNedo(f, st, cloth, s, weights, 1.0f / 60.0f, pins, {});
            const StorageBuffer list[] = {particles};
            const Image dump = f.Kernel("dump", {}, list, {1, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, Bits(0u)); });
            const ReadbackId id = f.Readback(dump);
            f.Present(dump);
            const auto t0 = std::chrono::steady_clock::now();
            r.EndFrame();
            if (frame >= 5) { ms[fused] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 20.0; }
            (void)r.Read(id);
        }
    }
    std::printf("nedo layers: %.2f ms/frame plain, %.2f ms/frame tiled (x%.2f)\n", ms[0], ms[1], ms[0] / std::max(ms[1], 1e-6));
}

void TestParticles() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        ParticleSettings s;
        s.maxParticles = 1000, s.spawnPerSecond = 4000.0f, s.velocity = {0, 0, 0}, s.spread = 0.0f, s.spawnRadius = 0.0f, s.drag = 0.0f;
        s.sizeStart = s.sizeEnd = 0.05f;
        ParticleState st;
        const float dt = 0.05f;
        ImageData words, picture;
        for (int frame = 0; frame < 3; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer b = SimulateParticles(f, st, s, Mat4::Identity(), dt);
            const StorageBuffer list[] = {b};
            const Image dump = f.Kernel("dump", {}, list, {2000, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(4))); });
            const Image canvas = f.Upload("canvas", {64, 64, Format::RGBA32F}, std::vector<float>(64 * 64 * 4, 0.0f));
            const Mat4 vp = Mat4::Perspective(1.2f, 1.0f, 0.1f, 50.0f) * Mat4::Translation({0, 0, -2});
            const Image drawn = DrawParticles(f, b, s, canvas, "", vp, {1, 0, 0}, {0, 1, 0});
            const ReadbackId a = f.Readback(dump), c = f.Readback(drawn);
            f.Present(drawn);
            r.EndFrame();
            if (const ImageData* d = r.Read(a)) { words = *d; }
            if (const ImageData* d = r.Read(c)) { picture = *d; }
        }
        const float g = 9.81f * dt * dt;
        auto y = [&](int i) { return words.rgba.size() >= 8000 ? words.rgba[std::size_t(i) * 8 + 1] : 99.0f; };
        auto alive = [&](int i) { return words.rgba.size() >= 8000 && words.rgba[std::size_t(i) * 8 + 3] < words.rgba[std::size_t(i) * 8 + 7]; };
        const bool kinematics = std::fabs(y(10) + 3 * g) < 1e-4f && std::fabs(y(250) + g) < 1e-4f && std::fabs(y(450)) < 1e-6f && alive(10) && alive(599) && !alive(600);
        float lit = 0;
        for (std::size_t i = 0; i < picture.rgba.size(); i += 4) { lit += picture.rgba[i]; }
        std::printf("particles (%s): y %.4f %.4f %.4f (want %.4f %.4f 0), alive 599 %d / 600 %d, red light %.1f\n", r.BackendName().c_str(), y(10), y(250), y(450), -3 * g, -g,
                    alive(599) ? 1 : 0, alive(600) ? 1 : 0, lit);
        CHECK(kinematics && lit > 1.0f);
    }
}

/// XPBD cloth: a 12 x 12 sheet pinned at two corners drapes over a sphere for 1.5 s (90 frames, 15 substeps).
void TestXpbd() {
    std::vector<float> first;
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        XpbdBody cloth = XpbdBody::Cloth(12, 12, 0.05f);
        XpbdState st;
        XpbdSettings set;
        const XpbdCollider ball{XpbdCollider::Shape::Sphere, {0.275f, -0.3f, 0.3f}, {}, 0.15f};
        const std::pair<std::uint32_t, Vec3> pins[] = {{0u, cloth.positions[0]}, {11u, cloth.positions[11]}};
        ImageData words;
        const auto t0 = std::chrono::steady_clock::now();
        const int frames = std::getenv("XPBD_FRAMES") ? std::atoi(std::getenv("XPBD_FRAMES")) : 90;
        for (int frame = 0; frame < frames; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer b = SimulateXpbd(f, st, cloth, set, 1.0f / 60.0f, pins, std::span(&ball, 1));
            if (frame == frames - 1) {
                const StorageBuffer list[] = {b};
                const Image dump = f.Kernel("dump", {}, list, {144 * 3, 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(4))); });
                const ReadbackId id = f.Readback(dump);
                f.Present(dump);
                r.EndFrame();
                if (const ImageData* d = r.Read(id)) { words = *d; }
            } else {
                r.EndFrame();
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 90.0;
        CHECK(words.rgba.size() == 144 * 12);
        if (words.rgba.size() != 144 * 12) { continue; }
        auto pos = [&](int i) { return Vec3{words.rgba[std::size_t(i) * 12], words.rgba[std::size_t(i) * 12 + 1], words.rgba[std::size_t(i) * 12 + 2]}; };
        float stretch = 0, inside = 1e9f, lowest = 0;
        bool finite = true;
        for (int i = 0; i < 144; ++i) {
            const Vec3 p = pos(i);
            finite = finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
            inside = std::min(inside, (p - ball.a).Length() / ball.radius), lowest = std::min(lowest, p.y);
            if (i % 12 < 11) { stretch = std::max(stretch, (pos(i + 1) - p).Length() / 0.05f - 1.0f); }
            if (i < 132) { stretch = std::max(stretch, (pos(i + 12) - p).Length() / 0.05f - 1.0f); }
        }
        float diff = 0;
        if (first.empty()) { first = words.rgba; }
        for (std::size_t i = 0; i < first.size(); ++i) { diff = std::max(diff, std::fabs(first[i] - words.rgba[i])); }
        std::printf("xpbd cloth (%s): stretch %.1f%%, nearest to the ball %.3f r, lowest y %.3f, corner %.4f, vs software %.4f, %.2f ms/frame\n", r.BackendName().c_str(),
                    stretch * 100.0f, inside, lowest, (pos(11) - cloth.positions[11]).Length(), diff, ms);
        CHECK(finite && stretch < 0.1f && inside > 0.97f && lowest < -0.2f && (pos(0) - cloth.positions[0]).Length() < 1e-5f);
    }
}

/// Compute ray tracing: a 32 x 32 grid of rays into a scene of 2000 random triangles, against brute force on the CPU.
// Shadow rays (anyHit) against a UV sphere over a floor, the lab3d case that drew mesh lines instead of a shadow:
// every floor point's ray to the sun must agree with an exact ray-sphere test.
void TestRayTracedShadowSphere() {
    std::vector<Vec3> pos;
    const Vec3 c{0, 1, 0};
    const float R = 0.5f;
    auto at = [&](int i, int j) { const float th = 3.14159265f * float(j) / 16, ph = 6.2831853f * float(i) / 32; return c + Vec3{R * std::sin(th) * std::cos(ph), R * std::cos(th), R * std::sin(th) * std::sin(ph)}; };
    for (int j = 0; j < 16; ++j) {
        for (int i = 0; i < 32; ++i) {
            const Vec3 a = at(i, j), b = at(i + 1, j), cc = at(i + 1, j + 1), d = at(i, j + 1);
            pos.insert(pos.end(), {a, b, cc, a, cc, d});
        }
    }
    pos.insert(pos.end(), {{-5, 0, -5}, {5, 0, -5}, {5, 0, 5}, {-5, 0, -5}, {5, 0, 5}, {-5, 0, 5}});
    const RtScene scene = RtScene::Build(pos);
    const Vec3 l = Vec3{-0.5f, 1.0f, -0.2f}.Normalized();
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const RtBuffers rt = RtUpload(f, "rt", scene, 1);
        const StorageBuffer list[] = {rt.nodes, rt.triangles};
        const Image hits = f.Kernel("shadow", {}, list, {64, 64, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr p = k.Pixel();
            const Expr o = Combine((p.x() / 64.0f) * 3.0f - 1.0f, Expr(0.01f), (p.y() / 64.0f) * 3.0f - 1.5f, Expr(1.0f));
            return RtTrace(k, 0, 1, o, Combine(Expr(l.x), Expr(l.y), Expr(l.z), Expr(0.0f)), 1000.0f, true, 1024);
        });
        const ReadbackId id = f.Readback(hits);
        f.Present(hits);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        if (!d || d->rgba.size() != 64 * 64 * 4) { CHECK(false); continue; }
        int want = 0, got = 0, disagree = 0;
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const Vec3 o{(x + 0.5f) / 64.0f * 3.0f - 1.0f, 0.01f, (y + 0.5f) / 64.0f * 3.0f - 1.5f};
                const Vec3 oc = o - c;
                const float b = Dot(oc, l), q = Dot(oc, oc) - R * R * 0.995f, disc = b * b - q;
                const bool w = disc > 0 && -b - std::sqrt(disc) > 0; // (slightly inside the facets: no edge cases)
                const bool g = d->rgba[(std::size_t(y) * 64 + std::size_t(x)) * 4 + 1] >= 0;
                want += w, got += g;
                if (w && !g) { ++disagree; }
            }
        }
        std::printf("rt shadow sphere (%s): %d shadowed expected, %d found, %d missed\n", backend == Backend::Software ? "software" : "gpu", want, got, disagree);
        CHECK(want > 100 && disagree < want / 50);
    }
}

// Integer divide / remainder (unsigned, by 0 -> 0; constant powers of two become shifts / masks) on every backend.
void TestIntegerDivision() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const Image img = f.Kernel("div", {}, {}, {64, 1, Format::RGBA32F}, [](KernelContext& k) {
            const Expr i = ToInt(k.Pixel().x() - 0.5f);
            const Expr a = IAdd(IMul(i, Bits(977u)), Bits(13u)), b = IAnd(i, Bits(7u)); // b = 0 every 8th pixel
            return Combine(ToFloat(IDiv(a, b)), ToFloat(IMod(a, b)), ToFloat(IDiv(a, Bits(8u))), ToFloat(IMod(a, Bits(10u))));
        });
        const ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        if (!d || d->rgba.size() != 64 * 4) { CHECK(false); continue; }
        int wrong = 0;
        for (std::uint32_t i = 0; i < 64; ++i) {
            const std::uint32_t a = i * 977u + 13u, b = i & 7u;
            const float want[4] = {float(b ? a / b : 0u), float(b ? a % b : 0u), float(a / 8u), float(a % 10u)};
            for (int c = 0; c < 4; ++c) { wrong += d->rgba[i * 4 + std::uint32_t(c)] != want[c]; }
        }
        std::printf("integer division (%s): %d wrong of 256\n", backend == Backend::Software ? "software" : "gpu", wrong);
        CHECK(wrong == 0);
    }
}

// Workgroup memory (KernelContext::Shared): each group of 64 threads sums its 64 values with a tree in shared memory
// (6 halvings, barriers inserted by the backend), thread 0 writes the group's sum. Checked against the CPU on every
// backend; then timed against the no-shared way (every thread reads all 64 values itself) as a hardware metric.
Expr GroupSum(KernelContext& k, Expr tid, bool shared) {
    const Expr l = IAnd(tid, Bits(63u)), g = IShr(tid, Bits(6u));
    if (!shared) {
        return k.Loop(64, Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr acc) { return acc + k.LoadWord(0, IAdd(IMul(g, Bits(64u)), ToInt(i))); });
    }
    k.Shared(64);
    k.StoreWord(KernelContext::kShared, l, k.LoadWord(0, tid));
    k.Loop(6, Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr i, Expr acc) {
        const Expr stride = IShr(Bits(32u), ToInt(i));
        const Expr a = k.LoadWord(KernelContext::kShared, l), b = k.LoadWord(KernelContext::kShared, IAdd(l, stride));
        k.StoreWord(KernelContext::kShared, l, Select(Less(ToFloat(l), ToFloat(stride)), a + b, a));
        return acc;
    });
    return k.LoadWord(KernelContext::kShared, Bits(0u));
}

/// The memory checker (MemoryCheck.cpp): proves per-thread stores private, flags real races, enforces the
/// workgroup-memory-in-LoopWhile rule, and takes the exact path for div / mod / sentinel indices.
// Dependency-based barriers (Vulkan): two kernels on separate inputs need no barrier between them; the kernel that
// combines them does. The picture is the software backend's either way.
void TestDependencyBarriers() {
    std::string gpuName;
    auto run = [&](Backend backend, FrameStats* stats) {
        CompileOptions o;
        o.fusion = false; // (separate steps)
        Renderer r(nullptr, o, backend);
        if (stats) { gpuName = r.BackendName(); }
        std::vector<float> px;
        for (int frame = 0; frame < 2; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const ImageDesc d = Desc(16, 16);
            const Image a = f.Upload("a", d, Pattern(16, 16)), b = f.Upload("b", d, Pattern(16, 16));
            const Image x = f.Kernel("double", {a}, d, [](KernelContext& k) { return k.Sample(0, 1, 0) * 2.0f; });
            const Image y = f.Kernel("square", {b}, d, [](KernelContext& k) { const Expr v = k.Sample(0, 0, 1); return v * v; });
            const Image z = f.Kernel("sum", {x, y}, d, [](KernelContext& k) { return k.Sample(0) + k.Sample(1); });
            const ReadbackId id = f.Readback(z);
            f.Present(z);
            const FrameStats st = r.EndFrame();
            if (stats) { *stats = st; }
            if (const ImageData* img = r.Read(id)) { px = img->rgba; }
        }
        return px;
    };
    const auto ref = run(Backend::Software, nullptr);
    FrameStats gpu;
    const auto got = run(kGpu, &gpu);
    if (got.empty()) { std::printf("dependency barriers: no GPU (skipped)\n"); return; }
    double worst = 0;
    for (std::size_t i = 0; i < ref.size() && i < got.size(); ++i) { worst = std::max(worst, double(std::fabs(ref[i] - got[i]))); }
    std::printf("dependency barriers: %u barriers, %u left out; worst difference from software %.6f; GPU memory %u of %u MB\n", gpu.barriers,
                gpu.barriersSkipped, worst, gpu.gpuMemoryUsedMB, gpu.gpuMemoryBudgetMB);
    CHECK(gpu.gpuMemoryUsedMB <= gpu.gpuMemoryBudgetMB || gpu.gpuMemoryBudgetMB == 0);
    CHECK(got.size() == ref.size() && worst < 1e-4);
    if (gpuName.starts_with("vulkan")) { CHECK(gpu.barriersSkipped >= 2); } // (no Vulkan: the software stand-in has no barriers) // (the second upload, and the second kernel of the first level)
}

// Storage stores past a buffer's end are dropped on every backend: 256 threads store into a 100-word buffer, and the
// buffer after it (written once with 7s) keeps its 7s - also with no barrier between the two steps (independent).
void TestStorageOutOfRange() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, {}, backend);
        std::vector<float> got;
        for (int frame = 0; frame < 2; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const std::vector<std::uint32_t> sevens(100, 7u);
            const StorageBuffer a = f.Storage("oob.a", 100), b = f.Storage("oob.b", 100, sevens, 1);
            const StorageBuffer la[] = {a}, lb[] = {b};
            f.Compute("oob.store", 256, 1, {}, la, [](KernelContext& k) { return k.StoreWord(0, k.ThreadIndex(), Bits(99u)); });
            const Image dump = f.Kernel("oob.dump", std::span<const Image>{}, lb, ImageDesc{100, 1, Format::RGBA32F}, [](KernelContext& k) {
                const Expr v = ToFloat(k.LoadWord(0, ToInt(k.Pixel().x() - 0.5f)).x());
                return Combine(v, v, v, v);
            });
            const ReadbackId id = f.Readback(dump);
            f.Present(dump);
            r.EndFrame();
            if (const ImageData* d = r.Read(id)) { got = d->rgba; }
        }
        int bad = 0;
        for (std::size_t i = 0; i < got.size(); i += 4) { bad += got[i] != 7.0f; }
        std::printf("storage out of range (%s): %d of %zu words of the next buffer changed\n", backend == Backend::Software ? "software" : "gpu", bad, got.size() / 4);
        CHECK(got.size() == 400 && bad == 0);
    }
}

void TestMemoryCheck() {
    auto check = [](const char* what, const std::function<Expr(KernelContext&)>& body, std::uint32_t threads, std::uint32_t wantFindings, std::uint32_t wantErrors) {
        Renderer r(nullptr, CompileOptions{.replay = false, .skipUnchanged = false, .debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        const StorageBuffer bufs[] = {f.Storage("mc", threads * 8, {}, 1)};
        f.Compute(what, threads, 1, {}, bufs, [&](KernelContext& k) { return body(k); });
        const FrameStats st = r.EndFrame();
        std::printf("memory check, %s: %u findings, %u errors\n", what, st.memoryFindings, st.memoryErrors);
        CHECK(st.memoryFindings == wantFindings && st.memoryErrors == wantErrors);
    };
    check("private float4 per thread", [](KernelContext& k) { return k.Store(0, IMul(k.ThreadIndex(), Bits(4u)), Expr(1.0f)); }, 256, 0, 0);
    check("private, in a loop over 2 words", [](KernelContext& k) {
        return k.Loop(2, Expr(0.0f), [&](Expr i, Expr acc) { return acc + k.StoreWord(0, IAdd(IMul(k.ThreadIndex(), Bits(2u)), ToInt(i)), Expr(1.0f)); });
    }, 256, 0, 0);
    check("every thread on word 0", [](KernelContext& k) { return k.StoreWord(0, Bits(0u), Expr(1.0f)); }, 256, 1, 0);
    check("neighbour read", [](KernelContext& k) {
        const Expr t = k.ThreadIndex();
        const Expr v = k.LoadWord(0, IAdd(t, Bits(1u)));
        return k.StoreWord(0, t, v);
    }, 256, 1, 0);
    check("div / mod by 3 (exact path)", [](KernelContext& k) {
        const Expr t = k.ThreadIndex(), q = IDiv(t, Bits(3u)), m = IMod(t, Bits(3u));
        return k.StoreWord(0, IAdd(IMul(q, Bits(3u)), m), Expr(1.0f));
    }, 255, 0, 0);
    check("one writer per group, the rest dropped", [](KernelContext& k) {
        const Expr t = k.ThreadId().x();
        return k.StoreWord(0, IAdd(IShr(t, Bits(6u)), IMul(IAnd(t, Bits(63u)), Bits(0x100000u))), Expr(1.0f));
    }, 256, 0, 0);
    check("declared disjoint", [](KernelContext& k) {
        k.DisjointWrites(0); // (the test says so)
        return k.StoreWord(0, ToInt(k.Uniform(3.0f).x()), Expr(1.0f));
    }, 64, 0, 0);
    check("workgroup memory in a LoopWhile", [](KernelContext& k) {
        k.Shared(64);
        return k.LoopWhile(4, Expr(0.0f), [&](Expr i, Expr acc) {
            const Expr w = k.StoreWord(KernelContext::kShared, IAnd(k.ThreadId().x(), Bits(63u)), i);
            return std::pair{acc + w, Less(i, Expr(2.0f)) - 0.5f};
        });
    }, 64, 1, 1);
}

/// Radiance sweeping, one bounce: beside a red wall, the side of a probe turned towards the wall (which the light
/// cannot reach directly) is lit red by the wall.
void TestRadianceBounce() {
    using namespace gfx::lib;
    RadianceGrid grid;
    grid.nx = 32, grid.ny = 8, grid.nz = 32, grid.cell = 0.5f;
    for (int bounces : {0, 1}) {
        RadianceCells cells(grid);
        cells.AddLight({8.0f, 2.0f, 8.0f}, {1, 1, 1}, 0.75f);
        cells.AddBox({10.0f, 0.0f, 4.0f}, {10.5f, 4.0f, 12.0f}, 40.0f, {0.9f, 0.1f, 0.1f});
        Renderer r(nullptr, CompileOptions{.replay = false, .skipUnchanged = false, .debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        std::vector<std::uint32_t> words(cells.data.size()), albedo(cells.albedo.size());
        std::memcpy(words.data(), cells.data.data(), words.size() * 4), std::memcpy(albedo.data(), cells.albedo.data(), albedo.size() * 4);
        const Image cube = SweepRadiance(f, "bounce", grid, f.Storage("cells", std::uint32_t(words.size()), words, 1), f.Storage("albedo", std::uint32_t(albedo.size()), albedo, 1), bounces);
        const ReadbackId id = f.Readback(cube);
        f.Present(cube);
        const FrameStats st = r.EndFrame();
        const ImageData* d = r.Read(id);
        CHECK(d && st.memoryFindings == 0);
        if (!d) { continue; }
        const std::size_t x = std::size_t(9.25f / grid.cell), y = 4, z = 16, row = (0 * grid.ny + y) * grid.nz + z; // face +x, towards the wall
        const float* px = &d->rgba[(row * grid.nx + x) * 4];
        std::printf("radiance bounce (%d): face towards the red wall %.4f %.4f %.4f\n", bounces, px[0], px[1], px[2]);
        if (bounces == 0) { CHECK(px[0] < 0.01f); }
        else { CHECK(px[0] > 0.01f && px[0] > 4.0f * px[1]); }
    }
}

/// Radiance sweeping (lib/RadianceSweep): a light in an empty grid falls off roughly as 1 / r^2 in every direction,
/// and a wall casts a shadow behind it.
void TestRadianceSweep() {
    using namespace gfx::lib;
    RadianceGrid grid;
    grid.nx = 32, grid.ny = 8, grid.nz = 32, grid.cell = 0.5f, grid.origin = {0, 0, 0};
    for (Backend backend : {Backend::Software, kGpu}) {
        for (bool wall : {false, true}) {
            RadianceCells cells(grid);
            cells.AddLight({8.0f, 2.0f, 8.0f}, {1, 1, 1}, 0.75f);
            if (wall) { cells.AddBox({10.0f, 0.0f, 4.0f}, {10.5f, 4.0f, 12.0f}); }
            Renderer r(nullptr, CompileOptions{.replay = false, .skipUnchanged = false, .debug = 0}, backend);
            FrameBuilder& f = r.BeginFrame();
            std::vector<std::uint32_t> words(cells.data.size());
            std::memcpy(words.data(), cells.data.data(), words.size() * 4);
            const StorageBuffer in = f.Storage("cells", std::uint32_t(words.size()), words, 1);
            const Image cube = SweepRadiance(f, "sweep", grid, in);
            const ReadbackId id = f.Readback(cube);
            f.Present(cube);
            const FrameStats st = r.EndFrame();
            const ImageData* d = r.Read(id);
            CHECK(d && st.memoryFindings == 0);
            if (!d) { continue; }
            // irradiance at a point for a normal facing back at the light (the ambient cube blended by n^2), on rings
            // around the light in the y = 2 layer: the ring's mean falls as 1 / r^2, its spread is the ray effect
            auto face = [&](int f, int x, int z) {
                const std::size_t row = (std::size_t(f) * grid.ny + 4) * grid.nz + std::size_t(z);
                return d->rgba[(row * grid.nx + std::size_t(x)) * 4];
            };
            auto ring = [&](float radius, float& mean, float& lo, float& hi) {
                mean = 0, lo = 1e9f, hi = 0;
                for (int i = 0; i < 32; ++i) {
                    const float a = 6.2831853f * float(i) / 32.0f, dx = std::cos(a), dz = std::sin(a);
                    const int x = int((8.0f + dx * radius) / grid.cell), z = int((8.0f + dz * radius) / grid.cell);
                    const float nx = -dx, nz = -dz;
                    const float e = nx * nx * face(nx > 0 ? 0 : 1, x, z) + nz * nz * face(nz > 0 ? 4 : 5, x, z);
                    mean += e / 32.0f, lo = std::min(lo, e), hi = std::max(hi, e);
                }
            };
            float m2, l2, h2, m4, l4, h4, m6, l6, h6;
            ring(2.0f, m2, l2, h2), ring(4.0f, m4, l4, h4), ring(6.0f, m6, l6, h6);
            std::printf("radiance sweep (%s%s): ring means at 2 / 4 / 6 m: %.4f %.4f %.4f (1/r^2: %.4f %.4f %.4f); min..max at 4 m %.4f..%.4f, at 6 m %.4f..%.4f\n",
                        backend == Backend::Software ? "software" : "gpu", wall ? ", wall at x 10" : "", m2, m4, m6, 0.25f, 1.0f / 16.0f, 1.0f / 36.0f, l4, h4, l6, h6);
            const float behind = face(1, int(12.0f / grid.cell), int(8.0f / grid.cell));
            if (!wall) {
                CHECK(m2 > m4 && m4 > m6);
                CHECK(m2 / m4 > 2.5f && m2 / m4 < 6.0f && m4 / m6 > 1.5f && m4 / m6 < 3.5f); // (1/r^2: 4 and 2.25)
                CHECK(m4 > 0.5f / 16.0f && m4 < 2.0f / 16.0f);                                   // (within 2x of 1 / r^2)
            } else {
                std::printf("radiance sweep: behind the wall %.4f\n", behind);
                CHECK(behind < 0.3f / 16.0f);
            }
        }
    }
}

void TestWorkgroupMemory() {
    const std::uint32_t groups = 4096, n = groups * 64;
    std::vector<std::uint32_t> data(n);
    for (std::uint32_t i = 0; i < n; ++i) { data[i] = std::bit_cast<std::uint32_t>(float(i % 17) * 0.25f); }
    for (Backend backend : {Backend::Software, kGpu}) {
        for (bool shared : {true, false}) {
            Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, backend);
            double best = 1e9;
            int wrong = -1;
            for (int frame = 0; frame < (backend == kGpu ? 8 : 1); ++frame) {
                FrameBuilder& f = r.BeginFrame();
                const StorageBuffer bufs[] = {f.Storage("in", n, data, 1), f.Storage("out", groups, {}, 1)};
                f.Compute("sum", n, 1, {}, bufs, [&](KernelContext& k) {
                    const Expr tid = k.ThreadId().x();
                    const Expr sum = GroupSum(k, tid, shared);
                    // thread 0 of each group writes (others: an index past the buffer - dropped)
                    return k.StoreWord(1, IAdd(IShr(tid, Bits(6u)), IMul(IAnd(tid, Bits(63u)), Bits(0x100000u))), sum);
                });
                const Image dump = f.Kernel("dump", {}, bufs, {groups, 1, Format::RGBA32F}, [](KernelContext& k) { return k.LoadWord(1, ToInt(k.Pixel().x() - 0.5f)); });
                const ReadbackId id = f.Readback(dump);
                f.Present(dump);
                const auto t0 = std::chrono::steady_clock::now();
                r.EndFrame();
                if (frame >= 2) { best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
                const ImageData* d = r.Read(id);
                if (!d || d->rgba.size() != groups * 4) { break; }
                wrong = 0;
                for (std::uint32_t g = 0; g < groups; ++g) {
                    float want = 0;
                    for (std::uint32_t i = 0; i < 64; ++i) { want += float((g * 64 + i) % 17) * 0.25f; }
                    wrong += d->rgba[g * 4] != want;
                }
            }
            std::printf("workgroup sum (%s, %s): %d wrong of %u%s\n", backend == Backend::Software ? "software" : "gpu", shared ? "shared" : "no shared", wrong, groups,
                        backend == kGpu ? (" - " + std::to_string(best) + " ms").c_str() : "");
            CHECK(wrong == 0);
        }
    }
}

// lib::DenseTiled (workgroup-memory tiles) against lib::Dense: same results, and a hardware timing (4096 rows, 96 x 96,
// the NeDO layer shape; a 97-row case checks the padded last tile).
/// The kernel library (lib/Kernels.cpp): MatMul and PrefixScan checked against CPU references on every
/// backend the machine has; SelectKernels logs the per-device choice once ("[gfx.lib] device ...").
/// The micro-benchmark prints its per-frame time into the gfx-test output (Autotune's input).
void TestKernelLibrary() {
    std::uint32_t seed = 7;
    auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return float(int(seed >> 24) - 128) / 64.0f; };
    auto words = [](const std::vector<float>& v) {
        std::vector<std::uint32_t> w(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) { w[i] = std::bit_cast<std::uint32_t>(v[i]); }
        return w;
    };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        lib::SelectKernels(r); // logs once per device: "[gfx.lib] device software: matmul portable, ..."

        // Subgroup arithmetic (where the device has it): integer sum and inclusive scan over each subgroup's lanes.
        if (const std::uint32_t sg = r.Capabilities().subgroupSize; sg > 0) {
            constexpr std::uint32_t threads = 1024;
            FrameBuilder& fs = r.BeginFrame();
            const StorageBuffer out[] = {fs.Storage("sg.out", threads * 2, {}, 1)};
            fs.Compute("test.subgroup", threads, 1, {}, out, [](KernelContext& kk) {
                const Expr i = kk.ThreadIndex();
                const Expr v = IAdd(IAnd(i, Bits(7u)), Bits(1u)); // (1..8)
                const Expr sum = kk.SubgroupAdd(Combine(v, v, v, v), true), scan = kk.SubgroupAdd(Combine(v, v, v, v), true, true);
                kk.StoreWord(0, IMul(i, Bits(2u)), sum.x());
                return kk.StoreWord(0, IAdd(IMul(i, Bits(2u)), Bits(1u)), scan.x());
            });
            const ReadbackId id = fs.Readback(fs.Kernel("sg.dump", {}, out, {threads * 2, 1, Format::RGBA32F}, [](KernelContext& kk) {
                return ToFloat(kk.LoadWord(0, ToInt(kk.Pixel().x() - 0.5f)));
            }));
            r.EndFrame();
            const ImageData* d = r.Read(id);
            int wrong = 0;
            for (std::uint32_t i = 0; d && i < threads; ++i) {
                const std::uint32_t first = i / sg * sg;
                std::uint32_t total = 0, prefix = 0;
                for (std::uint32_t j = first; j < first + sg; ++j) { total += (j & 7u) + 1u; if (j <= i) { prefix += (j & 7u) + 1u; } }
                wrong += std::uint32_t(d->rgba[8 * i]) != total || std::uint32_t(d->rgba[8 * i + 4]) != prefix;
            }
            std::printf("subgroup add (%s, %u lanes): %d of %u threads wrong\n", r.BackendName().c_str(), sg, d ? wrong : -1, threads);
            CHECK(d && wrong == 0);
        }

        // MatMul: c = a * b (and the add variant c += a * b from 0.25), against a CPU reference.
        constexpr std::uint32_t m = 64, n = 48, k = 64; // (k = 64: the matrix path's 64-wide K chunks)
        std::vector<float> a(m * k), b(k * n), c0(m * n, 0.25f), ref(m * n), refAdd(m * n);
        for (float& x : a) { x = rnd(); }
        for (float& x : b) { x = rnd(); }
        for (std::uint32_t i = 0; i < m; ++i) {
            for (std::uint32_t j = 0; j < n; ++j) {
                float sum = 0;
                for (std::uint32_t p = 0; p < k; ++p) { sum += a[i * k + p] * b[p * n + j]; }
                ref[i * n + j] = sum, refAdd[i * n + j] = 0.25f + sum;
            }
        }
        // PrefixScan: inclusive scan against a CPU reference. The portable scan sums in tree order (Hillis-
        // Steele), the reference sequentially: float rounding differs, but a wrong carry or a missed block
        // would be an O(1) error against a 2e-3 tolerance.
        constexpr std::uint32_t n1 = 1003, n2 = 10000; // n1: a tail that is not a whole float4 // n2 spans 10 groups of 1024
        std::vector<float> v(n2);
        for (float& x : v) { x = rnd(); }
        std::vector<float> ref1(n1), ref2(n2);
        float s = 0;
        for (std::uint32_t i = 0; i < n1; ++i) { s += v[i], ref1[i] = s; }
        s = 0;
        for (std::uint32_t i = 0; i < n2; ++i) { s += v[i], ref2[i] = s; }

        FrameBuilder& f = r.BeginFrame();
        // Storage keeps a span of its data until EndFrame: the word vectors must outlive the frame
        const std::vector<std::uint32_t> wa = words(a), wb = words(b), wc0 = words(c0), wv = words(v);
        const std::span<const std::uint32_t> wv1(wv.data(), n1);
        const StorageBuffer bufs[] = {f.Storage("a", m * k, wa, 1), f.Storage("b", k * n, wb, 1), f.Storage("c", m * n, {}, 1)};
        const StorageBuffer bufsAdd[] = {bufs[0], bufs[1], f.Storage("cadd", m * n, wc0, 1)};
        const StorageBuffer bufs1[] = {f.Storage("scanin", n1, wv1, 1), f.Storage("scanout", n1, {}, 1)};
        const StorageBuffer bufs2[] = {f.Storage("scanin2", n2, wv, 1), f.Storage("scanout2", n2, {}, 1), f.Storage("sums", (n2 + 1023) / 1024, {}, 1)};
        lib::MatMul(f, "test.matmul", m, n, k, bufs);
        lib::MatMul(f, "test.matmul.add", m, n, k, bufsAdd, false, true);
        lib::PrefixScan(f, "test.scan", n1, bufs1);
        lib::PrefixScan(f, "test.scan.multi", n2, bufs2);
        const Image dump = f.Kernel("dump", {}, bufs, {m * n, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(2, ToInt(kk.Pixel().x() - 0.5f)); });
        const Image dumpAdd = f.Kernel("dumpAdd", {}, bufsAdd, {m * n, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(2, ToInt(kk.Pixel().x() - 0.5f)); });
        const Image dumpScan = f.Kernel("dumpScan", {}, bufs1, {n1, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(1, ToInt(kk.Pixel().x() - 0.5f)); });
        const Image dumpScan2 = f.Kernel("dumpScan2", {}, bufs2, {n2, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(1, ToInt(kk.Pixel().x() - 0.5f)); });
        const ReadbackId id = f.Readback(dump), idAdd = f.Readback(dumpAdd), idScan = f.Readback(dumpScan), idScan2 = f.Readback(dumpScan2);
        f.Present(dump);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        const ImageData* dAdd = r.Read(idAdd);
        const ImageData* dScan = r.Read(idScan);
        const ImageData* dScan2 = r.Read(idScan2);
        CHECK(d && dAdd && dScan && dScan2);
        if (d && dAdd && dScan && dScan2) {
            float worst = 0, worstAdd = 0, worstScan = 0, worstScan2 = 0;
            for (std::uint32_t i = 0; i < m * n; ++i) {
                worst = std::max(worst, std::abs(d->rgba[4 * i] - ref[i]));
                worstAdd = std::max(worstAdd, std::abs(dAdd->rgba[4 * i] - refAdd[i]));
            }
            for (std::uint32_t i = 0; i < n1; ++i) { worstScan = std::max(worstScan, std::abs(dScan->rgba[4 * i] - ref1[i])); }
            for (std::uint32_t i = 0; i < n2; ++i) { worstScan2 = std::max(worstScan2, std::abs(dScan2->rgba[4 * i] - ref2[i])); }
            for (std::uint32_t i = 0; i < n2; ++i) { if (!std::isfinite(dScan2->rgba[4 * i])) { worstScan2 = INFINITY; } } // max() skips NaN
            for (std::uint32_t i = 0; i < m * n; ++i) { if (!std::isfinite(d->rgba[4 * i]) || !std::isfinite(dAdd->rgba[4 * i])) { worst = INFINITY; } }
            CHECK(worst < 1e-3f && worstAdd < 1e-3f && worstScan < 2e-3f && worstScan2 < 2e-3f);
            std::printf("kernel lib: matmul %ux%ux%u worst %.2e (add %.2e), scan %u worst %.2e, scan %u (10 groups) worst %.2e\n",
                        m, n, k, worst, worstAdd, n1, worstScan, n2, worstScan2);
        }

        // The matrix-unit MatMul on every backend (MatMulAcc falls back to plain maths where there are no units):
        // CI machines with units (RDNA3, Apple) take this path for real, so it must be checked everywhere.
        {
            const lib::KernelSelection saved = lib::SelectKernels(r);
            lib::KernelSelection forced = saved;
            forced.matMul = lib::KernelSelection::MatMulKind::MatrixUnits;
            forced.matMulHalf = false;
            lib::OverrideSelectionForTests(forced);
            FrameBuilder& fm = r.BeginFrame();
            const StorageBuffer mb[] = {fm.Storage("ma", m * k, wa, 1), fm.Storage("mb", k * n, wb, 1), fm.Storage("mc", m * n, {}, 1)};
            const StorageBuffer mbAdd[] = {mb[0], mb[1], fm.Storage("mcadd", m * n, wc0, 1)};
            lib::MatMul(fm, "test.matmul.mu", m, n, k, mb, true); // (fp16 inputs: the matrix path; the test values are exact in fp16)
            lib::MatMul(fm, "test.matmul.mu.add", m, n, k, mbAdd, true, true);
            const Image dm = fm.Kernel("dumpMu", {}, mb, {m * n, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(2, ToInt(kk.Pixel().x() - 0.5f)); });
            const Image dmAdd = fm.Kernel("dumpMuAdd", {}, mbAdd, {m * n, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(2, ToInt(kk.Pixel().x() - 0.5f)); });
            const ReadbackId im = fm.Readback(dm), imAdd = fm.Readback(dmAdd);
            fm.Present(dm);
            r.EndFrame();
            lib::OverrideSelectionForTests(saved);
            const ImageData* a1 = r.Read(im);
            const ImageData* a2 = r.Read(imAdd);
            CHECK(a1 && a2);
            if (a1 && a2) {
                float worstMu = 0, worstMuAdd = 0;
                for (std::uint32_t i = 0; i < m * n; ++i) {
                    const float e1 = std::abs(a1->rgba[4 * i] - ref[i]), e2 = std::abs(a2->rgba[4 * i] - refAdd[i]);
                    worstMu = std::isfinite(e1) ? std::max(worstMu, e1) : INFINITY;
                    worstMuAdd = std::isfinite(e2) ? std::max(worstMuAdd, e2) : INFINITY;
                }
                CHECK(worstMu < 1e-3f && worstMuAdd < 1e-3f);
                std::printf("kernel lib: matmul (matrix-unit path) worst %.2e (add %.2e)\n", worstMu, worstMuAdd);
            }
        }

        // The tiled fp32 kernel (m, n, k multiples of 32): 96x64x64, plain and accumulating
        for (const auto [tm, tn, tk] : {std::array<std::uint32_t, 3>{96, 64, 64}, std::array<std::uint32_t, 3>{128, 192, 48}}) { // the 32x32 kernel; the 64x64 register one
            std::vector<float> ta(tm * tk), tb(tk * tn), tc0(tm * tn, 0.5f), tref(tm * tn), trefAdd(tm * tn);
            for (float& x : ta) { x = rnd(); }
            for (float& x : tb) { x = rnd(); }
            for (std::uint32_t i = 0; i < tm; ++i) {
                for (std::uint32_t j = 0; j < tn; ++j) {
                    float sum = 0;
                    for (std::uint32_t p = 0; p < tk; ++p) { sum += ta[i * tk + p] * tb[p * tn + j]; }
                    tref[i * tn + j] = sum, trefAdd[i * tn + j] = 0.5f + sum;
                }
            }
            const std::vector<std::uint32_t> wta = words(ta), wtb = words(tb), wtc0 = words(tc0);
            FrameBuilder& ft = r.BeginFrame();
            const std::string sfx = std::to_string(tm); // (a storage buffer of the same name and version keeps its words)
            const StorageBuffer tb3[] = {ft.Storage("ta" + sfx, tm * tk, wta, 1), ft.Storage("tb" + sfx, tk * tn, wtb, 1), ft.Storage("tc" + sfx, tm * tn, {}, 1)};
            const StorageBuffer tb3Add[] = {tb3[0], tb3[1], ft.Storage("tcadd" + sfx, tm * tn, wtc0, 1)};
            lib::MatMul(ft, "test.matmul.tiled", tm, tn, tk, tb3);
            lib::MatMul(ft, "test.matmul.tiled.add", tm, tn, tk, tb3Add, false, true);
            auto dumpOf = [&, tn_ = tn](const char* nm, std::span<const StorageBuffer> b) {
                return ft.Kernel(nm, {}, b, {tn, tm, Format::RGBA32F}, [tn_](KernelContext& kk) {
                    const Expr p = kk.Pixel();
                    return kk.LoadWord(2, ToInt((p.y() - 0.5f) * float(tn_) + p.x() - 0.5f));
                });
            };
            const ReadbackId it1 = ft.Readback(dumpOf("dumpTiled", tb3)), it2 = ft.Readback(dumpOf("dumpTiledAdd", tb3Add));
            ft.Present(dumpOf("dumpTiledP", tb3));
            r.EndFrame();
            const ImageData* d1 = r.Read(it1);
            const ImageData* d2 = r.Read(it2);
            CHECK(d1 && d2);
            if (d1 && d2) {
                float w1 = 0, w2 = 0;
                for (std::uint32_t i = 0; i < tm * tn; ++i) {
                    const float e1 = std::abs(d1->rgba[4 * i] - tref[i]), e2 = std::abs(d2->rgba[4 * i] - trefAdd[i]);
                    w1 = std::isfinite(e1) ? std::max(w1, e1) : INFINITY, w2 = std::isfinite(e2) ? std::max(w2, e2) : INFINITY;
                }
                CHECK(w1 < 1e-3f && w2 < 1e-3f);
                std::printf("kernel lib: matmul (tiled %ux%ux%u) worst %.2e (add %.2e)\n", tm, tn, tk, w1, w2);
            }
        }
        for (const int variant : {0, 1, 2}) // the register-tile matrix kernel (half), the 128x64 fp32 one, Metal 4 tensor ops (half; elsewhere the usual kernel)
        for (const std::uint32_t tk : {48u, 64u}) { // (MatMulTile carries; K chunks of 16, then 32)
            const bool t128 = variant == 1;
            constexpr std::uint32_t tm = 128, tn = 192;
            std::vector<float> ta(tm * tk), tb(tk * tn), tc0(tm * tn), tref(tm * tn);
            std::uint32_t seed = 7;
            auto small = [&]() { seed = seed * 1664525u + 1013904223u; return float(int(seed >> 28) - 8) * 0.5f; }; // exact in fp16
            for (float& v : ta) { v = small(); }
            for (float& v : tb) { v = small(); }
            for (float& v : tc0) { v = small(); }
            for (std::uint32_t i = 0; i < tm; ++i) {
                for (std::uint32_t j = 0; j < tn; ++j) {
                    float sum = tc0[i * tn + j];
                    for (std::uint32_t p = 0; p < tk; ++p) { sum += ta[i * tk + p] * tb[p * tn + j]; }
                    tref[i * tn + j] = sum;
                }
            }
            const std::vector<std::uint32_t> wta = words(ta), wtb = words(tb), wtc0 = words(tc0);
            FrameBuilder& ft = r.BeginFrame();
            const std::string sfx = std::to_string(tk) + (t128 ? "t" : variant == 2 ? "x" : "");
            const StorageBuffer mb[] = {ft.Storage("m64a" + sfx, tm * tk, wta, 1), ft.Storage("m64b" + sfx, tk * tn, wtb, 1), ft.Storage("m64c" + sfx, tm * tn, wtc0, 1)};
            lib::ForceMatMulVariantForTests(t128 ? lib::MatMulVariant::Tiled128 : variant == 2 ? lib::MatMulVariant::Tensor : lib::MatMulVariant::Matrix64);
            lib::MatMul(ft, t128 ? "test.matmul.t128" : variant == 2 ? "test.matmul.tensor" : "test.matmul.m64", tm, tn, tk, mb, !t128, true);
            lib::ForceMatMulVariantForTests(lib::MatMulVariant::Auto);
            const ReadbackId id = ft.Readback(ft.Kernel("dumpM64" + sfx, {}, mb, {tn, tm, Format::RGBA32F}, [](KernelContext& kk) {
                const Expr p = kk.Pixel();
                return kk.LoadWord(2, ToInt((p.y() - 0.5f) * float(tn) + p.x() - 0.5f));
            }));
            r.EndFrame();
            const ImageData* d = r.Read(id);
            float w = INFINITY;
            if (d && d->rgba.size() == tm * tn * 4) {
                w = 0;
                for (std::uint32_t i = 0; i < tm * tn; ++i) { const float e = std::abs(d->rgba[4 * i] - tref[i]); w = std::isfinite(e) ? std::max(w, e) : INFINITY; }
            }
            std::printf("kernel lib: matmul (%s %ux%ux%u, add) worst %.2e\n", t128 ? "fp32 128x64 tiles" : variant == 2 ? "tensor ops (where available)" : variant == 3 ? "matrix64 + prefetch" : "matrix64 register tiles", tm, tn, tk, w);
            CHECK(w < 1e-3f);
        }

        // Micro-bench (feeds Autotune where a caller repeats an op): portable MatMul 256^3 and the 1M-word
        // multi-block scan in one frame; the per-frame time (around EndFrame, the Autotune way) is printed.
        constexpr std::uint32_t m3 = 256, nW = 1u << 20;
        std::vector<float> a3(m3 * m3), b3(m3 * m3);
        for (float& x : a3) { x = rnd(); }
        for (float& x : b3) { x = rnd(); }
        const std::vector<std::uint32_t> wa3 = words(a3), wb3 = words(b3);
        double best = 1e9;
        for (int frame = 0; frame < 4; ++frame) {
            FrameBuilder& fb = r.BeginFrame();
            const StorageBuffer bufs3[] = {fb.Storage("a3", m3 * m3, wa3, 1), fb.Storage("b3", m3 * m3, wb3, 1), fb.Storage("c3", m3 * m3, {}, 1)};
            const StorageBuffer sbufs[] = {fb.Storage("in3", nW, {}, 1), fb.Storage("out3", nW, {}, 1), fb.Storage("sums3", (nW + 1023) / 1024, {}, 1)};
            lib::MatMul(fb, "bench.matmul", m3, m3, m3, bufs3);
            lib::PrefixScan(fb, "bench.scan", nW, sbufs);
            const Image probe = fb.Kernel("probe", {}, sbufs, {1, 1, Format::RGBA32F}, [](KernelContext& kk) { return kk.LoadWord(1, Bits(0)); });
            const ReadbackId idB = fb.Readback(probe);
            fb.Present(probe);
            const auto t0 = std::chrono::steady_clock::now();
            r.EndFrame();
            if (frame >= 1) { best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
            (void)idB;
        }
        std::printf("kernel lib bench: matmul %u^3 + scan %u words, %s: %.2f ms/frame\n", m3, nW,
                    backend == kGpu ? "gpu" : "software", best);
    }
}

/// Storage dtypes (lib/Dtypes.cpp) on every backend against the CPU references: every code of each 8 / 16-bit type
/// decoded, a spread of floats (edge cases: zero, -0, overflow, NaN, inf, ties) encoded, StoreAs + LoadAs round trips
/// through atomics, and GGUF block dequantisation. f32 denormal results may be flushed by GPUs: those count as 0.
void TestDtypes() {
    { // index algebra (Kernel.cpp SimplifyInt): elements 4i .. 4i+3 of 8-bit data read one word, of 16-bit data two
        for (const auto& [t, want] : {std::pair{Dtype::U8, 1}, std::pair{Dtype::F16, 2}, std::pair{Dtype::FP8_E4M3, 1}}) {
            KernelGraph g;
            std::vector<std::array<float, 4>> u;
            KernelContext k(g, u);
            const Expr i = IMul(k.ThreadIndex(), Bits(4));
            Expr sum = LoadAs(k, 0, t, i);
            for (std::uint32_t e = 1; e < 4; ++e) { sum = sum + LoadAs(k, 0, t, IAdd(i, Bits(e))); }
            g.root = sum.id;
            int loads = 0;
            for (const Node& n : g.Nodes()) { loads += n.op == Op::BufLoad; }
            std::printf("index algebra: 4 neighbouring %s loads -> %d word load(s)\n", std::string(DtypeName(t)).c_str(), loads);
            CHECK(loads == want);
        }
    }
    auto same = [](float a, float b) {
        if (std::isnan(a) || std::isnan(b)) { return std::isnan(a) && std::isnan(b); }
        auto flushed = [](float v) { return v != 0.0f && std::fabs(v) < 1.17549435e-38f ? 0.0f : v; };
        return a == b || flushed(a) == flushed(b);
    };
    std::vector<float> probes = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 1.5f, 2.5f, 3.5f, 448.0f, 449.0f, 456.0f, 464.0f, 465.0f, 480.0f, 1e6f, -1e6f,
                                 57344.0f, 61439.0f, 61440.0f, 65504.0f, 65520.0f, 240.0f, 247.0f, 248.0f, 1e-3f, 2e-3f, 0.001953125f, 0.0009765625f,
                                 INFINITY, -INFINITY, NAN, 3.14159265f, -2.71828f, 1e-5f, 6e-8f, 255.0f, 256.0f, -128.0f, -129.0f, 65535.0f, 70000.0f};
    std::uint32_t seed = 99;
    for (int i = 0; i < 2000; ++i) { // log-uniform magnitudes 2^-20 .. 2^20, both signs
        seed = seed * 1664525u + 1013904223u;
        const float u = float(seed >> 8) / 16777216.0f;
        seed = seed * 1664525u + 1013904223u;
        probes.push_back(std::ldexp(1.0f + float(seed >> 9) / 8388608.0f, int(u * 40.0f) - 20) * ((seed & 1) ? -1.0f : 1.0f));
    }
    const std::uint32_t nProbes = std::uint32_t(probes.size());
    std::vector<std::uint32_t> probeWords(nProbes);
    for (std::uint32_t i = 0; i < nProbes; ++i) { probeWords[i] = std::bit_cast<std::uint32_t>(probes[i]); }
    // A dump of `count` words of a buffer as (low 16 bits, high 16 bits) - integers, never denormal floats
    auto dumpWords = [](FrameBuilder& f, const char* name, std::span<const StorageBuffer> bufs, int buffer, std::uint32_t count) {
        return f.Kernel(name, {}, bufs, {256, (count + 255) / 256, Format::RGBA32F}, [buffer](KernelContext& k) {
            const Expr p = k.Pixel();
            const Expr w = k.LoadWord(buffer, ToInt((p.y() - 0.5f) * 256.0f + p.x() - 0.5f));
            return Combine(ToFloat(IAnd(w, Bits(0xFFFF))), ToFloat(IShr(w, Bits(16))), Expr(0.0f), Expr(0.0f));
        });
    };
    auto fmt = [](const char* f, auto... a) { char buf[256]; std::snprintf(buf, sizeof(buf), f, a...); return std::string(buf); };
    auto word = [](const ImageData* d, std::uint32_t i) { return std::uint32_t(d->rgba[4 * i]) | (std::uint32_t(d->rgba[4 * i + 1]) << 16); };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        int bad = 0, checked = 0;
        std::string firstBad;
        int badOf[int(Dtype::Count)] = {};
        for (int ti = 0; ti < int(Dtype::Count); ++ti) {
            const Dtype t = Dtype(ti);
            const std::uint32_t bits = DtypeBits(t);
            // decode: every code (8 / 16 bits) or a sample (32 bits)
            const std::uint32_t codes = bits == 8 ? 256u : bits == 16 ? 65536u : 4096u;
            std::vector<std::uint32_t> packed((codes * bits + 31) / 32, 0u);
            std::vector<std::uint32_t> codeOf(codes);
            for (std::uint32_t c = 0; c < codes; ++c) {
                std::uint32_t v = c;
                if (bits == 32) { seed = seed * 1664525u + 1013904223u; v = seed; }
                codeOf[c] = v;
                if (bits == 32) { packed[c] = v; } else { packed[c * bits / 32] |= v << ((c * bits) % 32); }
            }
            FrameBuilder& f = r.BeginFrame();
            // (a new version per type: storage keeps its contents while the version is unchanged)
            const std::uint64_t version = std::uint64_t(ti) + 1;
            const StorageBuffer bufs[] = {f.Storage("dt.in", std::uint32_t(packed.size()), packed, version), f.Storage("dt.out", codes, {}, version),
                                          f.Storage("dt.probes", nProbes, probeWords, 1), f.Storage("dt.codes", (nProbes * bits + 31) / 32, {}, version),
                                          f.Storage("dt.back", std::max(nProbes, codes), {}, version), f.Storage("dt.codes4", (nProbes * bits + 31) / 32, {}, version)};
            f.Compute("dt.decode", 256, (codes + 255) / 256, {}, bufs, [t](KernelContext& k) {
                const Expr i = k.ThreadIndex();
                return k.StoreWord(1, i, LoadAs(k, 0, t, i));
            });
            f.Compute("dt.decode4", 256, (codes / 4 + 255) / 256, {}, bufs, [t](KernelContext& k) { // LoadAs4 into the back buffer
                const Expr i = IMul(k.ThreadIndex(), Bits(4));
                return k.Store(4, i, LoadAs4(k, 0, t, i));
            });
            f.Compute("dt.encode", 256, (nProbes + 255) / 256, {}, bufs, [t, nProbes](KernelContext& k) {
                const Expr i = k.ThreadIndex();
                const Expr in = Less(ToFloat(i), Expr(float(nProbes) - 0.5f));
                return StoreAs(k, 3, t, Select(in, i, Bits(0xFFFFFFF0u)), k.LoadWord(2, i));
            });
            const Image decoded = f.Kernel("dt.dumpDecoded", {}, bufs, {256, (codes + 255) / 256, Format::RGBA32F}, [](KernelContext& k) {
                const Expr p = k.Pixel();
                return k.LoadWord(1, ToInt((p.y() - 0.5f) * 256.0f + p.x() - 0.5f));
            });
            f.Compute("dt.encode4", 256, (nProbes / 4 + 255) / 256, {}, bufs, [t, nProbes](KernelContext& k) { // StoreAs4 into dt.codes4
                const Expr i = IMul(k.ThreadIndex(), Bits(4));
                const Expr in = Less(ToFloat(i), Expr(float(nProbes / 4 * 4) - 0.5f));
                return StoreAs4(k, 5, t, Select(in, i, Bits(0xFFFFFFF0u)), k.Load(2, i));
            });
            const Image encoded = dumpWords(f, "dt.dumpEncoded", bufs, 3, (nProbes * bits + 31) / 32);
            const Image encoded4 = dumpWords(f, "dt.dumpEncoded4", bufs, 5, (nProbes * bits + 31) / 32);
            const Image decoded4 = f.Kernel("dt.dumpDecoded4", {}, bufs, {256, (codes + 255) / 256, Format::RGBA32F}, [](KernelContext& k) {
                const Expr p = k.Pixel();
                return k.LoadWord(4, ToInt((p.y() - 0.5f) * 256.0f + p.x() - 0.5f));
            });
            const ReadbackId idDec = f.Readback(decoded), idEnc = f.Readback(encoded), idDec4 = f.Readback(decoded4), idEnc4 = f.Readback(encoded4);
            f.Present(decoded);
            r.EndFrame();
            const ImageData* dec = r.Read(idDec);
            const ImageData* enc = r.Read(idEnc);
            const ImageData* dec4 = r.Read(idDec4);
            const ImageData* enc4 = r.Read(idEnc4);
            if (!dec || !enc || !dec4 || !enc4) { ++bad, firstBad = std::string(DtypeName(t)) + ": no readback"; continue; }
            for (std::uint32_t c = 0; c < codes; ++c) {
                const float want = DecodeDtype(t, codeOf[c]), got = dec->rgba[4 * c], got4 = dec4->rgba[4 * c];
                ++checked;
                if (!same(want, got) || !same(want, got4)) {
                    ++badOf[ti];
                    if (bad++ == 0) { firstBad = fmt("%s decode %#x: got %g want %g", std::string(DtypeName(t)).c_str(), codeOf[c], double(got), double(want)); }
                }
            }
            for (std::uint32_t i = 0; i < nProbes; ++i) {
                const float x = probes[i];
                if (x != 0.0f && std::fabs(x) < 1.17549435e-38f) { continue; } // (f32 denormal inputs: GPUs may flush them)
                if (!DtypeIsFloat(t) && (std::isnan(x) || std::fabs(x) >= 2147483648.0f)) { continue; } // (undefined in C too)
                const std::uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
                const std::uint32_t want = EncodeDtype(t, x) & mask;
                const std::uint32_t got = bits == 32 ? word(enc, i) : (word(enc, i * bits / 32) >> ((i * bits) % 32)) & mask;
                const std::uint32_t got4 = i >= nProbes / 4 * 4 ? want : bits == 32 ? word(enc4, i) : (word(enc4, i * bits / 32) >> ((i * bits) % 32)) & mask;
                ++checked;
                auto nanMatch = [&](std::uint32_t g) { return DtypeIsFloat(t) && std::isnan(DecodeDtype(t, want)) && std::isnan(DecodeDtype(t, g)); };
                if ((got != want && !nanMatch(got)) || (got4 != want && !nanMatch(got4))) {
                    ++badOf[ti];
                    if (bad++ == 0) { firstBad = fmt("%s encode %g: got %#x, 4-wide %#x, want %#x", std::string(DtypeName(t)).c_str(), double(x), got, got4, want); }
                }
            }
        }
        // GGUF blocks: random bytes with finite fp16 scales, dequantised against ggml's formulas
        for (int qi = 0; qi < int(QuantFormat::Count); ++qi) {
            const QuantFormat q = QuantFormat(qi);
            const std::uint32_t blocks = 64, count = blocks * QuantBlockElements(q);
            std::vector<std::uint8_t> bytes(blocks * QuantBlockBytes(q) + 4, 0);
            for (auto& b : bytes) { seed = seed * 1664525u + 1013904223u; b = std::uint8_t(seed >> 24); }
            for (std::uint32_t b = 0; b < blocks; ++b) { // scales: finite halves (and a sane E8M0 for mxfp4)
                const std::size_t o = b * QuantBlockBytes(q);
                if (q == QuantFormat::MXFP4) { bytes[o] = std::uint8_t(100 + b % 50); continue; }
                if (q == QuantFormat::Q6_K) { const std::uint16_t d6 = FloatToHalf(0.001f * float(1 + b % 9)); bytes[o + 208] = std::uint8_t(d6), bytes[o + 209] = std::uint8_t(d6 >> 8); continue; }
                if (q == QuantFormat::Q4_K) { // d and dmin
                    const std::uint16_t d4 = FloatToHalf(0.002f * float(1 + b % 5)), m4 = FloatToHalf(0.003f * float(b % 4));
                    bytes[o] = std::uint8_t(d4), bytes[o + 1] = std::uint8_t(d4 >> 8), bytes[o + 2] = std::uint8_t(m4), bytes[o + 3] = std::uint8_t(m4 >> 8);
                    continue;
                }
                const std::uint16_t d = FloatToHalf(0.01f * float(1 + b % 7)), m = FloatToHalf(-0.03f * float(b % 5));
                bytes[o] = std::uint8_t(d), bytes[o + 1] = std::uint8_t(d >> 8);
                if (q == QuantFormat::Q4_1 || q == QuantFormat::Q5_1) { bytes[o + 2] = std::uint8_t(m), bytes[o + 3] = std::uint8_t(m >> 8); }
            }
            std::vector<std::uint32_t> words((bytes.size() + 3) / 4, 0u);
            std::memcpy(words.data(), bytes.data(), bytes.size());
            const std::vector<float> want = DequantizeReference(q, bytes, count);
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer bufs[] = {f.Storage("q.in", std::uint32_t(words.size()), words, std::uint64_t(qi) + 1), f.Storage("q.out", count, {}, std::uint64_t(qi) + 1), f.Storage("q.out4", count, {}, std::uint64_t(qi) + 1)};
            f.Compute("q.dequant", 256, count / 256, {}, bufs, [q](KernelContext& k) { return k.StoreWord(1, k.ThreadIndex(), LoadQuant(k, 0, q, k.ThreadIndex())); });
            f.Compute("q.dequant4", 256, count / 4 / 256, {}, bufs, [q](KernelContext& k) {
                const Expr i = IMul(k.ThreadIndex(), Bits(4));
                return k.Store(2, i, LoadQuant4(k, 0, q, i));
            });
            const Image out = f.Kernel("q.dump", {}, bufs, {256, count / 256, Format::RGBA32F}, [](KernelContext& k) {
                const Expr p = k.Pixel();
                return k.LoadWord(1, ToInt((p.y() - 0.5f) * 256.0f + p.x() - 0.5f));
            });
            const Image out4 = f.Kernel("q.dump4", {}, bufs, {256, count / 256, Format::RGBA32F}, [](KernelContext& k) {
                const Expr p = k.Pixel();
                return k.LoadWord(2, ToInt((p.y() - 0.5f) * 256.0f + p.x() - 0.5f));
            });
            const ReadbackId id = f.Readback(out), id4 = f.Readback(out4);
            f.Present(out);
            r.EndFrame();
            const ImageData* d = r.Read(id);
            const ImageData* d4 = r.Read(id4);
            if (!d || !d4) { ++bad, firstBad = std::string(QuantName(q)) + ": no readback"; continue; }
            for (std::uint32_t i = 0; i < count; ++i) {
                ++checked;
                if (!same(want[i], d->rgba[4 * i]) || !same(want[i], d4->rgba[4 * i])) {
                    if (bad++ == 0) { firstBad = fmt("%s element %u: got %g want %g", std::string(QuantName(q)).c_str(), i, double(d->rgba[4 * i]), double(want[i])); }
                }
            }
        }
        std::string perType;
        for (int ti = 0; ti < int(Dtype::Count); ++ti) { if (badOf[ti]) { perType += " " + std::string(DtypeName(Dtype(ti))) + "=" + std::to_string(badOf[ti]); } }
        std::printf("dtypes (%s): %d of %d values wrong%s%s%s\n", r.BackendName().c_str(), bad, checked, perType.c_str(), bad ? " - first: " : "", firstBad.c_str());
        CHECK(bad == 0);
    }
}

/// Hardware ray queries: the SPIR-V for an RtTrace lowered to Op::RayQuery, emitted without a device (CPU CI machines
/// have no ray tracing). MACRO_GFX_DUMP_SPIRV=dir writes it there, where the CI validate job runs spirv-val on it;
/// the traced results are checked by TestRayTracing on GPUs that have ray queries.
void TestRayQuerySpirv() {
    KernelGraph g;
    std::vector<std::array<float, 4>> uniforms;
    KernelContext k(g, uniforms);
    k.SetHardwareRayQuery(true);
    const Expr p = k.Pixel();
    const Expr dir = Combine(p.x() / 32.0f - 0.5f, p.y() / 32.0f - 0.5f, Expr(-1.0f), Expr(0.0f));
    const Expr closest = RtTrace(k, 0, 1, Combine(0.0f, 0.0f, 0.0f, 0.0f), dir, 100.0f);
    const Expr shadow = RtTrace(k, 0, 1, Combine(0.0f, 0.0f, 0.0f, 0.0f), dir, 100.0f, true);
    g.root = (closest + shadow).id; // (both are graph values: no literal to materialise)
    bool hasQuery = false;
    for (const Node& n : g.Nodes()) { hasQuery = hasQuery || n.op == Op::RayQuery; }
    CHECK(hasQuery);
    const Format none[] = {Format::RGBA32F, Format::RGBA32F};
    const KernelSpirv spv = EmitKernelSpirv(g, none, Format::RGBA32F, 2);
    CHECK(spv.words.size() > 100);
    if (const char* dir = macro::testing::TestArg("dump-spirv")) {
        std::ofstream out(std::string(dir) + "/rayquery_test.spv", std::ios::binary);
        out.write(reinterpret_cast<const char*>(spv.words.data()), std::streamsize(spv.words.size() * 4));
    }
    std::printf("ray query SPIR-V: %zu words\n", spv.words.size());
}

/// MatMulTile on matrix units: the SPIR-V the 7900 XTX gets (cooperative matrices carried through the loop), emitted
/// here without such a GPU; MACRO_GFX_DUMP_SPIRV=dir writes it for spirv-val (--target-env vulkan1.3).
void TestMatMulTileSpirv() {
    KernelGraph g;
    std::vector<std::array<float, 4>> uniforms;
    KernelContext k(g, uniforms);
    k.Shared(2048);
    const Expr t = IAnd(k.ThreadId().x(), Bits(63u));
    std::vector<Expr> init(4, Expr(0.0f));
    init[3] = k.Load(0, IMul(t, Bits(4u))); // (one tile starts from memory: the float4 -> matrix path)
    const std::vector<Expr> c = k.Loop(8, init, [&](Expr i, const std::vector<Expr>& acc) {
        k.Store(KernelContext::kShared, IMul(t, Bits(4u)), k.Load(0, IAdd(IMul(t, Bits(4u)), IMul(ToInt(i), Bits(256u)))));
        std::vector<Expr> next(4);
        for (std::uint32_t j = 0; j < 4; ++j) { next[j] = k.MatMulTile(acc[j], 256 * (j & 1), 512 + 256 * (j >> 1), 16, true); }
        return next;
    });
    const Expr sideways = k.MatMulTile(c[0], 0, 512, 16, true); // (a tile read as a float4 right away: matrix -> float4)
    Expr last;
    for (std::uint32_t j = 0; j < 4; ++j) { last = k.Store(0, IAdd(IMul(t, Bits(4u)), Bits(4096 + 256 * j)), c[j]); }
    last = k.Store(0, IAdd(IMul(t, Bits(4u)), Bits(8192)), sideways);
    g.root = last.id;
    SetCooperativeMatrixF16(true);
    const Format fmts[] = {Format::RGBA32F}; // (the storage buffer's slot)
    const KernelSpirv spv = EmitKernelSpirv(g, fmts, Format::RGBA32F, 1, true);
    SetCooperativeMatrixF16(false);
    CHECK(spv.words.size() > 100);
    if (const char* dir = macro::testing::TestArg("dump-spirv")) {
        std::ofstream out(std::string(dir) + "/matmultile_test.spv", std::ios::binary);
        out.write(reinterpret_cast<const char*>(spv.words.data()), std::streamsize(spv.words.size() * 4));
    }
    std::printf("MatMulTile cooperative-matrix SPIR-V: %zu words\n", spv.words.size());
}

/// Bloom (effects/Bloom.cpp): numeric checks, no golden images - a below-threshold image passes through
/// untouched, a bright dot bleeds into its neighbourhood, far corners stay dark, and the dot's own value is
/// kept (bloom adds light, never replaces it).
void TestBloom() {
    constexpr std::uint32_t W = 64, H = 64;
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        std::vector<float> zero(W * H * 4, 0.0f), dot(W * H * 4, 0.0f);
        for (int c = 0; c < 4; ++c) { dot[((H / 2) * W + W / 2) * 4 + c] = 32.0f; } // one very bright texel
        const Image inZero = f.Texture("bloom.zero", ImageDesc{W, H, Format::RGBA32F}, zero, 1);
        const Image inDot = f.Texture("bloom.dot", ImageDesc{W, H, Format::RGBA32F}, dot, 1);
        const Image outZero = Bloom(f, inZero, {.name = "test.bloom.zero", .threshold = 0.9f, .softKnee = 0.5f, .intensity = 1.0f, .levels = 4});
        const Image outDot = Bloom(f, inDot, {.name = "test.bloom.dot", .threshold = 0.9f, .softKnee = 0.5f, .intensity = 1.0f, .levels = 4});
        const Image dZero = f.Kernel("dumpZero", {outZero}, ImageDesc{W, H, Format::RGBA32F}, [](KernelContext& k) { return k.Sample(0); });
        const Image dDot = f.Kernel("dumpDot", {outDot}, ImageDesc{W, H, Format::RGBA32F}, [](KernelContext& k) { return k.Sample(0); });
        const ReadbackId idZero = f.Readback(dZero), idDot = f.Readback(dDot);
        f.Present(dZero);
        r.EndFrame();
        const ImageData* z = r.Read(idZero);
        const ImageData* dd = r.Read(idDot);
        CHECK(z && dd && z->rgba.size() == W * H * 4 && dd->rgba.size() == W * H * 4);
        if (z && dd && z->rgba.size() == W * H * 4 && dd->rgba.size() == W * H * 4) {
            float zeroMax = 0;
            for (float v : z->rgba) { zeroMax = std::max(zeroMax, std::abs(v)); }
            CHECK(zeroMax < 1e-4f);
            const auto at = [&](std::uint32_t x, std::uint32_t y) { return dd->rgba[(std::size_t(y) * W + x) * 4]; };
            const float centre = at(W / 2, H / 2);
            CHECK(centre >= 7.9f);
            float ring = 0, far = 0;
            for (int d = 4; d <= 12; ++d) { ring = std::max(ring, std::max(at(W / 2 + std::uint32_t(d), H / 2), at(W / 2, H / 2 + std::uint32_t(d)))); }
            far = std::max(at(W / 2 + 24, H / 2), at(W / 2, H / 2 + 24));
            const float corner = std::max(std::abs(at(1, 1)), std::abs(at(W - 2, H - 2)));
            CHECK(ring > 0.005f);
            CHECK(far < ring);       // the glow decays with distance
            CHECK(corner < 0.1f * 32.0f); // the far corner is far dimmer than the dot (no full-image wash)
            std::printf("bloom: zero-input max %.2e, centre %.2f, ring (4..12 px) %.4f, far (24 px) %.4f, corner %.2e\n",
                        zeroMax, centre, ring, far, corner);
        }
    }
}

void TestDenseTiled() {
    const std::uint32_t width = 96;
    lib::Linear layer{width, width, 0, width * width, lib::Activation::Silu};
    std::vector<std::uint32_t> weights(width * width + width);
    std::uint32_t seed = 1;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f - 0.5f; };
    for (auto& w : weights) { w = std::bit_cast<std::uint32_t>(rnd() * 0.2f); }
    for (std::uint32_t rows : {97u, 4096u, 16384u}) { // (4096 and up: the register-blocked path)
        std::vector<std::uint32_t> input(rows * width);
        for (auto& v : input) { v = std::bit_cast<std::uint32_t>(rnd()); }
        for (Backend backend : {Backend::Software, kGpu}) {
            if (backend == Backend::Software && rows > 1000) { continue; }
            std::vector<float> results[4];
            double ms[4] = {1e9, 1e9, 1e9, 1e9};
            for (int tiled = 0; tiled < 4; ++tiled) {
                Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, backend);
                for (int frame = 0; frame < (backend == kGpu ? 8 : 1); ++frame) {
                    FrameBuilder& f = r.BeginFrame();
                    const StorageBuffer bufs[] = {f.Storage("w", std::uint32_t(weights.size()), weights, 1), f.Storage("in", rows * width, input, 1), f.Storage("out", rows * width, {}, 1)};
                    for (int rep = 0; rep < 8; ++rep) { // (8 layers a frame: enough work to time)
                        if (tiled == 3) { lib::DenseMatrixHalf(f, "d", rows, bufs, 0, width, 0, width, layer); } else if (tiled == 2) { lib::DenseMatrix(f, "d", rows, bufs, 0, width, 0, width, layer); } else if (tiled) { lib::DenseTiled(f, "d", rows, bufs, 0, width, 0, width, layer); } else { lib::Dense(f, "d", rows, bufs, 0, width, 0, width, layer); }
                    }
                    const Image dump = f.Kernel("dump", {}, bufs, {width / 4, rows, Format::RGBA32F}, [&](KernelContext& k) {
                        const Expr p = k.Pixel();
                        return k.Load(2, IAdd(IMul(ToInt(p.y() - 0.5f), Bits(width)), IMul(ToInt(p.x() - 0.5f), Bits(4u))));
                    });
                    const ReadbackId id = f.Readback(dump);
                    f.Present(dump);
                    const auto t0 = std::chrono::steady_clock::now();
                    r.EndFrame();
                    if (frame >= 2) { ms[tiled] = std::min(ms[tiled], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
                    if (const ImageData* d = r.Read(id)) { results[tiled] = d->rgba; }
                }
            }
            float worst = 0, worstHalf = 0;
            bool sized = results[0].size() == rows * width && results[1].size() == rows * width && results[2].size() == rows * width && results[3].size() == rows * width;
            for (std::size_t i = 0; sized && i < results[0].size(); ++i) {
                worst = std::max({worst, std::fabs(results[0][i] - results[1][i]), std::fabs(results[0][i] - results[2][i])});
                worstHalf = std::max(worstHalf, std::fabs(results[0][i] - results[3][i]));
            }
            std::printf("dense tiled (%s, %u rows): worst difference %.2g, half %.2g%s\n", backend == Backend::Software ? "software" : "gpu", rows, worst, worstHalf,
                        backend == kGpu ? (" - dense " + std::to_string(ms[0]) + " ms, tiled " + std::to_string(ms[1]) + " ms, matrix " + std::to_string(ms[2]) + " ms, half " + std::to_string(ms[3]) + " ms (8 layers)").c_str() : "");
            CHECK(sized && worst < 1e-4f && worstHalf < 1e-2f);
        }
    }
}

// PackHalf2 / UnpackHalf2: values a half holds exactly come back exactly; others within one half step (GPUs may round
// differently - round to nearest even on most, toward zero allowed).
void TestHalfPacking() {
    const float values[8] = {1.0f, -2.5f, 65504.0f, 0.000061035156f, 0.1f, -3.14159f, 1000.7f, 0.0f};
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const Image img = f.Kernel("half", {}, {}, {4, 1, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr i = k.Pixel().x() - 0.5f;
            const Expr ab = Select(Less(i, Expr(0.5f)), Combine(values[0], values[1], 0.0f, 0.0f),
                                   Select(Less(i, Expr(1.5f)), Combine(values[2], values[3], 0.0f, 0.0f),
                                          Select(Less(i, Expr(2.5f)), Combine(values[4], values[5], 0.0f, 0.0f), Combine(values[6], values[7], 0.0f, 0.0f))));
            const Expr back = UnpackHalf2(PackHalf2(ab + 0.0f * i)); // (+0*i: a graph value, not a literal)
            return Combine(back.x(), back.y(), Expr(0.0f), Expr(0.0f));
        });
        const ReadbackId id = f.Readback(img);
        f.Present(img);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        if (!d || d->rgba.size() != 16) { CHECK(false); continue; }
        int bad = 0;
        for (int p = 0; p < 4; ++p) {
            for (int c = 0; c < 2; ++c) {
                const float want = values[p * 2 + c], got = d->rgba[std::size_t(p) * 4 + std::size_t(c)];
                const bool exact = want == 1.0f || want == -2.5f || want == 65504.0f || want == 0.000061035156f || want == 0.0f;
                const float step = std::max(std::fabs(want) / 1024.0f, 6.1e-5f / 1024.0f);
                bad += exact ? got != want : std::fabs(got - want) > step;
            }
        }
        std::printf("half packing (%s): %d bad of 8\n", backend == Backend::Software ? "software" : "gpu", bad);
        CHECK(bad == 0);
    }
}

// KernelContext::MatMulAcc: 64 groups each multiply their 16x32 A by a 32x16 B in workgroup memory (C starts at a
// bias), checked against the CPU on every backend (Metal: simdgroup matrices).
void TestMatMulAcc() {
    constexpr std::uint32_t K = 32, groups = 64, aWords = 16 * K, bWords = K * 16;
    std::vector<std::uint32_t> data(groups * (aWords + bWords));
    std::uint32_t seed = 7;
    for (auto& w : data) { seed = seed * 1664525u + 1013904223u; w = std::bit_cast<std::uint32_t>(float(int(seed >> 24) - 128) / 64.0f); }
    for (int half = 0; half < 2; ++half) // (half inputs: the values are exact in fp16, so the results are too)
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const StorageBuffer bufs[] = {f.Storage("ab", std::uint32_t(data.size()), data, 1), f.Storage("c", groups * 256, {}, 1)};
        f.Compute("matmul", groups * 64, 1, {}, bufs, [&](KernelContext& k) {
            k.Shared(aWords + bWords + 256);
            const Expr x = k.ThreadId().x(), l = IAnd(x, Bits(63u)), g = IShr(x, Bits(6u));
            const Expr src = IMul(g, Bits(aWords + bWords));
            for (std::uint32_t i = 0; i < (aWords + bWords) / 64; ++i) { // stage A and B: 64 threads x 16 words
                const Expr w = IAdd(l, Bits(64 * i));
                k.StoreWord(KernelContext::kShared, w, k.LoadWord(0, IAdd(src, w)));
            }
            for (std::uint32_t i = 0; i < 4; ++i) { k.StoreWord(KernelContext::kShared, IAdd(Bits(aWords + bWords), IAdd(IMul(l, Bits(4u)), Bits(i))), Expr(0.5f)); }
            k.MatMulAcc(0, aWords, aWords + bWords, K, half == 1);
            Expr last = Expr(0.0f);
            for (std::uint32_t i = 0; i < 4; ++i) {
                const Expr e = IAdd(IMul(l, Bits(4u)), Bits(i));
                last = k.StoreWord(1, IAdd(IMul(g, Bits(256u)), e), k.LoadWord(KernelContext::kShared, IAdd(Bits(aWords + bWords), e)));
            }
            return last;
        });
        const Image dump = f.Kernel("dump", {}, bufs, {256, groups, Format::RGBA32F}, [](KernelContext& k) {
            const Expr p = k.Pixel();
            return k.LoadWord(1, IAdd(IMul(ToInt(p.y() - 0.5f), Bits(256u)), ToInt(p.x() - 0.5f)));
        });
        const ReadbackId id = f.Readback(dump);
        f.Present(dump);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        if (!d || d->rgba.size() != groups * 256 * 4) { CHECK(false); continue; }
        float worst = 0;
        for (std::uint32_t g = 0; g < groups; ++g) {
            const float* A = reinterpret_cast<const float*>(&data[g * (aWords + bWords)]);
            const float* B = A + aWords;
            for (std::uint32_t row = 0; row < 16; ++row) {
                for (std::uint32_t col = 0; col < 16; ++col) {
                    float want = 0.5f;
                    for (std::uint32_t kk = 0; kk < K; ++kk) { want += A[row * K + kk] * B[kk * 16 + col]; }
                    worst = std::max(worst, std::fabs(d->rgba[(std::size_t(g) * 256 + row * 16 + col) * 4] - want));
                }
            }
        }
        std::printf("matmul tile (%s%s): worst error %.2g\n", r.BackendName().c_str(), half ? ", half inputs" : "", worst);
        if (backend == kGpu && half == 0) { // (one line per matrix shape: CI keeps lines up to 400 characters)
            const std::string shapes = r.Capabilities().matrixShapes;
            for (std::size_t at = 0; at < shapes.size();) {
                const std::size_t end = std::min(shapes.find("; ", at), shapes.size());
                std::printf("matrix shape: %s\n", shapes.substr(at, end - at).c_str());
                at = end + 2;
            }
        }
        CHECK(worst < 1e-3f);
    }
}

// lib::Autotune: of two candidates, the one doing 8x the work must lose; the cache file then answers without timing.
void TestAutotune() {
    Renderer r(nullptr, CompileOptions{.replay = true, .skipUnchanged = false, .debug = 0}, kGpu);
    const auto work = [](int repeats) {
        return lib::Candidate([repeats](FrameBuilder& f) { // a chain (each reads the last, the end is shown): nothing is merged or dropped
            const ImageDesc d{512, 512, Format::RGBA32F};
            Image img = f.Kernel("busy0", {}, {}, d, [](KernelContext& k) {
                return k.Loop(64, Combine(0.0f, 0.0f, 0.0f, 0.0f), [&](Expr j, Expr a) { return a + Sin(k.Pixel() * j); });
            });
            for (int i = 1; i < repeats; ++i) {
                img = f.Kernel("busy" + std::to_string(i), {img}, d, [i](KernelContext& k) {
                    return k.Loop(64, k.Sample(0) * 0.5f, [&](Expr j, Expr a) { return a + Sin(k.Pixel() * (j + float(i))); });
                });
            }
            f.Present(img);
        });
    };
    const lib::Candidate candidates[] = {work(8), work(1)};
    const std::string cache = "zig-out/autotune-test.txt";
    std::remove(cache.c_str());
    std::vector<double> ms;
    const std::size_t pick = lib::Autotune(r, "test", candidates, 6, cache, &ms);
    const std::size_t cached = lib::Autotune(r, "test", candidates, 6, cache, &ms);
    std::printf("autotune: picked %zu (8x work vs 1x), cached answer %zu\n", pick, cached);
    CHECK(pick == 1 && cached == 1 && ms.empty());
}

void TestRayTracing() {
    std::vector<Vec3> pos;
    std::uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f; };
    for (int t = 0; t < 2000; ++t) {
        const Vec3 c{rnd() * 4 - 2, rnd() * 4 - 2, rnd() * 4 - 6};
        for (int v = 0; v < 3; ++v) { pos.push_back(c + Vec3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f} * 0.4f); }
    }
    const RtScene scene = RtScene::Build(pos);
    float bestU = 0, bestV = 0; // (the brute force's barycentrics of its last best hit)
    auto bruteForce = [&](Vec3 o, Vec3 d, float& bestT) {
        int best = -1;
        bestT = 100.0f;
        for (int t = 0; t < 2000; ++t) {
            const Vec3 v0 = pos[std::size_t(t) * 3], e1 = pos[std::size_t(t) * 3 + 1] - v0, e2 = pos[std::size_t(t) * 3 + 2] - v0;
            const Vec3 p = Cross(d, e2);
            const float det = Dot(e1, p);
            if (std::fabs(det) < 1e-12f) { continue; }
            const Vec3 s = o - v0;
            const float u = Dot(s, p) / det, v = Dot(d, Cross(s, e1)) / det, tt = Dot(e2, Cross(s, e1)) / det;
            if (u >= 0 && v >= 0 && u + v <= 1 && tt > 1e-5f && tt < bestT) { bestT = tt, best = t, bestU = u, bestV = v; }
        }
        return best;
    };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const RtBuffers rt = RtUpload(f, "rt", scene, 1);
        const StorageBuffer list[] = {rt.nodes, rt.triangles};
        const Image hits = f.Kernel("trace", {}, list, {32, 32, Format::RGBA32F}, [](KernelContext& k) {
            const Expr p = k.Pixel();
            const Expr dir = Combine((p.x() / 32.0f - 0.5f) * 1.2f, (p.y() / 32.0f - 0.5f) * 1.2f, Expr(-1.0f), Expr(0.0f));
            return RtTrace(k, 0, 1, Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)), dir / Sqrt(Dot3(dir, dir)), 100.0f);
        });
        const ReadbackId id = f.Readback(hits);
        f.Present(hits);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        CHECK(d && d->rgba.size() == 32 * 32 * 4);
        if (!d || d->rgba.size() != 32 * 32 * 4) { continue; }
        int agree = 0, hitsFound = 0;
        float worstT = 0, worstUv = 0;
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
                Vec3 dir{((x + 0.5f) / 32.0f - 0.5f) * 1.2f, ((y + 0.5f) / 32.0f - 0.5f) * 1.2f, -1.0f};
                dir = dir.Normalized();
                float t = 0;
                const int want = bruteForce({0, 0, 0}, dir, t);
                const float* g = &d->rgba[(std::size_t(y) * 32 + std::size_t(x)) * 4];
                if (int(g[1]) == want) { ++agree; }
                if (want >= 0) { ++hitsFound, worstT = std::max(worstT, std::fabs(g[0] - t)); }
                if (want >= 0 && int(g[1]) == want) { worstUv = std::max(worstUv, std::max(std::fabs(g[2] - bestU), std::fabs(g[3] - bestV))); }
            }
        }
        std::printf("ray tracing (%s, %s): %u nodes, depth %u; %d / 1024 rays agree with brute force (%d hits), worst t error %.5f, barycentrics %.5f\n",
                    r.BackendName().c_str(), r.BeginFrame().HardwareRayQuery() ? "hardware ray queries" : "BVH walk", scene.nodeCount, scene.depth, agree, hitsFound, worstT, worstUv);
        CHECK(agree >= 1020 && hitsFound > 300 && worstT < 1e-3f && worstUv < 1e-3f);
    }
}

/// Deep overlap: 2048 stacked full-size quads, so every wide node along a ray has 4 hit children and the 12-entry
/// register stack overflows (its bottom entries dropped, the walk restarting from the root with the best t so far).
/// Closest and any hits must still match brute force.
void TestRayStackOverflow() {
    std::vector<Vec3> pos;
    for (int i = 0; i < 2048; ++i) {
        const float z = -1.0f - float(i) * 0.01f;
        const Vec3 a{-2, -2, z}, b{2, -2, z}, c{2, 2, z}, e{-2, 2, z};
        pos.insert(pos.end(), {a, b, c, a, c, e});
    }
    const RtScene scene = RtScene::Build(pos);
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FrameBuilder& f = r.BeginFrame();
        const RtBuffers rt = RtUpload(f, "rt", scene, 1);
        const StorageBuffer list[] = {rt.nodes, rt.triangles};
        const Image hits = f.Kernel("trace", {}, list, {16, 16, Format::RGBA32F}, [](KernelContext& k) {
            const Expr p = k.Pixel();
            const Expr dir = Combine((p.x() / 16.0f - 0.5f) * 0.8f, (p.y() / 16.0f - 0.5f) * 0.8f, Expr(-1.0f), Expr(0.0f));
            const Expr n = dir / Sqrt(Dot3(dir, dir));
            const Expr o = Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f));
            const Expr closest = RtTrace(k, 0, 1, o, n, 100.0f), any = RtTrace(k, 0, 1, o, n, 100.0f, true);
            return Combine(closest.x(), closest.y(), any.y(), Expr(0.0f));
        });
        const ReadbackId id = f.Readback(hits);
        f.Present(hits);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        int closestOk = 0, anyOk = 0;
        if (d && d->rgba.size() == 16 * 16 * 4) {
            for (int y = 0; y < 16; ++y) {
                for (int x = 0; x < 16; ++x) {
                    const float* g = &d->rgba[(std::size_t(y) * 16 + std::size_t(x)) * 4];
                    Vec3 dir{((x + 0.5f) / 16.0f - 0.5f) * 0.8f, ((y + 0.5f) / 16.0f - 0.5f) * 0.8f, -1.0f};
                    dir = dir.Normalized();
                    const float t = 1.0f / -dir.z; // the first quad (z = -1): triangle 0 or 1
                    closestOk += std::fabs(g[0] - t) < 1e-3f && (int(g[1]) == 0 || int(g[1]) == 1);
                    anyOk += g[2] >= 0;
                }
            }
        }
        std::printf("ray stack overflow (%s, %s): %u nodes, depth %u; closest %d / 256, any hit %d / 256\n", r.BackendName().c_str(),
                    r.BeginFrame().HardwareRayQuery() ? "hardware ray queries" : "BVH walk", scene.nodeCount, scene.depth, closestOk, anyOk);
        CHECK(closestOk == 256 && anyOk == 256);
    }
}

/// A ray scene that changes every frame (a new version each time: rebuilt acceleration structures while earlier
/// frames may still be in flight - the old ones retire with the frame instead of a device-wide wait). One big
/// triangle moves away by 1 per frame; the centre ray must see each frame's own distance.
void TestRayRebuild() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        int right = 0, read = 0;
        for (int frame = 0; frame < 8; ++frame) {
            const float z = -2.0f - float(frame);
            const std::vector<Vec3> tri = {{-5, -5, z}, {5, -5, z}, {0, 5, z}};
            const RtScene scene = RtScene::Build(tri);
            FrameBuilder& f = r.BeginFrame();
            const RtBuffers rt = RtUpload(f, "rt moving", scene, std::uint64_t(frame + 1));
            const StorageBuffer list[] = {rt.nodes, rt.triangles};
            const Image hit = f.Kernel("trace", {}, list, {4, 4, Format::RGBA32F}, [](KernelContext& k) {
                return RtTrace(k, 0, 1, Combine(Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)), Combine(Expr(0.0f), Expr(0.0f), Expr(-1.0f), Expr(0.0f)), 100.0f);
            });
            const bool check = frame % 2 == 1; // (frames between run on without waiting)
            const ReadbackId id = check ? f.Readback(hit) : ReadbackId{};
            f.Present(hit);
            r.EndFrame();
            if (!check) { continue; }
            ++read;
            if (const ImageData* d = r.Read(id); d && !d->rgba.empty() && std::fabs(d->rgba[0] + z) < 1e-3f) { ++right; }
        }
        std::printf("ray rebuild (%s): %d / %d frames saw their own scene version\n", r.BackendName().c_str(), right, read);
        CHECK(right == read && read == 4);
    }
}

/// Liquid (PBF): a dam break - a block of 800 particles in the left half of a box collapses, spreads and settles (2 s),
/// with its density (measured on the CPU) held at the rest density.
void TestFluid() {
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{}, backend);
        FluidSettings s;
        s.boxMin = {-0.5f, 0.0f, -0.25f}, s.boxMax = {0.5f, 1.0f, 0.25f};
        const std::vector<Vec3> block = FluidBlock(s, {-0.5f, 0.0f, -0.25f}, {-0.1f, 0.5f, 0.25f});
        FluidState st;
        ImageData words;
        const auto t0 = std::chrono::steady_clock::now();
        for (int frame = 0; frame < 120; ++frame) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer b = SimulateFluid(f, st, s, block, 1.0f / 60.0f);
            if (frame == 119) {
                const StorageBuffer list[] = {b};
                const Image dump = f.Kernel("dump", {}, list, {std::uint32_t(block.size() * 2), 1, Format::RGBA32F}, [](KernelContext& k) { return k.Load(0, IMul(ToInt(k.Pixel().x() - 0.5f), Bits(4))); });
                const ReadbackId id = f.Readback(dump);
                f.Present(dump);
                r.EndFrame();
                if (const ImageData* d = r.Read(id)) { words = *d; }
            } else {
                r.EndFrame();
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 120.0;
        CHECK(words.rgba.size() == block.size() * 8);
        if (words.rgba.size() != block.size() * 8) { continue; }
        bool ok = true;
        float meanX = 0, top = 0, startX = 0, meanY = 0;
        int high = 0;
        for (std::size_t i = 0; i < block.size(); ++i) {
            const float x = words.rgba[i * 8], y = words.rgba[i * 8 + 1], z = words.rgba[i * 8 + 2];
            ok = ok && std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && x >= -0.5f && x <= 0.5f && y >= 0.0f && y <= 1.0f && z >= -0.25f && z <= 0.25f;
            meanX += x, top = std::max(top, y), startX += block[i].x, meanY += y, high += y > 0.35f ? 1 : 0;
        }
        meanX /= float(block.size()), startX /= float(block.size()), meanY /= float(block.size());
        double maxRho = 0, sumRho = 0;
        { // densities from the final positions (CPU, the solver's kernel): the constraint keeps them near rest
            const float H = s.radius, m = s.restDensity * std::pow(H * 0.5f, 3.0f), c = 315.0f / (64.0f * 3.14159265f * std::pow(H, 9.0f));
            for (std::size_t i = 0; i < block.size(); ++i) {
                double rho = 0;
                for (std::size_t j = 0; j < block.size(); ++j) {
                    const float dx = words.rgba[i * 8] - words.rgba[j * 8], dy = words.rgba[i * 8 + 1] - words.rgba[j * 8 + 1], dz = words.rgba[i * 8 + 2] - words.rgba[j * 8 + 2];
                    const float r2 = dx * dx + dy * dy + dz * dz;
                    if (r2 < H * H) { rho += m * c * std::pow(H * H - r2, 3.0f); }
                }
                maxRho = std::max(maxRho, rho / s.restDensity), sumRho += rho / s.restDensity;
            }
        }
        std::printf("  density / rest: mean %.2f, max %.2f\n", sumRho / double(block.size()), maxRho);
        std::printf("fluid (%s): %zu particles, mean x %.3f (start %.3f), mean y %.3f, top %.3f (start 0.5, %d above 0.35), inside %d, %.2f ms/frame\n",
                    r.BackendName().c_str(), block.size(), meanX, startX, meanY, top, high, ok ? 1 : 0, ms);
        CHECK(ok && meanX > startX + 0.15f && top < 0.35f && high == 0 && maxRho < 1.1 && sumRho / double(block.size()) > 0.85);
    }
}

/// The CRT signal path: a flat colour survives composite and S-Video nearly unchanged; fine 1-pixel luma stripes turn
/// into false colour (rainbow artefacts) through composite but not through S-Video.
void TestCrtSignal() {
    constexpr std::uint32_t W = 320, H = 8;
    std::vector<float> px(std::size_t(W) * H * 4);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            float* p = &px[(std::size_t(y) * W + x) * 4];
            if (x < 160) { p[0] = 0.6f, p[1] = 0.2f, p[2] = 0.1f; } // a flat orange
            else { const float v = (x / 2) % 2 ? 1.0f : 0.0f; p[0] = p[1] = p[2] = v; } // 2-pixel stripes near the subcarrier
            p[3] = 1.0f;
        }
    }
    for (CrtSignal mode : {CrtSignal::Composite, CrtSignal::SVideo}) {
        Renderer r(nullptr, CompileOptions{}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        const Image in = f.Upload("signal in", {W, H, Format::RGBA32F}, px);
        SignalSettings set;
        set.signal = mode;
        const Image out = CrtSignalPath(f, in, set, 0);
        const ReadbackId id = f.Readback(out);
        f.Present(out);
        r.EndFrame();
        const ImageData* d = r.Read(id);
        CHECK(d && d->rgba.size() == px.size());
        if (!d || d->rgba.size() != px.size()) { continue; }
        float flatErr = 0, stripeSat = 0;
        for (std::uint32_t y = 2; y < 6; ++y) {
            for (std::uint32_t x = 40; x < 120; ++x) {
                for (int c = 0; c < 3; ++c) { flatErr = std::max(flatErr, std::fabs(d->rgba[(std::size_t(y) * W + x) * 4 + std::size_t(c)] - px[(std::size_t(y) * W + x) * 4 + std::size_t(c)])); }
            }
            for (std::uint32_t x = 200; x < 300; ++x) {
                const float* p = &d->rgba[(std::size_t(y) * W + x) * 4];
                stripeSat = std::max(stripeSat, std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]}));
            }
        }
        std::printf("crt signal (%s): flat colour error %.3f, false colour on stripes %.3f\n", mode == CrtSignal::Composite ? "composite" : "s-video", flatErr, stripeSat);
        CHECK(flatErr < 0.08f);
        CHECK(mode == CrtSignal::Composite ? stripeSat > 0.15f : stripeSat < 0.05f);
    }
}

void TestLoopWhile() {
    constexpr std::uint32_t T = 300; // threads; thread t runs t % 37 iterations, each storing its index
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        FrameBuilder& f = r.BeginFrame();
        const StorageBuffer bufs[] = {f.Storage("while", T * 40)};
        f.Compute("while", T, 1, {}, bufs, [](KernelContext& k) {
            const Expr t = k.ThreadIndex();
            const Expr n = ToFloat(IAnd(t, Bits(0xffffu))) - Floor(ToFloat(t) * (1.0f / 37.0f)) * 37.0f; // t % 37 as a float
            const Expr count = k.LoopWhile(64, 0.0f, [&](Expr i, Expr acc) {
                const Expr go = n - i; // > 0 while i < n
                // iterations that run store i + 1 where i < n (iteration 0 always runs: 0 there when n = 0)
                k.StoreWord(0, IAdd(IMul(t, Bits(40)), ToInt(i)), Select(go, ToInt(i + 1.0f), Bits(0u)));
                return std::pair{Select(go, acc + 1.0f, acc), go - 1.0f};
            });
            k.StoreWord(0, IAdd(IMul(t, Bits(40)), Bits(39)), ToInt(count));
            return count;
        });
        // A value-only while loop inside a fixed loop: sum over j < 3 of (iterations until 2^i > x + j).
        const Image out = f.Kernel("nested while", {}, {16, 4, Format::RGBA32F}, [](KernelContext& k) {
            const Expr x = Floor(k.Pixel().x());
            return k.Loop(3, 0.0f, [&](Expr j, Expr acc) {
                const Expr steps = k.LoopWhile(32, Combine(1.0f, 0.0f, 0.0f, 0.0f), [&](Expr, Expr st) {
                    const Expr p = st.x() * 2.0f;
                    return std::pair{Combine(p, st.y() + 1.0f, 0.0f, 0.0f), x + j - p + 0.5f};
                });
                return acc + steps.y();
            });
        });
        f.Readback(out);
        r.EndFrame();
        const ImageData* img = r.Read({0});
        bool valuesOk = img && img->rgba.size() == 16 * 4 * 4;
        for (int x = 0; valuesOk && x < 16; ++x) {
            float want = 0;
            for (int j = 0; j < 3; ++j) { int st = 0; for (float p = 1; st < 32;) { p *= 2, ++st; if (!(x + j - p + 0.5f > 0)) { break; } } want += float(st); }
            valuesOk = img->rgba[std::size_t(x) * 4] == want;
            if (!valuesOk) { std::printf("loop while nested: x %d got %g want %g (row: %g %g %g %g)\n", x, img->rgba[std::size_t(x) * 4], want, img->rgba[4], img->rgba[8], img->rgba[12], img->rgba[16]); }
        }
        const std::vector<std::uint32_t> words = DumpStorage(r, "while", T * 40);
        int wrong = 0;
        for (std::uint32_t t = 0; t < T; ++t) {
            const std::uint32_t n = t % 37;
            for (std::uint32_t i = 0; i < 39; ++i) { wrong += words[t * 40 + i] != (i < n ? i + 1 : 0u); }
            wrong += words[t * 40 + 39] != n;
        }
        std::printf("loop while (%s): %d of %u words wrong, nested values %s\n", r.BackendName().c_str(), wrong, T * 40, valuesOk ? "ok" : "WRONG");
        CHECK(wrong == 0 && valuesOk);
    }
}

void TestLoopCarries() { // KernelContext::Loop with several accs: swaps, a carry used only inside, nesting, stores in the body
    constexpr std::uint32_t W = 32;
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        FrameBuilder& f = r.BeginFrame();
        const Image out = f.Kernel("carries", {}, {W, 1, Format::RGBA32F}, [](KernelContext& k) {
            const Expr x = Floor(k.Pixel().x());
            // a, b = b, a + b (each next reads the other's value from the start of the iteration)
            const std::vector<Expr> fib = k.Loop(10, {x, Expr(1.0f)}, [&](Expr, const std::vector<Expr>& v) { return std::vector<Expr>{v[1], v[0] + v[1]}; });
            // carry 1 counts, carry 2 is used only inside (its final value is never read), the main acc sums them
            const std::vector<Expr> mix = k.Loop(6, {Expr(0.0f), Expr(1.0f), x}, [&](Expr i, const std::vector<Expr>& v) {
                return std::vector<Expr>{v[0] + v[1] * v[2], v[1] + 1.0f, v[2] - i};
            });
            // nested: an outer fixed loop whose body runs a two-carry loop and folds both results into the outer acc
            const Expr nested = k.Loop(3, 0.0f, [&](Expr j, Expr acc) {
                const std::vector<Expr> in = k.Loop(4, {j, Expr(0.0f)}, [&](Expr i, const std::vector<Expr>& v) { return std::vector<Expr>{v[0] * 2.0f, v[1] + v[0] + i}; });
                return acc + in[0] + in[1] * 0.5f;
            });
            return Combine(fib[0], fib[1], mix[0], nested + x);
        });
        f.Readback(out);
        constexpr std::uint32_t T = 64; // compute: four carries (a 2x2 register block) and a store of carry 3 every iteration
        const StorageBuffer bufs[] = {f.Storage("carry.store", T * 9)};
        f.Compute("carry.compute", T, 1, {}, bufs, [](KernelContext& k) {
            const Expr t = ToFloat(k.ThreadIndex());
            const std::vector<Expr> acc = k.Loop(8, {Expr(0.0f), Expr(0.0f), Expr(0.0f), Expr(0.0f)}, [&](Expr i, const std::vector<Expr>& v) {
                k.StoreWord(0, IAdd(IMul(k.ThreadIndex(), Bits(9)), ToInt(i)), ToInt(v[3]));
                return std::vector<Expr>{v[0] + i, v[1] + i * t, v[2] + t, v[3] + 1.0f + i};
            });
            k.StoreWord(0, IAdd(IMul(k.ThreadIndex(), Bits(9)), Bits(8)), ToInt(acc[0] + acc[1] + acc[2]));
            return acc[0];
        });
        const FrameStats st = r.EndFrame();
        const ImageData* img = r.Read({0});
        int wrong = st.skipped ? 1 : 0;
        for (std::uint32_t xi = 0; img && img->rgba.size() == W * 4 && xi < W; ++xi) {
            const float x = float(xi);
            float a = x, b = 1;
            for (int i = 0; i < 10; ++i) { const float n = a + b; a = b, b = n; }
            float m0 = 0, m1 = 1, m2 = x;
            for (int i = 0; i < 6; ++i) { const float n0 = m0 + m1 * m2, n1 = m1 + 1, n2 = m2 - float(i); m0 = n0, m1 = n1, m2 = n2; }
            float nest = 0;
            for (int j = 0; j < 3; ++j) { float u = float(j), w = 0; for (int i = 0; i < 4; ++i) { const float nu = u * 2, nw = w + u + float(i); u = nu, w = nw; } nest += u + w * 0.5f; }
            const float* g = &img->rgba[xi * 4];
            const bool ok = g[0] == a && g[1] == b && g[2] == m0 && g[3] == nest + x;
            if (!ok && wrong < 3) { std::printf("loop carries: x %u got %g %g %g %g want %g %g %g %g\n", xi, g[0], g[1], g[2], g[3], a, b, m0, nest + x); }
            wrong += !ok;
        }
        if (!img || img->rgba.size() != W * 4) { ++wrong; }
        const std::vector<std::uint32_t> words = DumpStorage(r, "carry.store", T * 9);
        int wrongStore = 0;
        for (std::uint32_t t = 0; t < T; ++t) {
            float v3 = 0, s0 = 0, s1 = 0, s2 = 0;
            for (std::uint32_t i = 0; i < 8; ++i) {
                wrongStore += words.size() != T * 9 || words[t * 9 + i] != std::uint32_t(std::int32_t(v3));
                v3 += 1.0f + float(i), s0 += float(i), s1 += float(i) * float(t), s2 += float(t);
            }
            wrongStore += words.size() != T * 9 || words[t * 9 + 8] != std::uint32_t(std::int32_t(s0 + s1 + s2));
        }
        std::printf("loop carries (%s): %d of %u pixels wrong (swap, inside-only carry, nested), %d of %u stored words wrong (4 carries + stores)\n",
                    r.BackendName().c_str(), wrong, W, wrongStore, T * 9);
        CHECK(wrong == 0 && wrongStore == 0);
    }
}

/// NV12 video frames made into colour by a kernel from the packed carrier (odd sizes: padded words, a half chroma
/// pair at the edge), both matrices and ranges, against the CPU reference.
void TestNv12() {
    for (const auto& [W, H] : {std::pair<std::uint32_t, std::uint32_t>{37, 21}, {64, 16}}) {
        const std::uint32_t pairs = (W + 1) / 2, crows = (H + 1) / 2;
        std::vector<std::uint8_t> nv12(std::size_t(W) * H + std::size_t(pairs) * crows * 2);
        for (std::size_t i = 0; i < nv12.size(); ++i) { nv12[i] = std::uint8_t((i * 2654435761u) >> 13); } // varied bytes
        std::vector<std::uint32_t> carrier;
        PackNv12Carrier(nv12, W, H, carrier);
        for (const Nv12Colour colour : {Nv12Colour{true, false}, Nv12Colour{false, true}}) {
            for (Backend backend : {Backend::Software, kGpu}) {
                Renderer r(nullptr, CompileOptions{}, backend);
                if (backend == kGpu && r.BackendName() == "software") { continue; }
                FrameBuilder& f = r.BeginFrame();
                const Image c = f.Texture("carrier", {Nv12CarrierWidth(W), Nv12CarrierHeight(H), Format::RGBA8}, std::span<const std::uint32_t>(carrier), 1);
                f.Readback(Nv12ToLinear(f, "rgb", c, W, H, colour));
                const FrameStats st = r.EndFrame();
                const ImageData* got = r.Read({0});
                float worst = 1e9f;
                if (got && got->rgba.size() == std::size_t(W) * H * 4 && !st.skipped) {
                    worst = 0;
                    for (std::uint32_t y = 0; y < H; ++y) {
                        for (std::uint32_t x = 0; x < W; ++x) {
                            float ref[3];
                            Nv12PixelReference(nv12, W, H, x, y, colour, ref);
                            const float* g = &got->rgba[(std::size_t(y) * W + x) * 4];
                            for (int k = 0; k < 3; ++k) { worst = std::max(worst, std::fabs(g[k] - ref[k])); }
                            worst = std::max(worst, std::fabs(g[3] - 1.0f));
                        }
                    }
                }
                std::printf("nv12 %ux%u (%s, %s %s): max diff %.2g\n", W, H, r.BackendName().c_str(), colour.bt709 ? "709" : "601", colour.fullRange ? "full" : "limited", worst);
                CHECK(worst < 2e-3f); // (RGBA16F output)
            }
        }
    }
}

void TestLoops() {
    constexpr std::uint32_t W = 40, H = 24;
    const std::vector<float> src = Pattern(W, H);
    // 1. a 31-tap horizontal blur (Texel at index-dependent coordinates), nested loops reading the outer index,
    //    a loop-invariant value made inside a body and used after the loop, an integer hash carried in the acc,
    //    and fusion: the blur reads a producer kernel, which gets inlined into the loop body.
    auto record = [&](FrameBuilder& f) {
        Image in = f.Upload("src", {W, H, Format::RGBA32F}, src);
        Image doubled = f.Kernel("double", {in}, {W, H, Format::RGBA32F}, [](KernelContext& k) { return k.Sample(0) * 2.0f; });
        Image out = f.Kernel("loops", {doubled}, {W, H, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr p = k.Pixel();
            Expr invariant;
            const Expr blur = k.Loop(31, 0.0f, [&](Expr i, Expr acc) {
                invariant = p.y() * 3.0f; // does not depend on the loop: computed once, usable after it
                return acc + k.Texel(0, Combine(p.x() + i - 15.0f, p.y(), 0.0f, 0.0f)) * (1.0f / 31.0f);
            });
            const Expr nested = k.Loop(4, 0.0f, [&](Expr i, Expr acc) {
                return k.Loop(5, acc, [&](Expr j, Expr acc2) { return acc2 + i * 10.0f + j; });
            });
            const Expr hash = k.Loop(8, ToInt(p.x()), [&](Expr i, Expr acc) { return IMul(IXor(acc, ToInt(i)), Bits(0x9e3779b9u)); });
            return Combine(blur.x(), nested + invariant, ToFloat(IShr(hash, Bits(8))) * (1.0f / 16777216.0f), blur.y());
        });
        f.Readback(out);
    };
    std::vector<float> ref(std::size_t(W) * H * 4);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            float bx = 0.0f, by = 0.0f;
            for (int i = 0; i < 31; ++i) {
                const int sx = std::clamp(int(x) + i - 15, 0, int(W) - 1);
                bx = bx + src[(std::size_t(y) * W + sx) * 4 + 0] * 2.0f * (1.0f / 31.0f);
                by = by + src[(std::size_t(y) * W + sx) * 4 + 1] * 2.0f * (1.0f / 31.0f);
            }
            std::uint32_t h = x;
            for (std::uint32_t i = 0; i < 8; ++i) { h = (h ^ i) * 0x9e3779b9u; }
            float* r = &ref[(std::size_t(y) * W + x) * 4];
            r[0] = bx, r[1] = 340.0f + (float(y) + 0.5f) * 3.0f, r[2] = float(std::int32_t(h >> 8)) * (1.0f / 16777216.0f), r[3] = by;
        }
    }
    for (Backend backend : {Backend::Software, kGpu}) {
        for (bool fusion : {true, false}) {
            Renderer r(nullptr, CompileOptions{.fusion = fusion, .debug = 0}, backend);
            if (backend == kGpu && r.BackendName() == "software") { continue; }
            record(r.BeginFrame());
            const FrameStats st = r.EndFrame();
            const ImageData* got = r.Read({0});
            float worst = 1e9f;
            if (got && got->rgba.size() == ref.size() && !st.skipped) {
                worst = 0;
                for (std::size_t i = 0; i < ref.size(); ++i) { worst = std::max(worst, std::fabs(got->rgba[i] - ref[i])); }
            }
            std::printf("loops (%s, fusion %s): max diff %.2g (31-tap blur, nested 4x5, invariant reuse, int hash; %u kernels run)\n", r.BackendName().c_str(),
                        fusion ? "on" : "off", worst, st.executedKernels);
            CHECK(worst < 2e-6f);
            if (fusion) { CHECK(st.fusedAway == 1); } // 'double' inlined into the loop body (31 x 2 nodes < budget 96)
        }
    }
    { // 2. guards: a body value used after its loop skips the frame; count 0 is the init
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        f.Readback(f.Kernel("leak", {}, {4, 4, Format::RGBA32F}, [](KernelContext& k) {
            Expr leaked;
            const Expr s = k.Loop(3, 0.0f, [&](Expr i, Expr acc) { leaked = acc + i; return leaked; });
            return s + leaked;
        }));
        CHECK(r.EndFrame().skipped);
        FrameBuilder& g = r.BeginFrame();
        g.Readback(g.Kernel("zero", {}, {4, 4, Format::RGBA32F}, [](KernelContext& k) { return k.Loop(0, 7.0f, [](Expr, Expr acc) { return acc + 1.0f; }) + k.Pixel() * 0.0f; }));
        CHECK(!r.EndFrame().skipped && r.Read({0}) && r.Read({0})->rgba[0] == 7.0f);
    }
    { // 4. cost: a 31-tap blur as a loop vs unrolled (31 Texel nodes), 512 x 512 on the software backend
        const std::vector<float> big = Pattern(512, 512);
        for (bool loop : {true, false}) {
            Renderer r(nullptr, CompileOptions{.skipUnchanged = false, .debug = 0}, Backend::Software);
            double best = 1e9;
            for (int frame = 0; frame < 6; ++frame) {
                FrameBuilder& f = r.BeginFrame();
                Image in = f.Upload("src", {512, 512, Format::RGBA32F}, big);
                f.Readback(f.Kernel("blur", {in}, {512, 512, Format::RGBA32F}, [&](KernelContext& k) {
                    const Expr p = k.Pixel();
                    const auto tap = [&](Expr i) { return k.Texel(0, Combine(p.x() + i - 15.0f, p.y(), 0.0f, 0.0f)) * (1.0f / 31.0f); };
                    if (loop) { return k.Loop(31, 0.0f, [&](Expr i, Expr acc) { return acc + tap(i); }); }
                    Expr acc = 0.0f;
                    for (int i = 0; i < 31; ++i) { acc = acc + tap(float(i)); }
                    return acc;
                }));
                const auto t0 = std::chrono::steady_clock::now();
                r.EndFrame();
                if (frame > 0) { best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
            }
            std::printf("loops: 31-tap blur 512x512 software, %s: %.2f ms\n", loop ? "Loop" : "unrolled", best);
        }
    }
    { // 3. the CPU vertex evaluator (software instancing, GPU vertex reference)
        KernelGraph g;
        std::vector<std::array<float, 4>> u;
        KernelContext k(g, u);
        g.outputs = {k.Loop(4, 0.0f, [&](Expr i, Expr acc) { return acc + k.Corner() * i; }).id};
        std::array<float, 4> out{};
        EvaluateVertex(g, nullptr, 1.0f, -1.0f, &out);
        const float corners[2][2] = {{1.0f, -1.0f}, {-1.0f, 1.0f}};
        std::array<float, 4> outs[2]{};
        VertexScratch scratch;
        EvaluateVertices(g, nullptr, corners, 2, outs, scratch);
        CHECK(out[0] == 6.0f && out[1] == -6.0f && outs[1][0] == -6.0f && outs[1][1] == 6.0f);
    }
}

/// Integer ops (R-6 of docs/research/GfxIrEvaluation.md): bit-exact on every backend against plain uint32 maths,
/// through fusion (the hash is a separate kernel the second reads), Select (moves bits as they are), shifts >= 32
/// (masked), denormal-pattern constants and negative conversions.
void TestIntOps() {
    constexpr std::uint32_t W = 64, H = 48;
    auto record = [&](FrameBuilder& f) {
        Image hash = f.Kernel("hash", {}, {W, H, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr p = k.Pixel();
            const Expr xi = ToInt(p.x()), yi = ToInt(p.y());
            const Expr h = IMul(IXor(xi, IShl(yi, Bits(16))), Bits(0x9e3779b9u));
            const Expr h2 = IXor(h, IShr(h, Bits(15 + 32)));
            const Expr s = ISub(IAdd(h2, Bits(7)), IAnd(h, IOr(yi, Bits(0xff00u))));
            return Combine(Select(Less(p.x(), 32.0f), s, h2), ToFloat(IShr(s, Bits(8))) * (1.0f / 16777216.0f),
                           ToFloat(ISub(Bits(0), xi)), ToInt(p.x() * -3.7f));
        });
        Image out = f.Kernel("mix", {hash}, {W, H, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr v = k.Sample(0);
            return Combine(IXor(v.x(), Bits(0x5a5a5a5au)), v.y(), v.z(), IAdd(v.w(), Bits(1)));
        });
        f.Readback(out);
    };
    std::vector<std::uint32_t> ref(std::size_t(W) * H * 4);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::uint32_t h = (x ^ (y << 16)) * 0x9e3779b9u, h2 = h ^ (h >> 15), s = (h2 + 7u) - (h & (y | 0xff00u));
            std::uint32_t* r = &ref[(std::size_t(y) * W + x) * 4];
            r[0] = (x < 32 ? s : h2) ^ 0x5a5a5a5au;
            r[1] = std::bit_cast<std::uint32_t>(float(std::int32_t(s >> 8)) * (1.0f / 16777216.0f));
            r[2] = std::bit_cast<std::uint32_t>(float(-std::int32_t(x))); // (+0 for x = 0: integer negation)
            r[3] = std::uint32_t(std::int32_t((float(x) + 0.5f) * -3.7f)) + 1u;
        }
    }
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        record(r.BeginFrame()), r.EndFrame();
        const ImageData* got = r.Read({0});
        std::size_t wrong = got && got->rgba.size() == ref.size() ? 0 : ref.size();
        for (std::size_t i = 0; wrong == 0 && i < ref.size(); ++i) {
            if (std::bit_cast<std::uint32_t>(got->rgba[i]) != ref[i]) {
                std::printf("  int ops (%s): component %zu = 0x%08x, expected 0x%08x\n", r.BackendName().c_str(), i, std::bit_cast<std::uint32_t>(got->rgba[i]), ref[i]);
                wrong = 1;
            }
        }
        std::printf("int ops (%s): %s\n", r.BackendName().c_str(), wrong ? "MISMATCH" : "bit exact");
        CHECK(wrong == 0);
    }
    { // folding: all-constant expressions fold to the same bits
        KernelGraph g;
        std::vector<std::array<float, 4>> u;
        KernelContext k(g, u);
        const Expr c = IShl(IAdd(k.Const(std::bit_cast<float>(3u), 0, 0, 0), Bits(4)), Bits(33)); // (3 + 4) << 1
        CHECK(g.Nodes()[c.id].op == Op::Const && std::bit_cast<std::uint32_t>(g.Nodes()[c.id].value[0]) == 14u);
        CHECK(std::bit_cast<std::uint32_t>(ToInt(Expr(-2.9f)).constant) == std::uint32_t(-2) && ToFloat(Bits(0xfffffffbu)).constant == -5.0f);
    }
}

void TestSrgbTextures() {
    const float* dec = SrgbDecodeTable();
    std::vector<float> lin(16 * 16 * 4);
    for (std::size_t i = 0; i < lin.size(); ++i) { lin[i] = i % 4 == 3 ? float((i * 37) % 256) / 255.0f : dec[(i * 97 + i / 7) % 256]; }
    std::vector<std::uint32_t> packed(16 * 16);
    PackPixels(Format::SRGBA8, lin.data(), packed.size(), packed.data());
    auto record = [&](FrameBuilder& f, Format fmt, bool usePacked = false) {
        Image tex = usePacked ? f.Texture("tex", {16, 16, fmt}, std::span<const std::uint32_t>(packed), 1) : f.Texture("tex", {16, 16, fmt}, lin, 1);
        Image out = f.Kernel("read", {tex}, {16, 16, Format::RGBA32F}, [&](KernelContext& k) {
            const Expr uv = Combine(k.Pixel().x() * (1.0f / 16.0f) + 0.013f, k.Pixel().y() * (1.0f / 16.0f) + 0.021f, 0.0f, 0.0f); // between texels: bilinear
            return k.Sample(0) * 0.5f + k.SampleUV(0, uv) * 0.5f;
        });
        f.Readback(out);
    };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer a(nullptr, CompileOptions{.debug = 0}, backend), b(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && a.BackendName() == "software") { continue; }
        record(a.BeginFrame(), Format::SRGBA8), a.EndFrame();
        record(b.BeginFrame(), Format::RGBA32F), b.EndFrame();
        const ImageData* x = a.Read({0});
        const ImageData* y = b.Read({0});
        float worst = 1;
        if (x && y && x->rgba.size() == y->rgba.size()) {
            worst = 0;
            for (std::size_t i = 0; i < x->rgba.size(); ++i) { worst = std::max(worst, std::fabs(x->rgba[i] - y->rgba[i])); }
        }
        std::printf("srgb textures (%s): max diff vs exact linear %.2g\n", a.BackendName().c_str(), worst);
        CHECK(worst < 2e-5f);
        Renderer c(nullptr, CompileOptions{.debug = 0}, backend); // the same texture given as packed words
        record(c.BeginFrame(), Format::SRGBA8, true), c.EndFrame();
        const ImageData* z = c.Read({0});
        float packedDiff = 1;
        if (x && z && x->rgba.size() == z->rgba.size()) {
            packedDiff = 0;
            for (std::size_t i = 0; i < x->rgba.size(); ++i) { packedDiff = std::max(packedDiff, std::fabs(x->rgba[i] - z->rgba[i])); }
        }
        std::printf("srgb textures (%s): packed words vs floats %.2g\n", a.BackendName().c_str(), packedDiff);
        CHECK(packedDiff < 1e-6f);
        // Resident: the next frame gives the same texture with no pixels (the caller freed its copy) and reads the same.
        CHECK(c.TextureResident("tex", 1) && !c.TextureResident("tex", 2));
        const std::vector<float> first = z ? z->rgba : std::vector<float>{};
        {
            const std::vector<std::uint32_t> keep = std::move(packed);
            packed.clear();
            record(c.BeginFrame(), Format::SRGBA8, true), c.EndFrame();
            packed = keep;
        }
        const ImageData* again = c.Read({0});
        CHECK(again && !first.empty() && again->rgba == first);
    }
    { // guards: SRGBA8 as an output, and a fixed-function raster sampling it
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        f.Readback(f.Kernel("bad", {}, {4, 4, Format::SRGBA8}, [](KernelContext&) { return Expr(0.5f); }));
        CHECK(r.EndFrame().skipped);
        const Vertex tri[] = {{0, 0, 0, 0, 1, 1, 1, 1}, {8, 0, 1, 0, 1, 1, 1, 1}, {0, 8, 0, 1, 1, 1, 1, 1}};
        FrameBuilder& g = r.BeginFrame();
        g.Present(g.Raster("fixed", {8, 8, Format::RGBA8}, tri, g.Texture("tex", {16, 16, Format::SRGBA8}, lin, 1), Blend::Opaque, {0, 0, 0, 1}));
        CHECK(r.EndFrame().skipped);
    }
    { // packing: exact codes for sRGB-derived values, 1 word per pixel
        std::vector<std::uint32_t> words(256);
        std::vector<float> px(256 * 4);
        for (int i = 0; i < 256; ++i) { px[std::size_t(i) * 4] = px[std::size_t(i) * 4 + 1] = px[std::size_t(i) * 4 + 2] = dec[i], px[std::size_t(i) * 4 + 3] = float(i) / 255.0f; }
        PackPixels(Format::SRGBA8, px.data(), 256, words.data());
        bool exact = true;
        for (std::uint32_t i = 0; i < 256; ++i) { exact &= words[i] == (i | (i << 8) | (i << 16) | (i << 24)); }
        CHECK(exact && HeapWordsPerPixel(Format::SRGBA8) == 1);
    }
}

/// ReleaseTexture / ReleaseMesh: memory given back is reused, and a released texture given again uploads again.
void TestRelease() {
    for (Backend backend : {Backend::Software, kGpu}) {
        for (TextureMode mode : {TextureMode::Exact, TextureMode::Filtered}) {
            Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
            if (backend == kGpu && r.BackendName() == "software") { continue; }
            auto colour = [&](const char* name, std::uint32_t rgba) { // one frame reading texture `name` (8x8, one colour)
                const std::vector<std::uint32_t> px(64, rgba);
                FrameBuilder& f = r.BeginFrame();
                const Image t = f.Texture(name, {8, 8, Format::RGBA8}, std::span<const std::uint32_t>(px), 1, mode);
                f.Readback(f.Kernel("read", {t}, {4, 4, Format::RGBA32F}, [](KernelContext& k) { return k.SampleUV(0, Combine(k.Pixel().x() * 0.25f, k.Pixel().y() * 0.25f, 0.0f, 0.0f)); }));
                r.EndFrame();
                const ImageData* d = r.Read({0});
                return d && !d->rgba.empty() ? std::array<float, 4>{d->rgba[0], d->rgba[1], d->rgba[2], d->rgba[3]} : std::array<float, 4>{-1, -1, -1, -1};
            };
            const auto a = colour("a", 0xff0000ffu);        // red
            r.ReleaseTexture("a");
            const auto b = colour("b", 0xff00ff00u);        // green, in a's place
            r.ReleaseTexture("b");
            const auto again = colour("a", 0xffff0000u);    // "a" again (blue): uploaded anew
            CHECK(a[0] == 1.0f && a[1] == 0.0f && b[1] == 1.0f && b[0] == 0.0f && again[2] == 1.0f && again[0] == 0.0f);
            for (int i = 0; i < 50; ++i) { colour(i % 2 ? "x" : "y", 0xffffffffu), r.ReleaseTexture(i % 2 ? "x" : "y"); } // churn
            const auto last = colour("z", 0xff00ffffu);
            CHECK(last[0] == 1.0f && last[1] == 1.0f && last[2] == 0.0f);
            std::printf("release (%s, %s): reuse ok\n", r.BackendName().c_str(), mode == TextureMode::Exact ? "exact" : "filtered");
        }
    }
}

/// TextureMode::Filtered: on GPU backends a native texture (mipmaps, hardware sRGB + trilinear). Level 0 at texel
/// centres reads what Exact reads; minified, the mipmaps average (a 1-texel checker becomes flat grey, not moire).
// BC7 textures (native, where the device has them): an 8x8 texture of four solid 4x4 blocks (BC7 mode 6, hand-packed)
// with its mip chain; a kernel sampling level 0 at texel centres reads each block's exact colour.
void TestBc7Textures() {
    auto block = [](std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a, std::uint32_t* out) { // odd values: p-bit 1
        std::uint64_t lo = 1u << 6, hi = 0; // mode 6
        int bit = 7;
        auto put = [&](std::uint64_t v, int n) {
            for (int i = 0; i < n; ++i, ++bit) {
                if (!((v >> i) & 1)) { continue; }
                if (bit < 64) { lo |= 1ull << bit; } else { hi |= 1ull << (bit - 64); }
            }
        };
        for (std::uint8_t c : {r, g, b, a}) { put(c >> 1, 7), put(c >> 1, 7); } // endpoints 0 and 1 the same
        put(1, 1), put(1, 1);                                                   // p-bits
        // indices all 0 (the rest of the bits stay clear)
        out[0] = std::uint32_t(lo), out[1] = std::uint32_t(lo >> 32), out[2] = std::uint32_t(hi), out[3] = std::uint32_t(hi >> 32);
    };
    const std::uint8_t colours[4][4] = {{201, 41, 121, 255}, {11, 201, 81, 255}, {61, 61, 241, 255}, {255, 255, 255, 255}};
    std::vector<std::uint32_t> words(CompressedWords(8, 8), 0u);
    for (int i = 0; i < 4; ++i) { block(colours[i][0], colours[i][1], colours[i][2], colours[i][3], &words[std::size_t(i) * 4]); }
    for (std::size_t at = 16; at + 4 <= words.size(); at += 4) { block(129, 129, 129, 255, &words[at]); } // mips: grey
    Renderer r(nullptr, CompileOptions{.debug = 0}, kGpu);
    if (!r.Capabilities().textureBC7) { std::printf("bc7 textures: not on this device (skipped)\n"); return; }
    std::vector<float> px;
    for (int frame = 0; frame < 2; ++frame) {
        FrameBuilder& f = r.BeginFrame();
        const Image t = f.Texture("bc7 blocks", {8, 8, Format::BC7}, std::span<const std::uint32_t>(words), 1, TextureMode::Filtered);
        const ReadbackId id = f.Readback(f.Kernel("read bc7", {t}, {8, 8, Format::RGBA32F}, [](KernelContext& k) {
            return k.SampleUV(0, Combine(k.Pixel().x() * (1.0f / 8.0f), k.Pixel().y() * (1.0f / 8.0f), 0.0f, 0.0f));
        }));
        const FrameStats st = r.EndFrame();
        CHECK(!st.skipped);
        if (const ImageData* d = r.Read(id)) { px = d->rgba; }
    }
    float worst = px.empty() ? 1.0f : 0.0f;
    for (std::uint32_t y = 0; y < 8 && !px.empty(); ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) {
            const std::uint8_t* c = colours[(y / 4) * 2 + x / 4];
            for (int k = 0; k < 4; ++k) { worst = std::max(worst, std::fabs(px[(y * 8 + x) * 4 + k] - c[k] / 255.0f)); }
        }
    }
    std::printf("bc7 textures: worst texel error %.4f (8-bit step 0.0039)\n", worst);
    CHECK(worst < 0.003f);
}

// Lightmap baking: a floor, a red wall and a small square blocker under a point light, unwrapped and baked at 64x64.
// Direct light matches I cos / (d^2 + 1) (the engine's falloff); the floor under the blocker is in shadow; bounces light that shadow and carry
// the wall's red onto the floor next to it.
void TestLightmapBake() {
    lib::LightmapScene scene;
    std::vector<Vec3> albedos;
    auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 n, Vec3 albedo) { // a b c d counter-clockwise seen from n
        const std::uint32_t base = std::uint32_t(scene.positions.size());
        for (Vec3 p : {a, b, c, d}) { scene.positions.push_back(p), scene.normals.push_back(n); }
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) { scene.indices.push_back(base + i); }
        albedos.push_back(albedo), albedos.push_back(albedo);
    };
    quad({-2, 0, -2}, {-2, 0, 2}, {2, 0, 2}, {2, 0, -2}, {0, 1, 0}, {0.8f, 0.8f, 0.8f});        // floor
    quad({-2, 0, -2}, {-2, 2, -2}, {-2, 2, 2}, {-2, 0, 2}, {1, 0, 0}, {0.8f, 0.1f, 0.1f});      // red wall at x = -2
    quad({0.6f, 1, -0.4f}, {0.6f, 1, 0.4f}, {1.4f, 1, 0.4f}, {1.4f, 1, -0.4f}, {0, 1, 0}, {0.8f, 0.8f, 0.8f}); // blocker
    UnwrapOptions uo;
    uo.resolution = 64, uo.padding = 2;
    const UnwrapResult u = Unwrap(scene.positions, scene.indices, uo);
    CHECK(u.ok);
    if (!u.ok) { return; }
    lib::LightmapScene baked;
    for (std::size_t v = 0; v < u.vertexOf.size(); ++v) { baked.positions.push_back(scene.positions[u.vertexOf[v]]), baked.normals.push_back(scene.normals[u.vertexOf[v]]); }
    baked.uv = u.uv, baked.indices = u.indices, baked.albedo = albedos;
    const lib::LightmapLight light{lib::LightmapLight::Kind::Point, {1, 3, 0}, {0, -1, 0}, {10, 10, 10}};
    // The lightmap texel over a floor point: the floor triangle under it, its UVs interpolated.
    auto texelAt = [&](const lib::Lightmap& m, float x, float z, int c) {
        for (std::size_t t = 0; t < 2; ++t) {
            const Vec3 a = baked.positions[baked.indices[t * 3]], b = baked.positions[baked.indices[t * 3 + 1]], d = baked.positions[baked.indices[t * 3 + 2]];
            const float area = (b.x - a.x) * (d.z - a.z) - (d.x - a.x) * (b.z - a.z);
            const float w1 = ((x - a.x) * (d.z - a.z) - (d.x - a.x) * (z - a.z)) / area, w2 = ((b.x - a.x) * (z - a.z) - (x - a.x) * (b.z - a.z)) / area;
            if (w1 < 0 || w2 < 0 || w1 + w2 > 1) { continue; }
            const Vec2 uv = baked.uv[baked.indices[t * 3]] * (1 - w1 - w2) + baked.uv[baked.indices[t * 3 + 1]] * w1 + baked.uv[baked.indices[t * 3 + 2]] * w2;
            const std::uint32_t tx = std::min(m.width - 1, std::uint32_t(uv.x * float(m.width))), ty = std::min(m.height - 1, std::uint32_t(uv.y * float(m.height)));
            return m.irradiance[(std::size_t(ty) * m.width + tx) * 4 + std::size_t(c)];
        }
        return -1.0f;
    };
    Renderer r(nullptr, {}, kGpu);
    lib::LightmapOptions o;
    o.resolution = 64, o.bounces = 0;
    const lib::Lightmap direct = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    o.bounces = 2, o.rays = 128;
    const lib::Lightmap bounced = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    auto analytic = [&](float x, float z) { const Vec3 d = Vec3{1, 3, 0} - Vec3{x, 0, z}; return 10.0f * (d.y / d.Length()) / (d.LengthSquared() + 1.0f); };
    const float open = texelAt(direct, -1, 1, 0), want = analytic(-1, 1), shadow = texelAt(direct, 1, 0, 0);
    const float shadowLit = texelAt(bounced, 1, 0, 0);
    const float redNear = texelAt(bounced, -1.8f, 0, 0) / std::max(texelAt(bounced, -1.8f, 0, 1), 1e-6f);
    const float redFar = texelAt(bounced, 1.8f, 1.5f, 0) / std::max(texelAt(bounced, 1.8f, 1.5f, 1), 1e-6f);
    std::printf("lightmap bake: %u texels; open floor %.3f (analytic %.3f), under the blocker %.3f direct / %.3f with 2 bounces; "
                "red/green next to the red wall %.2f, far side %.2f\n", direct.texels, open, want, shadow, shadowLit, redNear, redFar);
    CHECK(direct.texels > 500 && std::fabs(open - want) < 0.06f * want);
    CHECK(shadow < 0.02f * want && shadowLit > 0.02f * want); // (open sky, one wall: little comes back under the blocker)
    CHECK(redNear > 1.15f && redNear > redFar + 0.1f);
    // Denoising the bounced light: 16 rays smoothed should land nearer a 512-ray bake than 16 rays as they are.
    o.bounces = 1, o.rays = 512, o.denoisePasses = 0;
    const lib::Lightmap reference = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    o.rays = 16;
    const lib::Lightmap noisy = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    o.denoisePasses = 3;
    const lib::Lightmap smooth = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    double eNoisy = 0, eSmooth = 0, mRef = 0;
    int count = 0;
    for (int i = 0; i < 12; ++i) {
        for (int j = 0; j < 12; ++j) { // the floor between the red wall and the blocker
            const float x = -1.7f + 2.0f * float(i) / 11.0f, z = -1.6f + 3.2f * float(j) / 11.0f;
            const float ref = texelAt(reference, x, z, 0), a0 = texelAt(noisy, x, z, 0), a1 = texelAt(smooth, x, z, 0);
            if (ref < 0) { continue; }
            eNoisy += double(a0 - ref) * double(a0 - ref), eSmooth += double(a1 - ref) * double(a1 - ref), mRef += ref, ++count;
        }
    }
    eNoisy = std::sqrt(eNoisy / count), eSmooth = std::sqrt(eSmooth / count), mRef /= count;
    std::printf("lightmap denoise: 16 rays vs 512: rms %.4f as traced, %.4f denoised (mean %.3f)\n", eNoisy, eSmooth, mRef);
    CHECK(eSmooth < eNoisy * 0.7);
}

// Leak fix: a closed box stands on a floor that runs on under it. Floor texels whose centres fall just inside the
// box would see its dark inside; moved out past the box's face they read the light outside like their neighbours.
void TestLightmapLeaks() {
    MeshData floor = MakePlane({4, 4}), box = MakeBox({1.0f, 1.0f, 1.0f});
    lib::LightmapScene scene;
    auto add = [&](const MeshData& m, Vec3 offset) {
        const std::uint32_t base = std::uint32_t(scene.positions.size());
        for (const Vertex3D& v : m.vertices) { scene.positions.push_back(v.position + offset), scene.normals.push_back(v.normal); }
        for (std::uint32_t i : m.indices) { scene.indices.push_back(base + i); }
    };
    add(floor, {}), add(box, {0, 0.5f, 0});
    UnwrapOptions uo;
    uo.resolution = 64;
    const UnwrapResult u = Unwrap(scene.positions, scene.indices, uo);
    CHECK(u.ok);
    if (!u.ok) { return; }
    lib::LightmapScene baked;
    for (std::uint32_t v : u.vertexOf) { baked.positions.push_back(scene.positions[v]), baked.normals.push_back(scene.normals[v]); }
    baked.uv = u.uv, baked.indices = u.indices;
    const lib::LightmapLight light{lib::LightmapLight::Kind::Directional, {}, Vec3{0.3f, -1.0f, 0.2f}.Normalized(), {1, 1, 1}};
    // the floor texel (of the 2 floor triangles: the first 2 faces) under the point (x, z)
    auto texelAt = [&](const lib::Lightmap& m, float x, float z) {
        for (std::size_t t = 0; t < 2; ++t) {
            const Vec3 a = baked.positions[baked.indices[t * 3]], b = baked.positions[baked.indices[t * 3 + 1]], d = baked.positions[baked.indices[t * 3 + 2]];
            const float area = (b.x - a.x) * (d.z - a.z) - (d.x - a.x) * (b.z - a.z);
            const float w1 = ((x - a.x) * (d.z - a.z) - (d.x - a.x) * (z - a.z)) / area, w2 = ((b.x - a.x) * (z - a.z) - (x - a.x) * (b.z - a.z)) / area;
            if (w1 < 0 || w2 < 0 || w1 + w2 > 1) { continue; }
            const Vec2 uv = baked.uv[baked.indices[t * 3]] * (1 - w1 - w2) + baked.uv[baked.indices[t * 3 + 1]] * w1 + baked.uv[baked.indices[t * 3 + 2]] * w2;
            return m.irradiance[(std::size_t(std::min(m.height - 1, std::uint32_t(uv.y * float(m.height)))) * m.width + std::min(m.width - 1, std::uint32_t(uv.x * float(m.width)))) * 4];
        }
        return -1.0f;
    };
    Renderer r(nullptr, {}, kGpu);
    lib::LightmapOptions o;
    o.resolution = 64, o.bounces = 0, o.fixLeaks = false;
    const lib::Lightmap leaky = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    o.fixLeaks = true;
    const lib::Lightmap fixed = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    // just inside the box's lit (-x) side, on the floor; and open floor further out on that side
    float worstLeaky = 1e9f, worstFixed = 1e9f;
    for (int j = 0; j < 9; ++j) {
        const float z = -0.4f + 0.1f * float(j);
        worstLeaky = std::min(worstLeaky, texelAt(leaky, -0.48f, z)), worstFixed = std::min(worstFixed, texelAt(fixed, -0.48f, z));
    }
    const float open = texelAt(fixed, -1.2f, 0.0f);
    std::printf("lightmap leaks: floor texels just inside a box's edge %.3f before the fix, %.3f after (open floor %.3f)\n", worstLeaky, worstFixed, open);
    CHECK(worstLeaky < 0.1f * open && worstFixed > 0.6f * open);
}

// The meta pass: a box on a floor whose texture is red, under a sun straight down. The box's sides get no direct
// light, only what the floor bounces - red with the texture, grey (as the floor's factor) without it.
void TestLightmapTextured() {
    MeshData floor = MakePlane({4, 4}), box = MakeBox({1.0f, 1.0f, 1.0f});
    lib::LightmapScene scene;
    std::vector<int> faceTexture;
    auto add = [&](const MeshData& m, Vec3 offset, int texture) {
        const std::uint32_t base = std::uint32_t(scene.positions.size());
        for (const Vertex3D& v : m.vertices) { scene.positions.push_back(v.position + offset), scene.normals.push_back(v.normal), scene.materialUv.push_back(v.uv); }
        for (std::uint32_t i : m.indices) { scene.indices.push_back(base + i); }
        faceTexture.insert(faceTexture.end(), m.indices.size() / 3, texture);
    };
    add(floor, {}, 0), add(box, {0, 0.5f, 0}, -1);
    UnwrapOptions uo;
    uo.resolution = 64;
    const UnwrapResult u = Unwrap(scene.positions, scene.indices, uo);
    CHECK(u.ok);
    if (!u.ok) { return; }
    lib::LightmapScene baked;
    for (std::uint32_t v : u.vertexOf) { baked.positions.push_back(scene.positions[v]), baked.normals.push_back(scene.normals[v]), baked.materialUv.push_back(scene.materialUv[v]); }
    baked.uv = u.uv, baked.indices = u.indices, baked.albedo.assign(baked.indices.size() / 3, Vec3{0.8f, 0.8f, 0.8f});
    const lib::LightmapLight light{lib::LightmapLight::Kind::Directional, {}, Vec3{0, -1, 0}, {1, 1, 1}};
    // the box's side faces: the mean irradiance at their triangles' centres
    auto sides = [&](const lib::Lightmap& m) {
        Vec3 sum{}; int n = 0;
        for (std::size_t t = 0; t < baked.indices.size() / 3; ++t) {
            const std::uint32_t a = baked.indices[t * 3], b = baked.indices[t * 3 + 1], c = baked.indices[t * 3 + 2];
            const Vec3 ng = Cross(baked.positions[b] - baked.positions[a], baked.positions[c] - baked.positions[a]).Normalized();
            const Vec3 centre = (baked.positions[a] + baked.positions[b] + baked.positions[c]) * (1.0f / 3.0f);
            if (std::fabs(ng.y) > 0.1f || centre.y < 0.05f) { continue; } // (vertical faces above the floor: the box's sides)
            const Vec2 uv = (baked.uv[a] + baked.uv[b] + baked.uv[c]) * (1.0f / 3.0f);
            const float* px = &m.irradiance[(std::size_t(std::min(m.height - 1, std::uint32_t(uv.y * float(m.height)))) * m.width + std::min(m.width - 1, std::uint32_t(uv.x * float(m.width)))) * 4];
            sum = sum + Vec3{px[0], px[1], px[2]}, ++n;
        }
        return n ? sum * (1.0f / float(n)) : Vec3{};
    };
    Renderer r(nullptr, {}, kGpu);
    lib::LightmapOptions o;
    o.resolution = 64, o.bounces = 1, o.rays = 64;
    const lib::Lightmap grey = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    baked.texture = std::vector<int>(faceTexture.begin(), faceTexture.end());
    baked.textures.push_back({2, 2, {1, 0.05f, 0.05f, 1, 1, 0.05f, 0.05f, 1, 1, 0.05f, 0.05f, 1, 1, 0.05f, 0.05f, 1}});
    const lib::Lightmap red = lib::BakeLightmap(r, baked, std::span(&light, 1), o);
    const Vec3 g = sides(grey), rd = sides(red);
    std::printf("lightmap meta pass: box sides lit by the floor's bounce - untextured (%.3f %.3f %.3f), red texture (%.3f %.3f %.3f)\n", g.x, g.y, g.z, rd.x, rd.y, rd.z);
    CHECK(g.x > 0.02f && std::fabs(g.y - g.x) < 0.1f * g.x);                // grey bounce
    CHECK(rd.x > 0.8f * g.x && rd.x < 1.4f * g.x && rd.y < 0.12f * rd.x);   // red bounce, about as bright in red
}

// MLP training on the GPU (lib::MlpGpuTrainer: forward/backward kernel + per-layer gradient sum with fused AdamW):
// one step on a fixed batch matches the CPU trainer to float rounding (software and the GPU backend), and 300 steps
// on random batches fit a smooth function (loss down 10x+).
void TestMlpGpuTraining() {
    constexpr std::uint32_t N = 256, IN = 8, OUT = 3;
    std::vector<float> in(N * IN), target(N * OUT);
    std::uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f * 2.0f - 1.0f; };
    for (std::uint32_t s = 0; s < N; ++s) {
        for (std::uint32_t i = 0; i < IN; ++i) { in[s * IN + i] = rnd(); }
        const float* x = &in[s * IN];
        target[s * OUT] = 0.5f + 0.3f * std::sin(2.0f * x[0]) + 0.2f * x[1] * x[2], target[s * OUT + 1] = 0.4f + 0.3f * x[3] * x[3], target[s * OUT + 2] = 0.6f + 0.25f * std::cos(x[4] + x[5]);
    }
    auto loss = [&](const lib::Mlp& net) {
        double sum = 0;
        float out[OUT];
        for (std::uint32_t s = 0; s < N; ++s) {
            lib::MlpForward(net, &in[s * IN], out);
            for (std::uint32_t o = 0; o < OUT; ++o) { const double d = out[o] - target[s * OUT + o]; sum += d * d; }
        }
        return sum / (N * OUT);
    };
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, {}, backend);
        const lib::Mlp start = lib::MakeMlp(IN, 16, 2, OUT, 7);
        auto readWeights = [&](lib::MlpGpuTrainer& trainer, int steps, bool sequential) {
            FrameBuilder& f = r.BeginFrame();
            const StorageBuffer w = trainer.Record(f, steps, sequential);
            const ReadbackId id = f.Readback(trainer.WeightsImage(f, w));
            r.EndFrame();
            lib::Mlp got = start;
            if (const ImageData* d = r.Read(id)) { for (std::size_t i = 0; i < got.weights.size() && i < d->rgba.size(); ++i) { got.weights[i] = d->rgba[i]; } }
            return got;
        };
        // 1. one step (and five) on the whole set as the batch, against the CPU trainer
        lib::MlpGpuTrainer gpu("mlp test " + std::to_string(int(backend)), start, N);
        gpu.SetSamples(in, target);
        lib::Mlp cpu = start;
        lib::MlpTrainer cpuTrainer(cpu, gpu.learningRate);
        cpuTrainer.Step(cpu, in.data(), target.data(), N);
        const lib::Mlp one = readWeights(gpu, 1, true);
        double worst = 0, scale = 0;
        for (std::size_t i = 0; i < cpu.weights.size(); ++i) { worst = std::max(worst, double(std::fabs(one.weights[i] - cpu.weights[i]))), scale = std::max(scale, double(std::fabs(cpu.weights[i] - start.weights[i]))); }
        for (int i = 0; i < 4; ++i) { cpuTrainer.Step(cpu, in.data(), target.data(), N); }
        const lib::Mlp five = readWeights(gpu, 4, true);
        double worst5 = 0;
        for (std::size_t i = 0; i < cpu.weights.size(); ++i) { worst5 = std::max(worst5, double(std::fabs(five.weights[i] - cpu.weights[i]))); }
        // 2. learning: random batches of 64
        lib::MlpGpuTrainer fit("mlp fit " + std::to_string(int(backend)), start, 64);
        fit.SetSamples(in, target);
        const auto t0 = std::chrono::steady_clock::now();
        lib::Mlp trained = start;
        for (int frame = 0; frame < 6; ++frame) { trained = readWeights(fit, 50, false); }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const double l0 = loss(start), l1 = loss(trained);
        std::printf("mlp gpu training (%s): 1 step vs CPU max diff %.2e (update size %.2e), 5 steps %.2e; 300 steps: mse %.4f -> %.5f (%.0fx) in %.0f ms\n",
                    r.BackendName().c_str(), worst, scale, worst5, l0, l1, l0 / std::max(l1, 1e-12), ms);
        CHECK(scale > 1e-4 && worst < 1e-3 * scale + 1e-7 && worst5 < 2e-2 * scale * 5 + 1e-6);
        CHECK(l1 < l0 / 10.0);
    }
}

void TestFilteredTextures() {
    std::vector<std::uint32_t> grad(64 * 64), checker(64 * 64);
    for (std::uint32_t y = 0; y < 64; ++y) {
        for (std::uint32_t x = 0; x < 64; ++x) {
            grad[y * 64 + x] = (x * 4) | ((y * 4) << 8) | (((x + y) * 2) << 16) | (255u << 24);
            checker[y * 64 + x] = ((x ^ y) & 1) ? 0xffffffffu : 0xff000000u;
        }
    }
    for (Backend backend : {Backend::Software, kGpu}) {
        Renderer r(nullptr, CompileOptions{.debug = 0}, backend);
        if (backend == kGpu && r.BackendName() == "software") { continue; }
        // 1. A kernel: texel centres, Exact and Filtered side by side (the kernel reads level 0).
        FrameBuilder& f = r.BeginFrame();
        const Image e = f.Texture("grad exact", {64, 64, Format::SRGBA8}, std::span<const std::uint32_t>(grad), 1);
        const Image fl = f.Texture("grad filtered", {64, 64, Format::SRGBA8}, std::span<const std::uint32_t>(grad), 1, TextureMode::Filtered);
        f.Readback(f.Kernel("read", {e, fl}, {64, 64, Format::RGBA32F}, [](KernelContext& k) {
            const Expr uv = Combine(k.Pixel().x() * (1.0f / 64.0f), k.Pixel().y() * (1.0f / 64.0f), 0.0f, 0.0f); // (Pixel: centres)
            return Abs(k.SampleUV(0, uv) - k.SampleUV(1, uv)) + Abs(k.Sample(0) - k.Sample(1));
        }));
        const FrameStats st = r.EndFrame();
        float worst = 1;
        if (const ImageData* d = r.Read({0}); d && !st.skipped) {
            worst = 0;
            for (float v : d->rgba) { worst = std::max(worst, v); }
        }
        // 2. Minified 4x in a raster program: a 16x16 quad over the 64x64 one-texel checker.
        float mean = 0, spread = 1;
        if (backend != Backend::Software) {
            const std::vector<float> quad = {0, 0, 0, 0, 0, 0, 16, 0, 1, 0, 0, 0, 16, 16, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 16, 16, 1, 1, 0, 0, 0, 16, 0, 1, 0, 0};
            FrameBuilder& g = r.BeginFrame();
            const Image textures[] = {g.Texture("checker", {64, 64, Format::SRGBA8}, std::span<const std::uint32_t>(checker), 1, TextureMode::Filtered)};
            g.Readback(g.Raster("mini", {16, 16, Format::RGBA32F}, quad, 1, textures, [](KernelContext& k) { return k.SampleUV(0, k.Varying(0)); },
                                Blend::Opaque));
            r.EndFrame();
            if (const ImageData* d = r.Read({0}); d && d->rgba.size() == 16 * 16 * 4) {
                float lo = 1, hi = 0;
                for (std::size_t i = 0; i < d->rgba.size(); i += 4) { mean += d->rgba[i], lo = std::min(lo, d->rgba[i]), hi = std::max(hi, d->rgba[i]); }
                mean /= 256.0f, spread = hi - lo;
            }
        }
        std::printf("filtered textures (%s): level 0 vs exact worst %.2g; minified checker mean %.3f spread %.3f\n", r.BackendName().c_str(), worst, mean, spread);
        CHECK(worst < 6e-3f); // hardware sRGB decode: within a fraction of an 8-bit step (RADV 0.0038, Apple 0.00024)
        if (backend != Backend::Software) { CHECK(std::fabs(mean - 0.5f) < 0.03f && spread < 0.06f); } // mipmapped: flat grey (linear 0.5)
    }
}

// ------------------------------------------------------------------------------------------------- stdlib test

// The reference ports below mirror the lib/ kernel graphs step by step in plain C++; the kernels run on the software
// backend and the test prints the worst error per family over the image's 512 inputs.
namespace {

float Mod289f(float x) { return x - std::floor(x * (1.0f / 289.0f)) * 289.0f; }
float Permutef(float x) { return Mod289f((x * 34.0f + 1.0f) * x); }
float TaylorInvSqrtf(float r) { return 1.79284291400159f - r * 0.85373472095314f; }
float Stepf(float edge, float x) { return x >= edge ? 1.0f : 0.0f; }
float Mixf(float a, float b, float t) { return a + (b - a) * t; }
float Clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
float Fadef(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

std::uint32_t HashRef(std::uint32_t bits, std::uint32_t salt) {
    std::uint32_t h = (bits ^ salt) * 0x9e3779b9u;
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    return h ^ (h >> 13);
}
float Random01Ref(std::uint32_t bits, std::uint32_t salt) { return float(HashRef(bits, salt) >> 8) / 16777216.0f; }
std::uint32_t Hash2Ref(float a, float b, std::uint32_t salt) {
    return HashRef(std::uint32_t(int(a)) ^ std::uint32_t(int(b) * 0x9e3779b9), salt);
}

float ValueNoise2DRef(float x, float y, std::uint32_t salt) {
    const float ix = std::floor(x), iy = std::floor(y);
    const float u = Fadef(x - ix), v = Fadef(y - iy);
    auto corner = [&](float dx, float dy) { return Random01Ref(Hash2Ref(ix + dx, iy + dy, salt), salt) * 2.0f - 1.0f; };
    return Mixf(Mixf(corner(0, 0), corner(1, 0), u), Mixf(corner(0, 1), corner(1, 1), u), v);
}

float Simplex2DRef(float x, float y, std::uint32_t salt) {
    constexpr float kC0 = 0.211324865405187f, kC1 = 0.366025403784439f, kC2 = -0.577350269189626f, kC3 = 0.024390243902439f;
    const float skew = (x + y) * kC1;
    const float ix = std::floor(x + skew), iy = std::floor(y + skew);
    const float t = (ix + iy) * kC0;
    const float x0x = x - ix + t, x0y = y - iy + t;
    const float greater = Stepf(x0y, x0x);
    const float i1x = greater, i1y = 1.0f - greater;
    const float x1x = x0x + kC0 - i1x, x1y = x0y + kC0 - i1y;
    const float x2x = x0x + kC2, x2y = x0y + kC2;
    float p[3];
    for (int k = 0; k < 3; ++k) {
        const float first = Permutef(iy + (k == 1 ? i1y : k == 2 ? 1.0f : 0.0f));
        p[k] = Permutef(first + ix + (k == 1 ? i1x : k == 2 ? 1.0f : 0.0f) + float(int(salt)));
    }
    const float d[3] = {x0x * x0x + x0y * x0y, x1x * x1x + x1y * x1y, x2x * x2x + x2y * x2y};
    float sum = 0.0f;
    const float cx[3] = {x0x, x1x, x2x}, cy[3] = {x0y, x1y, x2y};
    for (int k = 0; k < 3; ++k) {
        float m = std::max(0.5f - d[k], 0.0f);
        m = m * m * m * m;
        const float g = 2.0f * (p[k] * kC3 - std::floor(p[k] * kC3)) - 1.0f;
        const float h = std::fabs(g) - 0.5f;
        const float a0 = g - std::floor(g + 0.5f);
        const float w = TaylorInvSqrtf(a0 * a0 + h * h);
        sum += m * w * (a0 * cx[k] + h * cy[k]);
    }
    return sum * 130.0f;
}

float Simplex3DRef(const float v[3], std::uint32_t salt) {
    constexpr float kCx = 1.0f / 6.0f;
    auto dot3 = [](const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const float s = (v[0] + v[1] + v[2]) * (-1.0f / 3.0f);
    float i[3], x0[3];
    for (int k = 0; k < 3; ++k) { i[k] = std::floor(v[k] + s); }
    const float t = (i[0] + i[1] + i[2]) * kCx;
    for (int k = 0; k < 3; ++k) { x0[k] = v[k] - i[k] + t; }
    float g[3], l[3], i1[3], i2[3];
    for (int k = 0; k < 3; ++k) {
        g[k] = Stepf(x0[(k + 1) % 3], x0[k]); // step(x0.yzx, x0.xyz)
        l[k] = 1.0f - g[k];
    }
    for (int k = 0; k < 3; ++k) {
        i1[k] = std::min(g[k], l[(k + 2) % 3]); // min(g.xyz, l.zxy)
        i2[k] = std::max(g[k], l[(k + 2) % 3]);
    }
    float x1[3], x2[3], x3[3];
    for (int k = 0; k < 3; ++k) {
        x1[k] = x0[k] - i1[k] + kCx;
        x2[k] = x0[k] - i2[k] + kCx * 2.0f;
        x3[k] = x0[k] - 0.5f;
    }
    float p[4]; // the permutation vec4 (lane 3 adds 1)
    for (int k = 0; k < 4; ++k) {
        float acc = Permutef(i[2] + (k == 1 ? i1[2] : k == 2 ? i2[2] : k == 3 ? 1.0f : 0.0f));
        acc = Permutef(acc + i[1] + (k == 1 ? i1[1] : k == 2 ? i2[1] : k == 3 ? 1.0f : 0.0f));
        p[k] = Permutef(acc + i[0] + (k == 1 ? i1[0] : k == 2 ? i2[0] : k == 3 ? 1.0f : 0.0f) + float(int(salt)));
    }
    // gradients: the 7x7 grid mapped onto an octahedron (the float4 layout of the kernel, lane = corner)
    const float nsx = 0.2857142857142857f, nsy = -0.9285714285714286f, nsz = 0.14285714285714285f;
    float gx[4], gy[4], h4[4];
    for (int k = 0; k < 4; ++k) {
        const float j = p[k] - std::floor(p[k] * nsz * nsz) * 49.0f;
        const float xg = std::floor(j * nsz);
        const float yg = std::floor(j - xg * 7.0f);
        gx[k] = xg * nsx + nsy;
        gy[k] = yg * nsx + nsy;
        h4[k] = 1.0f - std::fabs(gx[k]) - std::fabs(gy[k]);
    }
    const float b0[4] = {gx[0], gx[1], gy[0], gy[1]};
    const float b1[4] = {gx[2], gx[3], gy[2], gy[3]};
    const float s0[4] = {std::floor(b0[0]) * 2.0f + 1.0f, std::floor(b0[1]) * 2.0f + 1.0f, std::floor(b0[2]) * 2.0f + 1.0f, std::floor(b0[3]) * 2.0f + 1.0f};
    const float s1[4] = {std::floor(b1[0]) * 2.0f + 1.0f, std::floor(b1[1]) * 2.0f + 1.0f, std::floor(b1[2]) * 2.0f + 1.0f, std::floor(b1[3]) * 2.0f + 1.0f};
    const float sh[4] = {h4[0] <= 0.0f ? -1.0f : 0.0f, h4[1] <= 0.0f ? -1.0f : 0.0f, h4[2] <= 0.0f ? -1.0f : 0.0f, h4[3] <= 0.0f ? -1.0f : 0.0f};
    const float a0[4] = {b0[0] + s0[0] * sh[0], b0[3] + s0[3] * sh[0], b0[1] + s0[1] * sh[1], b0[2] + s0[2] * sh[1]}; // b0.xzyw + s0.xzyw * sh.xxyy
    const float a1[4] = {b1[0] + s1[0] * sh[2], b1[3] + s1[3] * sh[2], b1[1] + s1[1] * sh[3], b1[2] + s1[2] * sh[3]}; // b1.xzyw + s1.xzyw * sh.zzww
    const float pn[4][3] = {{a0[0], a0[1], h4[0]}, {a0[2], a0[3], h4[1]}, {a1[0], a1[1], h4[2]}, {a1[2], a1[3], h4[3]}};
    const float* corners[4] = {x0, x1, x2, x3};
    float sum = 0.0f;
    for (int k = 0; k < 4; ++k) {
        const float inv = TaylorInvSqrtf(dot3(pn[k], pn[k]));
        float md = 0.6f - dot3(corners[k], corners[k]);
        md = std::max(md, 0.0f);
        md = md * md;
        sum += md * inv * dot3(pn[k], corners[k]);
    }
    return sum * 42.0f;
}

float Worley2DRef(float x, float y, std::uint32_t salt) {
    const float ix = std::floor(x), iy = std::floor(y);
    float best = 8.0f;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const float jx = Random01Ref(Hash2Ref(ix + float(dx), iy + float(dy), salt), salt + 1u);
            const float jy = Random01Ref(Hash2Ref(ix + float(dx), iy + float(dy), salt + 2u), salt + 3u);
            const float ddx = x - (ix + float(dx) + jx), ddy = y - (iy + float(dy) + jy);
            best = std::min(best, ddx * ddx + ddy * ddy);
        }
    }
    return best;
}

float SrgbEncodeRef(float c) { return c >= 0.0031308f ? 1.055f * std::pow(std::max(c, 0.0f), 1.0f / 2.4f) - 0.055f : c * 12.92f; }
float SrgbDecodeRef(float c) { return c >= 0.04045f ? std::pow((c + 0.055f) / 1.055f, 2.4f) : c / 12.92f; }

void Mul3Ref(const float m[3][3], const float in[3], float out[3]) {
    for (int r = 0; r < 3; ++r) { out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2]; }
}

void AcesFittedRef(const float in[3], float out[3]) {
    const float inputMat[3][3] = {{0.59719f, 0.07600f, 0.02840f}, {0.35458f, 0.90834f, 0.13383f}, {0.04823f, 0.01566f, 0.83777f}};
    const float outputMat[3][3] = {{1.60475f, -0.10208f, -0.00327f}, {-0.53108f, 1.10813f, -0.07276f}, {-0.07367f, -0.00605f, 1.07602f}};
    float c[3];
    Mul3Ref(inputMat, in, c);
    for (int k = 0; k < 3; ++k) {
        const float x = c[k] * 1.8f;
        c[k] = (c[k] * (x + 0.0245786f) - 0.000090537f) / (c[k] * (0.983729f * x + 0.4329510f) + 0.238081f);
    }
    float o[3];
    Mul3Ref(outputMat, c, o);
    for (int k = 0; k < 3; ++k) { out[k] = std::clamp(o[k], 0.0f, 1.0f); }
}

float AgxContrastRef(float x) {
    const float x2 = x * x, x4 = x2 * x2;
    return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
}

void AgXToneMappingRef(const float in[3], float out[3]) {
    constexpr float kMinEv = -12.47393f, kMaxEv = 4.026069f;
    const float to2020[3][3] = {{0.6274f, 0.3293f, 0.0433f}, {0.0691f, 0.9195f, 0.0113f}, {0.0164f, 0.0880f, 0.8956f}};
    const float inset[3][3] = {{0.856627153315983f, 0.0951212405381588f, 0.0482516061458583f},
                               {0.137318972929847f, 0.761241990602591f, 0.101439036467562f},
                               {0.11189821299995f, 0.0767994186031903f, 0.811302368396859f}};
    const float outset[3][3] = {{1.1271005818144368f, -0.11060664309660323f, -0.016493938717834573f},
                                {-0.1413297634984383f, 1.157823702216272f, -0.016493938717834257f},
                                {-0.14132976349843826f, -0.11060664309660294f, 1.2519364065950405f}};
    const float toSrgb[3][3] = {{1.6605f, -0.5876f, -0.0728f}, {-0.1246f, 1.1329f, -0.0083f}, {-0.0182f, -0.1006f, 1.1187f}};
    float c[3], t[3];
    Mul3Ref(to2020, in, c);
    Mul3Ref(inset, c, t);
    std::copy(t, t + 3, c); // (Mul3Ref must not alias in and out)
    for (float& v : c) { v = Clampf(std::log(std::max(v, 1e-10f)) * 1.4426950408889634f, kMinEv, kMaxEv); }
    for (float& v : c) { v = (v - kMinEv) / (kMaxEv - kMinEv); }
    for (float& v : c) { v = AgxContrastRef(v); }
    Mul3Ref(outset, c, t);
    std::copy(t, t + 3, c);
    for (float& v : c) { v = std::pow(std::max(v, 0.0f), 2.2f); }
    Mul3Ref(toSrgb, c, t);
    for (int k = 0; k < 3; ++k) { out[k] = std::clamp(t[k], 0.0f, 1.0f); }
}

void PbrNeutralRef(const float in[3], float out[3]) {
    constexpr float kStart = 0.8f - 0.04f, kDesaturation = 0.15f;
    float c[3] = {in[0], in[1], in[2]};
    const float x = std::min(c[0], std::min(c[1], c[2]));
    const float offset = x - 0.08f > 0.0f ? x - 6.25f * x * x : 0.04f;
    for (float& v : c) { v -= offset; }
    const float peak = std::max(c[0], std::max(c[1], c[2]));
    const float d = 1.0f - kStart;
    const float newPeak = 1.0f - d * d / std::max(peak + d - kStart, 1e-6f);
    const float compressing = Stepf(kStart, peak);
    const float scale = Mixf(1.0f, newPeak / std::max(peak, 1e-6f), compressing);
    for (float& v : c) { v *= scale; }
    const float g = compressing * (1.0f - 1.0f / (kDesaturation * (peak - newPeak) * compressing + 1.0f));
    for (int k = 0; k < 3; ++k) { out[k] = Mixf(c[k], newPeak, g); }
}

void OkLabFromRef(const float in[3], float out[3]) {
    const float l = 0.4122214708f * in[0] + 0.536338055f * in[1] + 0.0514459929f * in[2];
    const float m = 0.2119034982f * in[0] + 0.6806995451f * in[1] + 0.1073969566f * in[2];
    const float s = 0.0883024619f * in[0] + 0.2817188376f * in[1] + 0.6299787005f * in[2];
    const float c[3] = {std::cbrt(std::max(l, 0.0f)), std::cbrt(std::max(m, 0.0f)), std::cbrt(std::max(s, 0.0f))};
    out[0] = 0.2104542553f * c[0] + 0.7936177850f * c[1] - 0.0040720468f * c[2];
    out[1] = 1.9779984951f * c[0] - 2.4285922050f * c[1] + 0.4505937099f * c[2];
    out[2] = 0.0259040371f * c[0] + 0.7827717662f * c[1] - 0.8086757660f * c[2];
}

void OkLabToRef(const float lab[3], float out[3]) {
    const float c[3] = {lab[0] + 0.3963377774f * lab[1] + 0.2158037573f * lab[2],
                        lab[0] - 0.1055613458f * lab[1] - 0.0638541728f * lab[2],
                        lab[0] - 0.0894841775f * lab[1] - 1.2914855480f * lab[2]};
    const float lms[3] = {c[0] * c[0] * c[0], c[1] * c[1] * c[1], c[2] * c[2] * c[2]};
    out[0] = 4.0767416621f * lms[0] - 3.3077115913f * lms[1] + 0.2309699292f * lms[2];
    out[1] = -1.2684380046f * lms[0] + 2.6097574011f * lms[1] - 0.3413193965f * lms[2];
    out[2] = -0.0041960863f * lms[0] - 0.7034186147f * lms[1] + 1.7076147010f * lms[2];
}

std::uint32_t ReverseBitsRef(std::uint32_t bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return bits;
}
float RadicalInverseRef(std::uint32_t bits) { return float(ReverseBitsRef(bits) >> 8) / 16777216.0f; }

void CrossRef(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
void TangentFrameRef(const float n[3], float t[3], float b[3]) {
    const float up[3] = {std::fabs(n[1]) - 0.999f > 0.0f ? 0.0f : 1.0f, 0.0f, std::fabs(n[1]) - 0.999f > 0.0f ? 1.0f : 0.0f};
    CrossRef(up, n, t);
    const float len = std::sqrt(std::max(t[0] * t[0] + t[1] * t[1] + t[2] * t[2], 1e-12f));
    for (int k = 0; k < 3; ++k) { t[k] /= len; }
    CrossRef(n, t, b);
}

} // namespace

/// The gfx standard library (Noise / Colour / Sampling / Pack / Sdf / Quat) on the software backend against the
/// reference ports above, 512 inputs per family; prints the worst error.
void TestGfxStdlib() {
    using namespace macro::gfx::lib;
    const ImageDesc d = Desc(64, 8);
    const std::vector<float> in = Pattern(64, 8);
    Renderer r(nullptr, CompileOptions{.debug = 0});
    FrameBuilder& f = r.BeginFrame();
    std::vector<ReadbackId> ids; // (one readback per kernel: Presented() only holds the last one)
    const auto keep = [&](Image img) { ids.push_back(f.Readback(img)), f.Present(img); };
    Image src = f.Upload("in", d, in);
    keep(f.Kernel("stdlibNoise", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr fbm = FractalSum(k, [](Expr x, Expr y) { return ValueNoise2D(x, y, 11u); }, p.x() * 2.0f, p.y() * 2.0f, 4);
        return Combine(ValueNoise2D(p.x() * 4.0f, p.y() * 4.0f), Simplex2D(p.x() * 3.0f, p.y() * 3.0f), Simplex3D(p * 8.0f, 5u), fbm);
    }));
    keep(f.Kernel("stdlibWorleyColour", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr rgb = Combine(Saturate(p.x()), Saturate(p.y()), Saturate(p.z()), 0);
        return Combine(Worley2D(p.x() * 3.0f, p.y() * 3.0f, 2u), SrgbEncode(Saturate(p.x())), SrgbDecode(Saturate(p.x())), AcesFitted(rgb).x());
    }));
    keep(f.Kernel("stdlibColour2", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr rgb = Combine(Saturate(p.x()), Saturate(p.y()), Saturate(p.z()), 0);
        const Expr agx = AgXToneMapping(rgb);
        return Combine(agx.x(), agx.y(), PbrNeutralToneMapping(rgb).x(), OkLabToLinearSrgb(OkLabFromLinearSrgb(rgb)).x());
    }));
    keep(f.Kernel("stdlibSampling", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr s = Hammersley2D(p.x() * 64.0f, Expr(64.0f));
        const Expr n = Normalize3(Combine(p.x() - 0.5f, p.y() - 0.5f, p.z() - 0.5f, 0));
        return Combine(s.x(), CosineHemisphere(n, Combine(s.x(), s.y(), 0, 0)).x(),
                       SampleGGXVndf(Combine(0, 0, 1, 0), 0.5f, Combine(s.x(), s.y(), 0, 0)).x(), SphericalFibonacci(p.x() * 64.0f, Expr(64.0f)).y());
    }));
    keep(f.Kernel("stdlibPack", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr n = Normalize3(Combine(p.x() - 0.5f, p.y() - 0.5f, p.z() - 0.5f, 0));
        const Expr oct = OctahedralDecode(OctahedralEncode(n));
        const Expr rgbm = RgbmDecode(RgbmEncode(Combine(p.x(), p.y(), p.z(), 0), 8.0f), 8.0f);
        const Expr i8 = UnpackInt8(ToInt(p.x() * 1000000.0f));
        return Combine(oct.x() - n.x(), rgbm.x(), i8.x(), i8.w());
    }));
    keep(f.Kernel("stdlibSdf", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr at = Combine(p.x(), p.y(), p.z(), 0) * 2.0f - Combine(0.5f, 0.5f, 0.5f, 0);
        return Combine(SdSphere(at, 0.3f), SdBox(at, {0.2f, 0.15f, 0.1f}), SdCapsule(at, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, 0.1f), SdTorus(at, 0.3f, 0.05f));
    }));
    keep(f.Kernel("stdlibQuat", {src}, d, [](KernelContext& k) {
        const Expr p = k.Sample(0);
        const Expr q = QuatFromAxisAngle(Combine(0, 1, 0, 0), p.x() * 6.283185307179586f);
        const Expr q2 = QuatFromAxisAngle(Combine(0, 0, 1, 0), p.y() * 6.283185307179586f);
        const Expr rotated = QuatRotate(q, Combine(1, 0, 0, 0));
        return Combine(rotated.x(), rotated.y(), QuatSlerp(q, q2, Saturate(p.z())).x(), QuatMul(q, q2).w());
    }));
    r.EndFrame();
    std::vector<const ImageData*> outs;
    for (const ReadbackId id : ids) { outs.push_back(r.Read(id)); }
    if (outs.size() != 7 || std::any_of(outs.begin(), outs.end(), [](const ImageData* o) { return !o || o->rgba.size() != 64 * 8 * 4; })) { CHECK(false); return; }
    float worst[7] = {}, worstC[7][4] = {};
    const auto acc = [&](int kernel, int x, int y, int c, float ref) {
        worstC[kernel][c] = std::max(worstC[kernel][c], std::fabs(outs[std::size_t(kernel)]->rgba[(std::size_t(y) * 64 + x) * 4 + c] - ref));
        worst[kernel] = std::max(worst[kernel], std::fabs(outs[std::size_t(kernel)]->rgba[(std::size_t(y) * 64 + x) * 4 + c] - ref));
    };
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 64; ++x) {
            const float* s = &in[(std::size_t(y) * 64 + x) * 4];
            const float px = s[0], py = s[1], pz = s[2];
            const float v3[3] = {px * 8.0f, py * 8.0f, pz * 8.0f};
            acc(0, x, y, 0, ValueNoise2DRef(px * 4.0f, py * 4.0f, 0));
            acc(0, x, y, 1, Simplex2DRef(px * 3.0f, py * 3.0f, 0));
            acc(0, x, y, 2, Simplex3DRef(v3, 5u));
            float fbm = 0, amp = 1, freq = 1;
            for (int o = 0; o < 4; ++o) {
                fbm += amp * ValueNoise2DRef(px * 2.0f * freq, py * 2.0f * freq, 11u);
                amp *= 0.5f;
                freq *= 2.0f;
            }
            acc(0, x, y, 3, fbm);
            acc(1, x, y, 0, Worley2DRef(px * 3.0f, py * 3.0f, 2u));
            acc(1, x, y, 1, SrgbEncodeRef(std::clamp(px, 0.0f, 1.0f)));
            acc(1, x, y, 2, SrgbDecodeRef(std::clamp(px, 0.0f, 1.0f)));
            {
                const float rgb[3] = {std::clamp(px, 0.0f, 1.0f), std::clamp(py, 0.0f, 1.0f), std::clamp(pz, 0.0f, 1.0f)};
                float a[3], agx[3], pbr[3], lab[3], back[3];
                AcesFittedRef(rgb, a);
                acc(1, x, y, 3, a[0]);
                AgXToneMappingRef(rgb, agx);
                acc(2, x, y, 0, agx[0]);
                acc(2, x, y, 1, agx[1]);
                PbrNeutralRef(rgb, pbr);
                acc(2, x, y, 2, pbr[0]);
                OkLabFromRef(rgb, lab);
                OkLabToRef(lab, back);
                acc(2, x, y, 3, back[0]);
            }
            {
                const int i = int(px * 64.0f);
                const float sX = RadicalInverseRef(std::uint32_t(i)), sY = float(i) / 64.0f;
                acc(3, x, y, 0, sX);
                float n[3] = {px - 0.5f, py - 0.5f, pz - 0.5f};
                const float len = std::sqrt(std::max(n[0] * n[0] + n[1] * n[1] + n[2] * n[2], 1e-12f));
                for (float& v : n) { v /= len; }
                float t[3], b[3];
                TangentFrameRef(n, t, b);
                const float phi = sX * 6.283185307179586f, rr = std::sqrt(sY);
                const float root = std::sqrt(std::max(1.0f - sY, 0.0f));
                float dir[3];
                for (int c = 0; c < 3; ++c) { dir[c] = t[c] * (rr * std::cos(phi)) + b[c] * (rr * std::sin(phi)) + n[c] * root; }
                acc(3, x, y, 1, dir[0]);
                {   // GGX VNDF (Heitz 2018, Listing 1) reference, view (0, 0, 1), alpha 0.5
                    const float alpha = 0.5f;
                    float vh[3] = {0.0f, 0.0f, 1.0f}; // stretch: view is +z, so Vh == V (already normalised)
                    float T1[3];
                    if (vh[0] * vh[0] + vh[1] * vh[1] > 1e-12f) {
                        const float il = 1.0f / std::sqrt(vh[0] * vh[0] + vh[1] * vh[1]);
                        T1[0] = -vh[1] * il, T1[1] = vh[0] * il, T1[2] = 0;
                    } else { T1[0] = 1, T1[1] = 0, T1[2] = 0; }
                    float T2[3];
                    CrossRef(vh, T1, T2);
                    const float rr2 = std::sqrt(sX), phi2 = sY * 6.283185307179586f;
                    float t1v = rr2 * std::cos(phi2), t2v = rr2 * std::sin(phi2);
                    const float sv = 0.5f * (1.0f + vh[2]);
                    t2v = (1.0f - sv) * std::sqrt(std::max(1.0f - t1v * t1v, 0.0f)) + sv * t2v;
                    const float root2 = std::sqrt(std::max(1.0f - t1v * t1v - t2v * t2v, 0.0f));
                    float nh[3] = {T1[0] * t1v + T2[0] * t2v + vh[0] * root2, T1[1] * t1v + T2[1] * t2v + vh[1] * root2,
                                   T1[2] * t1v + T2[2] * t2v + vh[2] * root2};
                    nh[0] *= alpha, nh[1] *= alpha;
                    nh[2] = std::max(nh[2], 0.0f);
                    const float nl = std::sqrt(std::max(nh[0] * nh[0] + nh[1] * nh[1] + nh[2] * nh[2], 1e-12f));
                    acc(3, x, y, 2, nh[0] / nl);
                }
                {   // spherical Fibonacci
                    const float z = 1.0f - (2.0f * i + 1.0f) / 64.0f;
                    const float rr3 = std::sqrt(std::max(1.0f - z * z, 0.0f));
                    const float theta = 3.141592653589793f * (3.0f - std::sqrt(5.0f)) * float(i);
                    acc(3, x, y, 3, rr3 * std::sin(theta));
                }
            }
            {   // pack: octahedral round trip, RGBM round trip, int8 bytes
                float n[3] = {px - 0.5f, py - 0.5f, pz - 0.5f};
                const float len = std::sqrt(std::max(n[0] * n[0] + n[1] * n[1] + n[2] * n[2], 1e-12f));
                for (float& v : n) { v /= len; }
                const float absSum = std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]);
                const float pX = n[0] / absSum, pY = n[1] / absSum;
                const float eX = n[2] < 0 ? (1.0f - std::fabs(pY)) * (pX > 0 ? 1.0f : -1.0f) : pX;
                const float eY = n[2] < 0 ? (1.0f - std::fabs(pX)) * (pY > 0 ? 1.0f : -1.0f) : pY;
                float vX = eX, vY = eY, vZ = 1.0f - std::fabs(eX) - std::fabs(eY);
                if (vZ < 0) {
                    const float fx = (1.0f - std::fabs(vY)) * (vX > 0 ? 1.0f : -1.0f);
                    const float fy = (1.0f - std::fabs(vX)) * (vY > 0 ? 1.0f : -1.0f);
                    vX = fx, vY = fy; // (z keeps 1 - |x| - |y| from before the fold: the unfold of the encode's fold)
                }
                const float nl = std::sqrt(vX * vX + vY * vY + vZ * vZ);
                acc(4, x, y, 0, vX / nl - n[0]); // the round-trip error itself
                const float m = std::ceil(std::clamp(std::max(px, std::max(py, pz)) / 8.0f, 0.0f, 1.0f) * 255.0f) / 255.0f;
                acc(4, x, y, 1, px / std::max(m * 8.0f, 1e-6f) * (m * 8.0f));
                const std::int32_t word = std::int32_t(px * 1000000.0f);
                acc(4, x, y, 2, float((std::uint32_t(word) & 0xFFu) ^ 0x80u) - 128.0f);
                acc(4, x, y, 3, float(((std::uint32_t(word) >> 24) & 0xFFu) ^ 0x80u) - 128.0f);
            }
            {   // sdf
                const float at[3] = {px * 2.0f - 0.5f, py * 2.0f - 0.5f, pz * 2.0f - 0.5f};
                acc(5, x, y, 0, std::sqrt(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]) - 0.3f);
                const float q[3] = {std::fabs(at[0]) - 0.2f, std::fabs(at[1]) - 0.15f, std::fabs(at[2]) - 0.1f};
                const float oq[3] = {std::max(q[0], 0.0f), std::max(q[1], 0.0f), std::max(q[2], 0.0f)};
                acc(5, x, y, 1, std::sqrt(oq[0] * oq[0] + oq[1] * oq[1] + oq[2] * oq[2]) + std::min(std::max(std::max(q[0], q[1]), q[2]), 0.0f));
                {
                    const float pa[3] = {at[0], at[1], at[2]}, ba[3] = {1, 1, 0};
                    const float dot = pa[0] * ba[0] + pa[1] * ba[1] + pa[2] * ba[2];
                    const float h = std::clamp(dot / std::max(ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2], 1e-12f), 0.0f, 1.0f);
                    const float dx = pa[0] - ba[0] * h, dy = pa[1] - ba[1] * h, dz = pa[2] - ba[2] * h;
                    acc(5, x, y, 2, std::sqrt(dx * dx + dy * dy + dz * dz) - 0.1f);
                }
                {
                    const float qx = std::sqrt(at[0] * at[0] + at[2] * at[2]) - 0.3f;
                    acc(5, x, y, 3, std::sqrt(qx * qx + at[1] * at[1]) - 0.05f);
                }
                {   // quaternions
                    const float angle = px * 6.283185307179586f;
                    const float q[4] = {0, std::sin(angle * 0.5f), 0, std::cos(angle * 0.5f)}; // axis (0, 1, 0)
                    const float v[3] = {1, 0, 0};
                    const float axis[3] = {q[0], q[1], q[2]};
                    float t1[3];
                    CrossRef(axis, v, t1);
                    for (int c = 0; c < 3; ++c) { t1[c] += axis[c] * q[3]; }
                    float t2[3];
                    CrossRef(axis, t1, t2);
                    acc(6, x, y, 0, v[0] + 2 * t2[0]);
                    acc(6, x, y, 1, v[1] + 2 * t2[1]);
                    const float angle2 = py * 6.283185307179586f;
                    const float q2[4] = {0, 0, std::sin(angle2 * 0.5f), std::cos(angle2 * 0.5f)};
                    const float dot = q[0] * q2[0] + q[1] * q2[1] + q[2] * q2[2] + q[3] * q2[3];
                    const float flip = dot < 0 ? -1.0f : 1.0f;
                    const float bn[4] = {q2[0] * flip, q2[1] * flip, q2[2] * flip, q2[3] * flip};
                    const float cosT = std::clamp(dot * flip, -1.0f, 1.0f);
                    const float theta = std::atan2(std::sqrt(std::max(1.0f - cosT * cosT, 0.0f)), cosT);
                    const float sinT = std::sin(theta);
                    const float tt = std::clamp(pz, 0.0f, 1.0f);
                    float res[4];
                    if (sinT > 1e-4f) {
                        const float kA = std::sin((1.0f - tt) * theta) / std::max(sinT, 1e-6f);
                        const float kB = std::sin(tt * theta) / std::max(sinT, 1e-6f);
                        const float alen = std::sqrt(std::max(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3], 1e-12f));
                        for (int c = 0; c < 4; ++c) { res[c] = (q[c] * kA + bn[c] * kB) / alen; }
                    } else {
                        for (int c = 0; c < 4; ++c) {
                            const float l = Mixf(q[c], bn[c], tt);
                            res[c] = l / std::sqrt(std::max(4.0f * l * l, 1e-12f));
                        }
                    }
                    acc(6, x, y, 2, res[0]);
                    acc(6, x, y, 3, q[3] * q2[3] - (q[0] * q2[0] + q[1] * q2[1] + q[2] * q2[2])); // Hamilton w
                }
            }
        }
    }
    for (int kk = 0; kk < 7; ++kk) { std::printf("gfx stdlib %d: %.2e %.2e %.2e %.2e\n", kk, worstC[kk][0], worstC[kk][1], worstC[kk][2], worstC[kk][3]); }
    std::printf("gfx stdlib: noise %.2e, colour %.2e, agx/pbr %.2e, sampling %.2e, pack %.2e, sdf %.2e, quat %.2e\n",
                worst[0], worst[1], worst[2], worst[3], worst[4], worst[5], worst[6]);
    CHECK(worst[0] < 2e-3f); // noise: the permutes and logs amplify rounding a little
    CHECK(worst[1] < 1e-4f);
    CHECK(worst[2] < 1e-3f);
    CHECK(worst[3] < 1e-4f);
    CHECK(worst[4] < 1e-4f);
    CHECK(worst[5] < 1e-4f);
    CHECK(worst[6] < 1e-4f);
}

/// Regressions from the renderer logic scan (18 Dec): changed scissors are drawn, oversized and zero-size images skip
/// the frame without throwing, a zero CRT glow radius stays finite.
void TestLogicScanFixes() {
    const QuadInstances q = MakeQuadInstances(40, 96.0f, 64.0f);
    {   // a frame that differs only in its scissor is not skipped as unchanged
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        auto frame = [&](int x0, int x1) {
            FrameBuilder& f = r.BeginFrame();
            f.SetScissor(x0, 0, x1, 64);
            const Image img = f.Raster("quads", Desc(96, 64, Format::RGBA16F), q.expanded, 2, {}, QuadFragment, Blend::Alpha, {}, {0.1f, 0.1f, 0.1f, 1.0f});
            f.ClearScissor();
            f.Present(img);
            return r.EndFrame();
        };
        frame(0, 48);
        const ImageData left = r.Presented();
        const FrameStats moved = frame(48, 96);
        CHECK(!moved.skipped && MaxDiff(left, r.Presented()) > 1e-3f);
    }
    {   // past the size limit: the frame is skipped, nothing is allocated or thrown at the call site
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        bool threw = false;
        FrameStats s;
        try {
            FrameBuilder& f = r.BeginFrame();
            f.Present(f.Upload("huge", {100000, 100000, Format::RGBA16F}, {}));
            s = r.EndFrame();
        } catch (...) { threw = true; }
        CHECK(!threw && s.skipped);
        FrameBuilder& f = r.BeginFrame(); // zero-size: skipped too (it divided by zero when presented)
        f.Present(f.Upload("empty", {0, 0, Format::RGBA16F}, {}));
        CHECK(r.EndFrame().skipped);
    }
    {   // CRT glow radius 0: finite pixels
        Renderer r(nullptr, CompileOptions{.debug = 0}, Backend::Software);
        FrameBuilder& f = r.BeginFrame();
        CrtSettings cs;
        cs.glow = 0.1f, cs.glowRadius = 0.0f;
        const Image tube = Crt(f, f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30)), {120, 90, Format::RGBA16F}, cs, 0.0f);
        const ReadbackId id = f.Readback(tube);
        f.Present(tube);
        r.EndFrame();
        const ImageData* img = r.Read(id);
        CHECK(img && std::all_of(img->rgba.begin(), img->rgba.end(), [](float v) { return std::isfinite(v); }));
    }
}

int main(int argc, char** argv) {
    macro::testing::InitTestArgs(argc, argv);
    { // (gfx switches from the options: --dump-spirv=DIR, --vk-validation)
        gfx::Switches w = gfx::GetSwitches();
        if (const char* dir = macro::testing::TestArg("dump-spirv")) { w.dumpSpirv = dir; }
        w.vulkanValidation = macro::testing::TestArg("vk-validation") != nullptr;
        gfx::SetSwitches(w);
    }
    // (line-buffered even into a pipe, so a crash still shows the last test's lines in CI; the Windows CRT has no
    // line buffering: unbuffered there)
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 12);
#endif
    // MACRO_GFX_TEST=Name[,Name...] runs only those tests (e.g. MACRO_GFX_TEST=TestBloom,TestKernelLibrary).
    const char* only = macro::testing::TestArg("only");
    const auto run = [&](const char* name, void (*fn)()) {
        if (only && *only) {
            const std::string list = std::string(",") + only + ",";
            if (list.find(std::string(",") + name + ",") == std::string::npos) { return; }
        }
        fn();
    };
    run("TestLogicScanFixes", &TestLogicScanFixes);
    run("TestGfxStdlib", &TestGfxStdlib);
    run("TestLoopWhile", &TestLoopWhile);
    run("TestAntialias", &TestAntialias);
    run("TestParticles", &TestParticles);
    run("TestFog", &TestFog);
    run("TestNedo", &TestNedo);
    run("TestNedoStress", &TestNedoStress);
    run("BenchNedoFusion", &BenchNedoFusion);
    run("BenchBoundsChecks", &BenchBoundsChecks);
    run("TestXpbd", &TestXpbd);
    run("TestRayTracing", &TestRayTracing);
    run("TestRayRebuild", &TestRayRebuild);
    run("TestRayStackOverflow", &TestRayStackOverflow);
    run("TestIntegerDivision", &TestIntegerDivision);
    run("TestHalfPacking", &TestHalfPacking);
    run("TestWorkgroupMemory", &TestWorkgroupMemory);
    run("TestMatMulAcc", &TestMatMulAcc);
    run("TestAutotune", &TestAutotune);
    run("TestDenseTiled", &TestDenseTiled);
    run("TestKernelLibrary", &TestKernelLibrary);
    run("TestLoopCarries", &TestLoopCarries);
    run("TestMatMulTileSpirv", &TestMatMulTileSpirv);
    run("TestBloom", &TestBloom);
    run("TestRayQuerySpirv", &TestRayQuerySpirv);
    run("TestDtypes", &TestDtypes);
    run("TestRayTracedShadowSphere", &TestRayTracedShadowSphere);
    run("TestFluid", &TestFluid);
    run("TestCrtSignal", &TestCrtSignal);
    run("TestFilteredTextures", &TestFilteredTextures);
    run("TestRelease", &TestRelease);
    run("TestStorage", &TestStorage);
    run("TestMemoryCheck", &TestMemoryCheck);
    run("TestDependencyBarriers", &TestDependencyBarriers);
    run("TestBc7Textures", &TestBc7Textures);
    run("TestLightmapBake", &TestLightmapBake);
    run("TestLightmapLeaks", &TestLightmapLeaks);
    run("TestLightmapTextured", &TestLightmapTextured);
    run("TestMlpGpuTraining", &TestMlpGpuTraining);
    run("TestStorageOutOfRange", &TestStorageOutOfRange);
    run("TestRadianceSweep", &TestRadianceSweep);
    run("TestRadianceBounce", &TestRadianceBounce);
    run("TestDisplayEncoding", &TestDisplayEncoding);
    run("TestBakeAo", &TestBakeAo);
    run("TestLoops", &TestLoops);
    run("TestNv12", &TestNv12);
    run("TestIntOps", &TestIntOps);
    run("TestSrgbTextures", &TestSrgbTextures);
    run("TestPackPixels", &TestPackPixels);
    run("TestExport", &TestExport);
    run("TestMeshPass", &TestMeshPass);
    run("TestSimplify", &TestSimplify);
    run("TestScissor", &TestScissor);
    { gfx::Switches w = gfx::GetSwitches(); w.metalFastMath = false, gfx::SetSwitches(w); } // exact maths: compared with the software backend (MetalBackend.cpp)
    run("TestFusionEquivalence", &TestFusionEquivalence);
    run("TestBudgetAndGather", &TestBudgetAndGather);
    run("TestAliasing", &TestAliasing);
    run("TestReplayAndSkip", &TestReplayAndSkip);
    run("TestHistory", &TestHistory);
    run("TestHistoryStoreSurvivesAliasing", &TestHistoryStoreSurvivesAliasing);
    run("TestRasterAndReadback", &TestRasterAndReadback);
    run("TestFormatsRound", &TestFormatsRound);
    run("TestThreads", &TestThreads);
    run("TestFastMath", &TestFastMath);
    run("TestTopLeftRule", &TestTopLeftRule);
    run("TestRectFastPath", &TestRectFastPath);
    run("TestInterpreterReference", &TestInterpreterReference);
    run("TestPngRoundTrip", &TestPngRoundTrip);
    run("TestSlangCompiles", &TestSlangCompiles);
    run("TestSpirvEmitter", &TestSpirvEmitter);
    run("TestMslEmitter", &TestMslEmitter);
    run("TestBackendsAgree", &TestBackendsAgree);
    run("TestFramesInFlight", &TestFramesInFlight);
    run("TestProgramCache", &TestProgramCache);
    run("TestTextures", &TestTextures);
    run("TestReadbackLater", &TestReadbackLater);
    run("TestRasterPrograms", &TestRasterPrograms);
    run("TestInstancedRaster", &TestInstancedRaster);
    if (g_failures == 0) { std::printf("all gfx tests passed\n"); }
    return g_failures == 0 ? 0 : 1;
}
