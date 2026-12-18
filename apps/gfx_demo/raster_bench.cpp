// Rasteriser and interpreter benchmark for the gfx software backend (public API only, so the same file builds
// against older versions of the library for before/after numbers).
//   raster_bench [frames]
// Scenes (960x720 RGBA8): 20,000 alpha-blended 8x8 sprites (axis-aligned quads), 4,000 rotated textured
// triangles, one full-screen kernel of ~40 ops with scalar maths, cos and exp, and a 1920x1080 raster program shaped like
// Turbo Racers' track material (bilinear field texture, atan2, sin, fwidth bands, ~100 ops).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "macro/core/JobSystem.hpp"
#include "macro/gfx/Frame.hpp"

using namespace macro;
using namespace macro::gfx;

namespace {
constexpr ImageDesc kScreen{960, 720, Format::RGBA8};
constexpr ImageDesc kAtlas{64, 64, Format::RGBA8};

std::uint32_t g_seed = 12345;
float Rand() { g_seed = g_seed * 1664525u + 1013904223u; return float(g_seed >> 8) / float(1u << 24); }

std::vector<float> AtlasPixels() {
    std::vector<float> px(std::size_t(kAtlas.width) * kAtlas.height * 4);
    for (std::uint32_t y = 0; y < kAtlas.height; ++y) {
        for (std::uint32_t x = 0; x < kAtlas.width; ++x) {
            float* p = &px[(std::size_t(y) * kAtlas.width + x) * 4];
            const bool on = ((x / 4) + (y / 4)) % 2 == 0;
            p[0] = on ? 1.0f : 0.2f, p[1] = float(x) / 63.0f, p[2] = float(y) / 63.0f, p[3] = on ? 1.0f : 0.5f;
        }
    }
    return px;
}

void Quad(std::vector<Vertex>& v, float x, float y, float w, float h, float u0, float v0, float u1, float v1, float r, float g, float b, float a) {
    const Vertex q[4] = {{x, y, u0, v0, r, g, b, a}, {x + w, y, u1, v0, r, g, b, a}, {x + w, y + h, u1, v1, r, g, b, a}, {x, y + h, u0, v1, r, g, b, a}};
    for (int i : {0, 1, 2, 0, 2, 3}) { v.push_back(q[i]); }
}

double Time(Renderer& r, int frames, auto&& record) {
    for (int i = 0; i < 2; ++i) { record(r.BeginFrame(), i); r.EndFrame(); } // warm-up (compile, allocate)
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
        record(r.BeginFrame(), i);
        r.Options().skipUnchanged = false;
        r.EndFrame();
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
}

double Checksum(const ImageData& img) {
    double s = 0;
    for (std::size_t i = 0; i < img.rgba.size(); ++i) { s += img.rgba[i] * double(1 + i % 7); }
    return s;
}
} // namespace

int main(int argc, char** argv) {
    const int frames = argc > 1 ? std::max(1, std::atoi(argv[1])) : 20;
    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(-1);
    const std::vector<float> atlas = AtlasPixels();

    std::vector<Vertex> sprites, tris;
    for (int i = 0; i < 20000; ++i) {
        const float x = Rand() * 950.0f, y = Rand() * 710.0f, u = float(int(Rand() * 8)) / 8.0f, v = float(int(Rand() * 8)) / 8.0f;
        Quad(sprites, x, y, 8, 8, u, v, u + 0.125f, v + 0.125f, 1, 1, 1, 0.8f);
    }
    for (int i = 0; i < 4000; ++i) {
        const float cx = Rand() * 960.0f, cy = Rand() * 720.0f, s = 6.0f + Rand() * 30.0f, a = Rand() * 6.283f;
        for (int k = 0; k < 3; ++k) {
            const float ang = a + float(k) * 2.094f;
            tris.push_back({cx + std::cos(ang) * s, cy + std::sin(ang) * s, 0.5f + 0.5f * std::cos(ang), 0.5f + 0.5f * std::sin(ang), Rand(), Rand(), Rand(), 1.0f});
        }
    }

    CompileOptions opt{.debug = 0};
    opt.skipUnchanged = false;
    Renderer r(jobs.get(), opt);
    const double spriteMs = Time(r, frames, [&](FrameBuilder& f, int) {
        Image tex = f.Upload("atlas", kAtlas, atlas);
        f.Present(f.Raster("sprites", kScreen, sprites, {tex}, Blend::Alpha, {0, 0, 0, 1}));
    });
    const double spriteSum = Checksum(r.Presented());
    const double triMs = Time(r, frames, [&](FrameBuilder& f, int) {
        Image tex = f.Upload("atlas", kAtlas, atlas);
        f.Present(f.Raster("triangles", kScreen, tris, {tex}, Blend::Additive, {0, 0, 0, 1}));
    });
    const double triSum = Checksum(r.Presented());
    const double kernelMs = Time(r, frames, [&](FrameBuilder& f, int frame) {
        f.Present(f.Kernel("maths", {}, kScreen, [frame](KernelContext& k) {
            Expr p = k.Pixel();
            Expr uv = Combine(p.x() / p.z(), p.y() / p.w(), 0.0f, 0.0f);
            Expr c = uv * 2.0f - 1.0f;
            Expr r2 = Dot3(c * k.Const(1, 1, 0, 0), c * k.Const(1, 1, 0, 0));
            Expr scan = 0.5f + 0.5f * Cos(uv.y() * 1500.0f + k.Uniform(float(frame) * 0.1f));
            Expr glow = Exp(-r2 * 3.0f);
            Expr col = Fract(p.x() * (1.0f / 3.0f)) * 3.0f;
            Expr mask = Combine(Less(col, 1.0f), Less(col, 2.0f) * (1.0f - Less(col, 1.0f)), 1.0f - Less(col, 2.0f), 0.0f) * 0.6f + 0.55f;
            Expr v = Saturate(1.0f - r2 * 0.35f);
            return Combine(Pow(glow * scan, 0.8f) * v, scan * v, glow, 1.0f) * mask;
        }));
    });
    const double kernelSum = Checksum(r.Presented());
    constexpr ImageDesc kHd{1920, 1080, Format::RGBA8};
    const float quad[] = {0, 0, -1, -1, 0, 0, 1920, 0, 1, -1, 0, 0, 1920, 1080, 1, 1, 0, 0,
                          0, 0, -1, -1, 0, 0, 1920, 1080, 1, 1, 0, 0, 0, 1080, -1, 1, 0, 0};
    const double materialMs = Time(r, frames, [&](FrameBuilder& f, int frame) {
        Image tex = f.Upload("field", kAtlas, atlas);
        const Image texs[] = {tex};
        f.Present(f.Raster("material", kHd, quad, 1, texs, [frame](KernelContext& k) {
            auto Band = [](Expr d, Expr edge) { return Saturate(0.5f - (d - edge) / Max(Fwidth(d), Expr(1e-4f))); };
            auto Mod2 = [](Expr x) { return x - Floor(x * 0.5f) * 2.0f; };
            Expr local = k.Varying(0);
            Expr world = local * 300.0f + k.Uniform(float(frame));
            Expr fld = k.SampleUV(0, local * 0.5f + 0.5f);
            Expr ad = fld.x() * 20.0f;
            Expr lap = Atan2(fld.z() - 0.5f, fld.y() - 0.5f) * (1.0f / 6.2831853f);
            lap = lap + Select(-lap, Expr(1.0f), Expr(0.0f));
            Expr metres = lap * 4000.0f;
            Expr mow = 1.0f - Less(Fract((world.x() + world.y()) * (1.0f / 16.0f)), Expr(0.5f));
            Expr grass = Mix(k.Const(0.1f, 0.4f, 0.1f, 1), k.Const(0.12f, 0.45f, 0.12f, 1), mow);
            Expr grain = Floor(Combine(world.x(), world.y(), 0.0f, 0.0f) * 2.0f);
            // an integer hash of the cell (fract(sin(x) * 43758.5453) is not a hash: it bands, and differs between GPUs)
            Expr cell = IMul(IXor(ToInt(grain.x()), IMul(ToInt(grain.y()), Bits(0x27d4eb2du))), Bits(0x9e3779b9u));
            cell = IMul(IXor(cell, IShr(cell, Bits(15))), Bits(0x85ebca6bu));
            Expr hash = ToFloat(IShr(IXor(cell, IShr(cell, Bits(13))), Bits(8))) * (1.0f / 16777216.0f);
            Expr asphalt = k.Const(0.23f, 0.23f, 0.25f, 1) * (0.96f + 0.08f * hash);
            Expr kerb = Mix(k.Const(0.8f, 0.2f, 0.2f, 1), k.Const(1, 1, 1, 1), Mod2(Floor(metres * 0.25f)));
            Expr c = grass;
            c = Mix(c, k.Const(0.8f, 0.8f, 0.8f, 1), Band(ad, Expr(9.0f)));
            c = Mix(c, kerb, Band(ad, Expr(6.0f)));
            c = Mix(c, asphalt, Band(ad, Expr(5.4f)));
            Expr guide = Mix(k.Const(0.9f, 0.2f, 0.2f, 1), k.Const(0.3f, 0.8f, 0.4f, 1), fld.w());
            c = Mix(c, guide, 0.55f * Band(ad, Expr(0.35f)));
            return Combine(c.x(), c.y(), c.z(), 1.0f);
        }, Blend::Opaque));
    });
    const double materialSum = Checksum(r.Presented());
    std::printf("sprites 20k quads alpha+tex:   %7.2f ms  (checksum %.1f)\n", spriteMs, spriteSum);
    std::printf("triangles 4k rotated add+tex:  %7.2f ms  (checksum %.1f)\n", triMs, triSum);
    std::printf("kernel ~40 ops full screen:    %7.2f ms  (checksum %.1f)\n", kernelMs, kernelSum);
    std::printf("material 1080p raster program: %7.2f ms  (checksum %.1f)\n", materialMs, materialSum);
    std::printf("%u worker threads + main\n", jobs->WorkerCount());
    return 0;
}
