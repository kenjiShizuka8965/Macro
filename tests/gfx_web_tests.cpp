// WebGPU backend tests, run in a browser (tools/web/gfx_web_tests.html, headless Chrome in CI): the same frames on
// the software backend and on WebGPU, compared. WebGPU results arrive asynchronously (ReadbackLater), so the page
// calls gfx_web_test_step() once per animation frame until it returns 0 (passed), -1 (failed) or -2 (no WebGPU adapter: skipped).
#include <bit>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "macro/gfx/effects/Crt.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"

namespace macro::gfx { int WebGpuErrors(); }

using namespace macro;
using namespace macro::gfx;

namespace {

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

std::vector<float> QuadVerts(float x0, float y0, float x1, float y1, std::initializer_list<std::array<float, 4>> perCorner) {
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

/// 3D mesh passes (as the render module's 3D): perspective, depth test, a shared depth buffer across two passes, back
/// faces culled, perspective-correct varyings; `flip` = the y-flipped vertex program with Cull::Front (views into textures).
KernelGraph MeshVertex(bool flip) {
    return BuildVertexProgram([flip](KernelContext& k) {
        const Expr p = Combine(k.Attribute(0), k.Attribute(1), k.Attribute(2), 1.0f);
        const Expr clip = Combine(k.Instance(0), k.Instance(1), k.Instance(2), k.Instance(3)) * p.x() + Combine(k.Instance(4), k.Instance(5), k.Instance(6), k.Instance(7)) * p.y() +
                          Combine(k.Instance(8), k.Instance(9), k.Instance(10), k.Instance(11)) * p.z() + Combine(k.Instance(12), k.Instance(13), k.Instance(14), k.Instance(15));
        const Expr colour = Combine(k.Instance(16), k.Instance(17), k.Instance(18), k.Instance(19));
        return VertexOutput{flip ? Combine(clip.x(), -clip.y(), clip.z(), clip.w()) : clip, {colour, Combine(k.Attribute(3), k.Attribute(3), 0.0f, 1.0f)}};
    }, 2);
}

Image MeshScene(FrameBuilder& f, int frame, bool flip) {
    static const KernelGraph vertex[2] = {MeshVertex(false), MeshVertex(true)};
    static const KernelGraph frag = BuildProgram([](KernelContext& k) { return k.Varying(0) * (k.Varying(1).x() * 0.7f + 0.3f); }, 0);
    // quads in the plane z = depth, counter-clockwise from +z (clockwise = `back`), off-centre so that a flip shows
    auto quad = [](float x, float y, float z, float s, bool back) {
        std::vector<float> v{x - s, y - s, z, 0, x + s, y - s, z, 1, x + s, y + s, z, 1, x - s, y - s, z, 0, x + s, y + s, z, 1, x - s, y + s, z, 0};
        if (back) { for (int t = 0; t < 2; ++t) { std::swap_ranges(v.begin() + t * 12 + 4, v.begin() + t * 12 + 8, v.begin() + t * 12 + 8); } }
        return v;
    };
    const Mat4 proj = Mat4::Perspective(1.1f, 64.0f / 48.0f, 0.5f, 50.0f) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, 0.15f + 0.05f * float(frame)));
    auto record = [&](std::array<float, 4> c) {
        std::vector<float> r(proj.Data(), proj.Data() + 16);
        r.insert(r.end(), c.begin(), c.end());
        return r;
    };
    static std::vector<float> nearQ, farQ, backQ, rr, gr, br;
    nearQ = quad(0.4f, 0.3f, -2.5f, 0.6f, false), farQ = quad(-0.5f, -0.2f, -4.0f, 2.5f, false), backQ = quad(-0.6f, 0.5f, -2.0f, 0.4f, true);
    rr = record({1, 0.2f, 0.1f, 1}), gr = record({0.2f, 1, 0.3f, 1}), br = record({0.3f, 0.4f, 1, 1});
    const MeshDraw a[2] = {{1, 0, nearQ, 0, 0, rr}, {3, 0, backQ, 0, 0, br}}, b[1] = {{2, 0, farQ, 0, 0, gr}};
    MeshPass p{.vertexFloats = 4, .instanceFloats = 20, .vertex = &vertex[flip ? 1 : 0], .varyings = 2, .fragment = &frag, .draws = a,
               .clear = {0.05f, 0.05f, 0.1f, 1}, .depth = "view", .cull = flip ? Cull::Front : Cull::Back};
    const Image first = f.RasterMeshes("near", {64, 48, Format::RGBA16F}, p);
    p.draws = b, p.base = first, p.clearDepth = false;
    return f.RasterMeshes("far", {64, 48, Format::RGBA16F}, p);
}

struct Scene {
    const char* name;
    std::function<Image(FrameBuilder&, int)> record; // returns the image to compare
    float tolerance;  // per value, relative above 1
    float outliers;   // fraction of values allowed above it (raster edges)
    int frames = 4;
};

struct Compare {
    std::vector<float> reference; // software, per frame
    double worst = 0, sum = 0;
    std::size_t over = 0, total = 0, arrived = 0;
};

std::vector<Scene> g_scenes;
std::unique_ptr<Renderer> g_sw, g_gpu, g_window;
std::vector<std::unique_ptr<Compare>> g_compare;
std::size_t g_scene = 0;
int g_frame = 0, g_waits = 0, g_failures = 0, g_windowFrames = 0;
std::vector<float> g_texPx, g_art;
std::vector<Vertex> g_tris, g_quad;

void Fail(const char* what) {
    ++g_failures;
    std::printf("FAILED: %s\n", what);
}

void Setup() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // WASI stdout is not a terminal: flush per line
    g_texPx.resize(16 * 16 * 4);
    for (std::size_t i = 0; i < g_texPx.size(); ++i) { g_texPx[i] = float((i * 37) % 101) / 100.0f; }
    g_art = Pattern(16, 16);
    for (int i = 0; i < 40; ++i) {
        const float cx = float((i * 37) % 60) + 2.0f, cy = float((i * 23) % 44) + 2.0f, r = 3.0f + float(i % 7);
        for (int k = 0; k < 3; ++k) {
            const float a = float(i) * 0.7f + float(k) * 2.094f;
            g_tris.push_back({cx + std::cos(a) * r, cy + std::sin(a) * r, 0.5f + 0.4f * std::cos(a), 0.5f + 0.4f * std::sin(a), 0.9f, 0.6f, 0.3f, 0.7f});
        }
    }
    // 3 x 2 pixels per texel: texel boundaries fall between pixel centres (no nearest-sampling ties)
    g_quad = {{4, 4, 0, 0, 1, 1, 1, 1}, {52, 4, 1, 0, 1, 1, 1, 1}, {52, 36, 1, 1, 1, 1, 1, 1},
              {4, 4, 0, 0, 1, 1, 1, 1}, {52, 36, 1, 1, 1, 1, 1, 1}, {4, 36, 0, 1, 1, 1, 1, 1}};
    g_scenes = {
        {"kernel chain: offsets, uniforms, mix, select, gather", [](FrameBuilder& f, int frame) {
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
             return f.Kernel("warp", {vignette}, {37, 29, Format::RGBA16F}, [](KernelContext& k) {
                 Expr p = k.Pixel();
                 return k.SampleUV(0, Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f) * 0.9f + 0.05f);
             });
         }, 2e-3f, 0.0f},
        {"raster rgba8 alpha + nearest/linear texture", [](FrameBuilder& f, int) {
             Image t = f.Upload("tex", {16, 16, Format::RGBA8}, g_texPx);
             return f.Raster("tris", {64, 48, Format::RGBA8}, g_tris, t, Blend::Alpha, {0.1f, 0.1f, 0.2f, 1.0f}, Sampler{Filter::Nearest, Filter::Linear});
         }, 4.0f / 255.0f, 0.03f},
        {"raster rgba16f additive", [](FrameBuilder& f, int) { return f.Raster("tris", {64, 48, Format::RGBA16F}, g_tris, {}, Blend::Additive, {0, 0, 0, 1}); },
         2e-3f, 0.03f},
        {"raster rgba8 multiply", [](FrameBuilder& f, int) { return f.Raster("tris", {64, 48, Format::RGBA8}, g_tris, {}, Blend::Multiply, {0.9f, 0.8f, 0.7f, 1}); },
         4.0f / 255.0f, 0.03f},
        {"raster rgba32f alpha (float32 blending or 16f fallback)", [](FrameBuilder& f, int) {
             return f.Raster("tris", {64, 48, Format::RGBA32F}, g_tris, {}, Blend::Alpha, {0, 0, 0, 1});
         }, 2e-3f, 0.03f},
        {"3D mesh passes (depth shared by two passes, back faces culled)", [](FrameBuilder& f, int frame) { return MeshScene(f, frame, false); },
         2e-3f, 0.03f},
        {"3D mesh passes, y-flipped vertex program + Cull::Front", [](FrameBuilder& f, int frame) { return MeshScene(f, frame, true); }, 2e-3f, 0.03f},
        {"texture, versioned (sprite + kernel read it in place)", [](FrameBuilder& f, int frame) {
             Image t = f.Texture("atlas", {16, 16, Format::RGBA8}, g_art, frame >= 2 ? 1 : 0);
             Image sprite = f.Raster("sprite", {64, 48, Format::RGBA16F}, g_quad, t, Blend::Opaque, {0, 0, 0, 1});
             return f.Kernel("sum", {sprite, t}, {64, 48, Format::RGBA16F}, [](KernelContext& k) { return k.Sample(0) + k.Sample(1) * 0.5f; });
         }, 2e-3f, 0.03f},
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
             Image ground = f.Raster("ground", {64, 48, Format::RGBA16F}, {}, 0, {}, [](KernelContext&) { return Expr(0.0f); }, Blend::Opaque, {}, {0, 0, 0.5f, 1});
             Image withDisc = f.Raster("disc", {64, 48, Format::RGBA16F}, q, 1, {}, disc, Blend::Alpha, ground);
             return f.Raster("angle", {64, 48, Format::RGBA16F}, half, 1, {}, [](KernelContext& k) {
                 Expr p = k.Varying(0);
                 return Combine(Atan2(p.y(), p.x()).x() * (0.5f / 3.14159265f) + 0.5f, k.Pixel().y() / k.Pixel().w(), 0.0f, 0.3f);
             }, Blend::Alpha, withDisc);
         }, 2e-3f, 0.03f},
        {"raster program: nearest + bilinear textures, additive", [](FrameBuilder& f, int) {
             Image t = f.Upload("tex", {16, 16, Format::RGBA8}, g_texPx);
             Image t2 = f.Upload("tex2", {8, 8, Format::RGBA32F}, Pattern(8, 8));
             const Image textures[] = {t, t2};
             const std::vector<float> q = QuadVerts(4, 4, 52, 36, {{0, 0, 0, 0}, {1, 0, 0, 0}, {1, 1, 0, 0}, {0, 1, 0, 0}});
             return f.Raster("sprite", {64, 48, Format::RGBA16F}, q, 1, textures, [](KernelContext& k) {
                 Expr uv = k.Varying(0);
                 return k.SampleNearest(0, uv) * 0.5f + k.SampleUV(1, uv) * k.Uniform(0.5f);
             }, Blend::Additive, {}, {0.1f, 0, 0, 1});
         }, 2e-3f, 0.03f},
        {"integer ops (hash, shifts >= 32, select of bits, conversions; exact)", [](FrameBuilder& f, int frame) {
             Image h = f.Kernel("hash", {}, {64, 48, Format::RGBA32F}, [frame](KernelContext& k) {
                 const Expr p = k.Pixel();
                 const Expr xi = ToInt(p.x()), yi = ToInt(p.y());
                 const Expr v = IMul(IXor(IAdd(xi, Bits(std::uint32_t(frame))), IShl(yi, Bits(16))), Bits(0x9e3779b9u));
                 const Expr s = ISub(IXor(v, IShr(v, Bits(47))), IAnd(v, IOr(yi, Bits(0xff00u))));
                 return Combine(Select(Less(p.x(), 32.0f), s, v), ToFloat(ISub(Bits(0), xi)), ToInt(p.x() * -3.7f), v);
             });
             return f.Kernel("unpack", {h}, {64, 48, Format::RGBA32F}, [](KernelContext& k) { // bits -> exact floats for the comparison
                 const Expr v = k.Sample(0);
                 const Expr u = [&](Expr b) { return ToFloat(IShr(b, Bits(8))) * (1.0f / 16777216.0f); }(IXor(v.x(), Bits(0x5a5a5a5au)));
                 return Combine(u, v.y(), ToFloat(IAdd(v.z(), Bits(1))), ToFloat(IAnd(v.w(), Bits(0xffffu))));
             });
         }, 0.0f, 0.0f},
        {"loops: 15-tap blur into a kernel, nested loops in a raster program", [](FrameBuilder& f, int frame) {
             Image in = f.Upload("source", {64, 48, Format::RGBA32F}, Pattern(64, 48));
             Image blur = f.Kernel("blur", {in}, {64, 48, Format::RGBA32F}, [](KernelContext& k) {
                 const Expr p = k.Pixel();
                 return k.Loop(15, 0.0f, [&](Expr i, Expr acc) { return acc + k.Texel(0, Combine(p.x() + i - 7.0f, p.y(), 0.0f, 0.0f)) * (1.0f / 15.0f); });
             });
             const std::vector<float> q = QuadVerts(8, 6, 56, 42, {{0, 0, 0, 0}, {1, 0, 0, 0}, {1, 1, 0, 0}, {0, 1, 0, 0}});
             return f.Raster("rings", {64, 48, Format::RGBA32F}, q, 1, {}, [frame](KernelContext& k) {
                 const Expr uv = k.Varying(0);
                 return k.Loop(3, Combine(0.0f, 0.0f, 0.0f, 0.5f), [&](Expr i, Expr acc) {
                     return k.Loop(4, acc, [&](Expr j, Expr a2) { return a2 + Combine(Sin(uv.x() * (i + 1.0f) + j), Cos(uv.y() * (j + 1.0f)), float(frame) * 0.01f, 0.0f) * 0.05f; });
                 });
             }, Blend::Alpha, blur);
         }, 2e-4f, 0.03f},
        {"storage + compute: agents kept on the GPU, atomics (histogram, CAS, append), bounds; exact", [](FrameBuilder& f, int) {
             static std::vector<std::uint32_t> init = [] {
                 std::vector<std::uint32_t> v(64 * 48 * 4);
                 for (std::uint32_t i = 0; i < 64 * 48; ++i) {
                     const float a[4] = {float(i % 64), float(i / 64), float(int(i % 7) - 3) * 0.5f, float(int(i % 5) - 2) * 0.25f};
                     for (int k = 0; k < 4; ++k) { v[i * 4 + k] = std::bit_cast<std::uint32_t>(a[k]); }
                 }
                 return v;
             }();
             const StorageBuffer bufs[] = {f.Storage("web_agents", 64 * 48 * 4, init, 1), f.Storage("web_bins", 16), f.Storage("web_misc", 4)};
             f.Compute("move", 64, 48, {}, bufs, [](KernelContext& k) {
                 const Expr t = k.ThreadIndex(), at = IMul(t, Bits(4));
                 const Expr a = k.Load(0, at);
                 k.Store(0, at, Combine(a.x() + a.z(), a.y() + a.w(), a.z(), a.w()));
                 k.Atomic(AtomicOp::Add, 1, IAnd(t, Bits(15)), Bits(1));
                 k.Atomic(AtomicOp::Max, 2, Bits(0), t);
                 k.Atomic(AtomicOp::CompareExchange, 2, Bits(1), IAdd(t, Bits(1)), Bits(0));
                 return k.StoreWord(2, Bits(99999), t); // out of range: dropped
             });
             const StorageBuffer read[] = {bufs[0], bufs[1], bufs[2]};
             return f.Kernel("dump", {}, read, {64, 48, Format::RGBA32F}, [](KernelContext& k) {
                 const Expr t = k.ThreadIndex();
                 const Expr a = k.Load(0, IMul(t, Bits(4)));
                 const Expr bin = k.LoadWord(1, IAnd(t, Bits(15)));
                 const Expr cas = k.LoadWord(2, Bits(1));
                 return Combine(a.x(), a.y(), ToFloat(bin), ToFloat(IAdd(k.LoadWord(2, Bits(0)), Select(Less(ToFloat(cas), 0.5f), Bits(0), Bits(1000000)))));
             });
         }, 0.0f, 0.0f},
        {"crt (persistence history, gathers, masks)", [](FrameBuilder& f, int frame) {
             Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
             CrtSettings cs;
             cs.mask = CrtMask::SlotMask;
             return Crt(f, s, {120, 90, Format::RGBA16F}, cs, float(frame) * 0.1f);
         }, 4e-3f, 0.005f},
        {"beam simulator (3 histories)", [](FrameBuilder& f, int frame) {
             Image s = f.Upload("sig", {40, 30, Format::RGBA16F}, Pattern(40, 30));
             return CrtBeamSimulator(f, s, {}, std::uint64_t(frame + 5));
         }, 4e-3f, 0.005f},
    };
    g_sw = std::make_unique<Renderer>(nullptr, CompileOptions{.debug = 0}, Backend::Software);
    g_gpu = std::make_unique<Renderer>(nullptr, CompileOptions{.debug = 0}, Backend::WebGpu);
    std::printf("webgpu tests: %s vs %s%s%s\n", g_sw->BackendName().c_str(), g_gpu->BackendName().c_str(),
                g_gpu->BackendError().empty() ? "" : " - unavailable: ", g_gpu->BackendError().c_str());
}

/// One frame of the current scene on both backends; the WebGPU result is compared when it arrives.
void RunFrame() {
    const Scene& sc = g_scenes[g_scene];
    if (g_frame == 0) {
        g_sw = std::make_unique<Renderer>(nullptr, CompileOptions{.debug = 0}, Backend::Software); // fresh histories per scene
        g_gpu = std::make_unique<Renderer>(nullptr, CompileOptions{.debug = 0}, Backend::WebGpu);
        g_compare.clear();
    }
    auto& cmp = *g_compare.emplace_back(std::make_unique<Compare>());
    {
        FrameBuilder& f = g_sw->BeginFrame();
        f.ReadbackLater(sc.record(f, g_frame), [&cmp](ImageData&& d) { cmp.reference = std::move(d.rgba); });
        g_sw->EndFrame();
    }
    FrameBuilder& f = g_gpu->BeginFrame();
    const float tolerance = sc.tolerance;
    f.ReadbackLater(sc.record(f, g_frame), [&cmp, tolerance](ImageData&& d) {
        const auto& a = cmp.reference;
        const auto& b = d.rgba;
        if (a.size() != b.size()) { std::printf("  size mismatch %zu vs %zu\n", a.size(), b.size()); cmp.over += 1u << 30; }
        for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
            const double diff = std::fabs(a[i] - b[i]) / std::max(1.0f, std::fabs(a[i]));
            cmp.worst = std::max(cmp.worst, diff), cmp.over += diff > tolerance, ++cmp.total, cmp.sum += a[i];
        }
        ++cmp.arrived;
    });
    g_gpu->EndFrame();
}

bool SceneDone() {
    for (const auto& c : g_compare) {
        if (!c->arrived) { return false; }
    }
    return true;
}

void Report() {
    const Scene& sc = g_scenes[g_scene];
    double worst = 0, sum = 0;
    std::size_t over = 0, total = 0;
    for (const auto& c : g_compare) { worst = std::max(worst, c->worst), sum += c->sum, over += c->over, total += c->total; }
    const double mean = sum / double(std::max<std::size_t>(total, 1));
    std::printf("  %-56s mean %.3f, max diff %.2g, %zu of %zu values above %.2g\n", sc.name, mean, worst, over, total, double(sc.tolerance));
    if (double(over) > double(total) * double(sc.outliers)) { Fail(sc.name); }
    if (mean < 0.05) { Fail("blank image"); }
}

} // namespace

extern "C" __attribute__((export_name("gfx_web_test_step"))) int gfx_web_test_step() {
    static int state = 0;
    if (state == 0) {
        Setup();
        if (g_gpu->BackendName() != "webgpu") { std::printf("no WebGPU adapter: skipped\n"); return -2; } // (the page reports SKIPPED)
        state = 1;
    }
    if (state == 1) {
        if (g_frame < g_scenes[g_scene].frames) {
            RunFrame();
            ++g_frame;
            return 1;
        }
        // all frames recorded: keep the GPU renderer ticking (empty frames deliver finished readbacks)
        if (!SceneDone()) {
            g_gpu->BeginFrame();
            g_gpu->EndFrame();
            if (++g_waits > 600) { Fail("readbacks never arrived"); return -1; }
            return 1;
        }
        Report();
        g_frame = 0, g_waits = 0;
        if (++g_scene < g_scenes.size()) { return 1; }
        g_gpu.reset(), g_sw.reset();
        state = 2;
        g_window = std::make_unique<Renderer>(nullptr, CompileOptions{.debug = 0}, Backend::WebGpu);
        if (!g_window->AttachWindow(NativeWindow{NativeWindow::System::Web})) { std::printf("no canvas: %s\n", g_window->WindowError().c_str()); }
        return 1;
    }
    if (state == 2) { // the CRT live in the canvas for a second (the page screenshots it)
        std::vector<float> sig = Pattern(80, 60);
        FrameBuilder& f = g_window->BeginFrame();
        Image s = f.Upload("sig", {80, 60, Format::RGBA16F}, sig);
        f.Present(Crt(f, s, {320, 240, Format::RGBA16F}, CrtSettings{}, float(g_windowFrames) / 30.0f));
        g_window->EndFrame();
        if (++g_windowFrames < 60) { return 1; }
        const int errors = WebGpuErrors();
        std::printf("webgpu errors: %d\n", errors);
        if (errors) { Fail("WebGPU validation errors"); }
        std::printf(g_failures ? "WEBGPU TESTS FAILED\n" : "WEBGPU TESTS PASSED\n");
        state = 3;
        return g_failures ? -1 : 0;
    }
    return g_failures ? -1 : 0;
}
