// The 2D renderer on gfx: the same RenderFrame every 2D device receives (instances, meshes, sorted and merged
// draw commands - BatchRenderer2D), drawn with gfx ops instead of OpenGL calls. Each draw command becomes one
// Raster with a fragment program written in ops, layered onto the previous one (in place: the frame compiler
// keeps one image); the built-in shapes (circle, ring, capsule, sprites) are such a program, and so are the
// game's materials (Material.hpp). gfx then runs it on Vulkan, WebGPU or the software backend.
//
// Colour: the 2D API's colours and RGBA8 textures are sRGB; they are converted to linear here, blended in linear
// light in an RGBA16F image, and encoded back to sRGB when presented. (The OpenGL device blends in sRGB space:
// anti-aliased edges and transparent overlaps differ slightly between the two - this one is the correct one.)
//
// Sprites and shapes are expanded to 6 vertices each on the CPU (4 float4 values per vertex: local + uv, world +
// half size, colour, params). The OpenGL device expands instances on the GPU; doing that here needs vertex
// programs in gfx (planned).
#include "macro/core/Log.hpp"
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <map>
#include <utility>
#include <string>
#include <vector>
#include "macro/core/NativeWindow.hpp"
#include "macro/core/SpinLock.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/effects/Video.hpp"
#include "macro/core/render/IRenderDevice.hpp"
#include "GfxScene3D.hpp"
#include "macro/core/Accessibility.hpp"
#include "macro/gfx/lib/Autotune.hpp"
#include "macro/gfx/lib/Nn.hpp"
#include <unordered_map>

namespace macro {

namespace {

using gfx::Expr;
using gfx::Image;
using gfx::ImageDesc;
using gfx::KernelContext;

float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

const std::array<float, 256>& SrgbTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) { t[std::size_t(i)] = SrgbToLinear(float(i) / 255.0f); }
        return t;
    }();
    return table;
}

/// RGBA8 colour (R in the low byte, sRGB) -> linear float4 (alpha stays linear).
std::array<float, 4> Linear(std::uint32_t rgba) {
    const auto& t = SrgbTable();
    return {t[rgba & 255u], t[(rgba >> 8) & 255u], t[(rgba >> 16) & 255u], float(rgba >> 24) / 255.0f};
}

/// A material as recorded when it was created (the game's function is not kept: see Material.hpp).
struct MaterialEntry {
    gfx::KernelGraph graph;
    std::vector<std::array<float, 4>> uniforms; ///< values recorded with the graph
    std::uint32_t timeUniform = gfx::kNone;
};

/// Copies a recorded material into this frame's raster program: uniforms re-recorded (Time = now), and
/// bilinear samples of Nearest-filtered textures turned into nearest ones.
Expr Instantiate(KernelContext& k, const MaterialEntry& m, std::array<bool, 3> linear, float time) {
    const auto& nodes = m.graph.Nodes();
    std::vector<std::uint32_t> map(nodes.size(), gfx::kNone);
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        gfx::Node n = nodes[i];
        auto r = [&](std::uint32_t x) { return x == gfx::kNone ? gfx::kNone : map[x]; };
        n.a = r(n.a), n.b = r(n.b), n.c = r(n.c), n.d = r(n.d), n.base = r(n.base);
        if (n.op == gfx::Op::Uniform) {
            const std::array<float, 4> v = n.uniform == m.timeUniform ? std::array<float, 4>{time, time, time, time} : m.uniforms[n.uniform];
            map[i] = k.Uniform(v).id;
            continue;
        }
        if (n.op == gfx::Op::SampleUV && n.input < 3 && !linear[n.input]) { n.op = gfx::Op::SampleNearest; }
        map[i] = k.Graph().Add(n);
    }
    return Expr(&k.Graph(), map[m.graph.root]);
}

/// A texture's pixels, row 0 = the first row given (top of the picture, like the GL device). RGBA8 textures keep their
/// words (4 bytes per pixel; was 16 as linear floats - 1.9 GB of RAM for RadDoll's textures) and give them to gfx
/// as they are (RGBA8 / SRGBA8 store the same words). R8 makes a float copy for the upload frame only.
struct TextureEntry {
    TextureDesc desc{};
    std::vector<std::uint32_t> words; ///< RGBA8 as given: one word per pixel - handed to gfx as it is (no float copy);
                                      ///< freed once the GPU holds it (the GPU keeps the only copy, as with GL)
    bool released = false;            ///< words freed: resident in the renderer
    std::vector<std::uint8_t> bytes;  ///< R8 as given
    std::vector<float> floats;        ///< RGBA16F: data as given (float[4]), kept
    std::uint64_t version = 1;
    // the upload copy (linear RGBA floats)
    mutable std::vector<float> staging;
    mutable std::uint64_t stagedVersion = 0;
    mutable int stagingAge = 0;
    std::span<const float> Linear() const;
};

/// Linear RGBA floats for the frame: kept as given for RGBA16F; made from the bytes when this version is new.
std::span<const float> TextureEntry::Linear() const {
    if (desc.format != PixelFormat::R8) { return floats; } // (RGBA8 goes as packed words: Use)
    if (stagedVersion == version && staging.empty()) { return {}; } // uploaded and released: backends do not read it again
    if (stagedVersion != version) {
        const std::size_t n = std::size_t(std::max(desc.width, 0)) * std::size_t(std::max(desc.height, 0));
        staging.assign(n * 4, 0.0f);
        for (std::size_t i = 0; i < n && i < bytes.size(); ++i) { staging[i * 4] = float(bytes[i]) / 255.0f, staging[i * 4 + 3] = 1.0f; } // (r, 0, 0, 1) like GL
        stagedVersion = version, stagingAge = 0; // age counts from the upload, not from each use
    }
    return staging;
}


/// The built-in shape program (the OpenGL device's kShapeMaterial, in ops): textured quad, or circle / ring /
/// capsule as an anti-aliased distance field. Varyings: 0 = local.xy uv.zw, 1 = world.xy half.zw, 2 = colour,
/// 3 = params (x: ring / outline width, y: corner radius, w: shape 0 quad / 1 circle / 2 capsule / 3 SDF glyph /
/// 4 rounded rectangle).
Expr ShapeProgram(KernelContext& k, bool linear, bool repeat) {
    Expr l = k.Varying(0), w = k.Varying(1), colour = k.Varying(2), params = k.Varying(3);
    Expr uv = Combine(l.z(), l.w(), 0.0f, 0.0f);
    if (repeat) { uv = Fract(uv); }
    Expr texel = linear ? k.SampleUV(0, uv) : k.SampleNearest(0, uv);
    Expr c = texel * colour;
    Expr half = Combine(w.z(), w.w(), 0.0f, 0.0f);
    Expr p = Combine(l.x(), l.y(), 0.0f, 0.0f) * half;
    Expr len = Sqrt(Dot3(p, p));
    Expr circle = len - half.x();
    Expr ringWidth = params.x();
    Expr ring = Abs(circle + ringWidth * 0.5f) - ringWidth * 0.5f;
    Expr r = half.y();
    Expr q = Combine(Max(Abs(p.x()) - (half.x() - r), Expr(0.0f)), p.y(), 0.0f, 0.0f);
    Expr capsule = Sqrt(Dot3(q, q)) - r;
    // rounded rectangle (shape 4): radius params.y, outline params.x (> 0 = border only)
    Expr radius = params.y();
    Expr qr = Combine(Abs(p.x()) - (half.x() - radius), Abs(p.y()) - (half.y() - radius), 0.0f, 0.0f);
    Expr outside = Max(qr, Expr(0.0f));
    Expr box = Sqrt(Dot3(outside, outside)) + Min(Max(qr.x(), qr.y()), Expr(0.0f)) - radius;
    Expr rounded = Select(ringWidth, Abs(box + ringWidth * 0.5f) - ringWidth * 0.5f, box);
    Expr shape = params.w();
    Expr d = Select(shape - 3.5f, rounded, Select(shape - 1.5f, capsule, Select(ringWidth, ring, circle)));
    Expr coverage = Saturate(0.5f - d / Max(Fwidth(d), Expr(1e-6f)));
    Expr alpha = c.w() * Select(shape - 0.5f, coverage, Expr(1.0f));
    // MTSDF glyph (shape 3): the median of the texel's rgb is the distance, 0.5 = the outline; the colour is the tint alone.
    Expr sdf = Max(Min(texel.x(), texel.y()), Min(Max(texel.x(), texel.y()), texel.z()));
    // alpha per screen pixel from the uv derivative (params.x = alpha per uv): stable for stems thinner than a pixel
    Expr sdfWidth = Select(params.x(), params.x() * (Fwidth(uv.x()) + Fwidth(uv.y())) * 0.5f, Fwidth(sdf));
    Expr glyph = colour.w() * Saturate((sdf - 0.5f) / Max(sdfWidth, Expr(1e-6f)) + 0.5f);
    Expr isGlyph = Select(shape - 3.5f, Expr(-1.0f), shape - 2.5f);
    return Combine(Select(isGlyph, colour.x(), c.x()).x(), Select(isGlyph, colour.y(), c.y()).x(), Select(isGlyph, colour.z(), c.z()).x(),
                   Select(isGlyph, glyph, alpha).x());
}

/// 2D radiance cascades (Radiance2DJob). Cascade n keeps a probe every s = 2^(n+1) field texels with s x s rays,
/// stored as s x s blocks (ray d at (d % s, d / s) in its probe's block), so every cascade is one paddedW x paddedH
/// image. Ray d of cascade n covers [r (4^n - 1) / 3, r (4^n + ... )) - a quarter of the next cascade's reach each -
/// sphere-traced through the field; where it hits nothing, it carries on into the four matching rays of the next
/// cascade's four nearest probes (bilinear). Computed from the top cascade down; cascade 0's four rays averaged
/// are the irradiance at every second texel.
Image RadianceCascades2D(gfx::FrameBuilder& f, Image field, Image emission, const Radiance2DJob& job) {
    const float W = float(job.width), H = float(job.height);
    const int PW = job.paddedWidth, PH = job.paddedHeight, N = std::clamp(job.cascades, 1, 8);
    const float range = job.range;
    const ImageDesc desc{std::uint32_t(PW), std::uint32_t(PH), gfx::Format::RGBA16F};
    Image upper{};
    for (int n = N - 1; n >= 0; --n) {
        const float s = float(1 << (n + 1)), rays = s * s;
        const float start = (std::pow(4.0f, float(n)) - 1.0f) / 3.0f, length = std::pow(4.0f, float(n));
        const bool top = n == N - 1;
        std::vector<Image> inputs = {field, emission};
        if (!top) { inputs.push_back(upper); }
        upper = f.Kernel("2D radiance cascade " + std::to_string(n), inputs, desc, [&](KernelContext& k) {
            const Expr px = k.Pixel();
            const Expr x = Floor(px.x()), y = Floor(px.y());
            const Expr probeX = Floor(x / s), probeY = Floor(y / s);
            const Expr d = (y - probeY * s) * s + (x - probeX * s);
            const Expr angle = (d + 0.5f) * (6.2831853f / rays);
            const Expr dx = Cos(angle), dy = Sin(angle);
            const Expr cx = (probeX + 0.5f) * s, cy = (probeY + 0.5f) * s; // the probe, in field texels
            auto distanceAt = [&](Expr qx, Expr qy) { return k.SampleUV(0, Combine(qx / W, qy / H, 0.0f, 0.0f)).x() * range; };
            // march: acc = (t, hit, 0, 0)
            const Expr march = k.LoopWhile(24, Combine(Expr(start), Expr(0.0f), Expr(0.0f), Expr(0.0f)), [&](Expr, Expr acc) {
                const Expr t = acc.x();
                const Expr qx = cx + dx * t, qy = cy + dy * t;
                const Expr dist = distanceAt(qx, qy);
                const Expr inside = Less(qx, Expr(0.0f)) + Less(Expr(W), qx) + Less(qy, Expr(0.0f)) + Less(Expr(H), qy); // (> 0: left the field)
                const Expr hit = Less(dist, Expr(0.5f)) * Less(inside, Expr(0.5f));
                const Expr next = t + Max(dist, Expr(0.5f));
                const Expr keep = (1.0f - hit) * Less(inside, Expr(0.5f)) * Less(next, Expr(start + length));
                return std::pair{Combine(Select(hit - 0.5f, t, next), hit, 0.0f, 0.0f), keep - 0.5f};
            });
            const Expr hit = march.y();
            const Expr hx = cx + dx * march.x(), hy = cy + dy * march.x();
            const Expr light = k.Texel(1, Combine(Clamp(Floor(hx), Expr(0.0f), Expr(W - 1.0f)), Clamp(Floor(hy), Expr(0.0f), Expr(H - 1.0f)), 0.0f, 0.0f));
            Expr radiance = Combine(light.x() * hit, light.y() * hit, light.z() * hit, 1.0f - hit); // (a: what gets through)
            if (!top) { // carry on into the next cascade: its four rays under this one, at its four nearest probes
                const float s2 = s * 2.0f;
                const Expr gx = cx / s2 - 0.5f, gy = cy / s2 - 0.5f;
                const Expr qx0 = Floor(gx), qy0 = Floor(gy), fx = gx - qx0, fy = gy - qy0;
                const float probesX = float(PW) / s2 - 1.0f, probesY = float(PH) / s2 - 1.0f;
                Expr above = Expr(0.0f);
                for (int j = 0; j < 4; ++j) {
                    const Expr qx = Clamp(qx0 + float(j & 1), Expr(0.0f), Expr(probesX)), qy = Clamp(qy0 + float(j >> 1), Expr(0.0f), Expr(probesY));
                    const Expr w = ((j & 1) ? fx : 1.0f - fx) * ((j >> 1) ? fy : 1.0f - fy);
                    Expr sum = Expr(0.0f);
                    for (int c = 0; c < 4; ++c) {
                        const Expr child = d * 4.0f + float(c);
                        const Expr ly = Floor(child / s2), lx = child - ly * s2;
                        sum = sum + k.Texel(2, Combine(qx * s2 + lx, qy * s2 + ly, 0.0f, 0.0f));
                    }
                    above = above + sum * (w * 0.25f);
                }
                radiance = Combine(radiance.x() + radiance.w() * above.x(), radiance.y() + radiance.w() * above.y(), radiance.z() + radiance.w() * above.z(), radiance.w() * above.w());
            }
            return radiance;
        });
    }
    // irradiance per cascade-0 probe: the mean of its four rays; alpha 0 for probes inside a surface (they see only
    // its inside: the draws skip them and take their neighbours, so walls catch light and cast no dark halo)
    const ImageDesc out{std::uint32_t(PW / 2), std::uint32_t(PH / 2), gfx::Format::RGBA16F};
    const Image cascade0 = upper;
    return f.Kernel("2D radiance cascades: irradiance", {cascade0, field}, out, [&](KernelContext& k) {
        const Expr px = k.Pixel();
        const Expr bx = Floor(px.x()) * 2.0f, by = Floor(px.y()) * 2.0f;
        Expr sum = Expr(0.0f);
        for (int j = 0; j < 4; ++j) { sum = sum + k.Texel(0, Combine(bx + float(j & 1), by + float(j >> 1), 0.0f, 0.0f)); }
        const Expr centre = k.SampleUV(1, Combine((bx + 1.0f) / W, (by + 1.0f) / H, 0.0f, 0.0f)).x() * range;
        return Combine(sum.x() * 0.25f, sum.y() * 0.25f, sum.z() * 0.25f, Less(Expr(0.5f), centre));
    });
}

class GfxRenderDevice final : public IRenderDevice {
public:
    explicit GfxRenderDevice(GraphicsApi api) : m_api(api) {}

    bool CanCapture() const override { return true; }

    void SetJobSystem(IJobSystem* jobs) override { m_jobs = jobs; }
    void SetFiles(VirtualFileSystem* files) override { m_files = files; }

    bool Initialize(IGraphicsContext& context) override {
        m_context = &context;
        const gfx::Backend backend = m_api == GraphicsApi::WebGPU     ? gfx::Backend::WebGpu
                                   : m_api == GraphicsApi::Software ? gfx::Backend::Software
                                   : m_api == GraphicsApi::Metal    ? gfx::Backend::Metal
                                                                    : gfx::Backend::Vulkan;
        m_renderer = std::make_unique<gfx::Renderer>(backend == gfx::Backend::Software ? m_jobs : nullptr, gfx::CompileOptions{}, backend);
        if (!m_renderer->Capabilities().cpu) { // NeDO's layer kind: measured on this GPU (lib::Autotune, ~30 short frames)
            static const std::vector<std::uint32_t> weights(96 * 96 + 96, std::bit_cast<std::uint32_t>(0.01f)), rows(576 * 96, std::bit_cast<std::uint32_t>(0.5f));
            const auto layers = [](int kind) {
                return gfx::lib::Candidate([kind](gfx::FrameBuilder& f) {
                    const gfx::StorageBuffer b[] = {f.Storage("tune w", std::uint32_t(weights.size()), weights, 1), f.Storage("tune in", std::uint32_t(rows.size()), rows, 1),
                                                    f.Storage("tune out", std::uint32_t(rows.size()), {}, 1)};
                    const gfx::lib::Linear layer{96, 96, 0, 96 * 96, gfx::lib::Activation::Silu};
                    for (int i = 0; i < 8; ++i) {
                        kind == 2 ? gfx::lib::DenseMatrix(f, "tune", 576, b, 0, 96, 0, 96, layer) : kind == 1 ? gfx::lib::DenseTiled(f, "tune", 576, b, 0, 96, 0, 96, layer)
                                                                                                    : gfx::lib::Dense(f, "tune", 576, b, 0, 96, 0, 96, layer);
                    }
                });
            };
            const gfx::lib::Candidate candidates[] = {layers(0), layers(1), layers(2)};
            std::vector<double> ms;
            const std::size_t kind = gfx::lib::Autotune(*m_renderer, "nedo layers 576x96", candidates, 10, {}, &ms);
            m_scene.SetLayerKind(std::uint8_t(kind));
            if (ms.size() == 3) { // (reported with the GPU summary at start-up)
                char line[160];
                std::snprintf(line, sizeof line, "; NeDO layers (tuned): plain %.3f ms, tiled %.3f ms, matrix %.3f ms -> %s", ms[0], ms[1], ms[2], kind == 2 ? "matrix" : kind == 1 ? "tiled" : "plain");
                m_tuned = line;
            }
        }
        // Driver-compiled pipelines kept between runs: the second start skips the shader compiles (no first-frame stutter).
        if (m_files && m_renderer) { m_renderer->UseProgramCache(*m_files); }
        if (!m_renderer->BackendError().empty()) { SetError("gfx: " + m_renderer->BackendError() + " (drawing with the software backend)"); }
        if (const auto* window = static_cast<const NativeWindow*>(context.NativeSurface())) {
            m_window = *window;
            // --no-vsync: present immediately (may tear); falls back to mailbox / fifo where the driver lacks it.
            const gfx::PresentMode mode = context.VSync() ? gfx::PresentMode::VSync : gfx::PresentMode::Immediate;
            if (!m_renderer->AttachWindow(m_window, mode)) {
                SetError("gfx: cannot present to the window: " + m_renderer->WindowError());
                return false;
            }
            if (const char* hdr = std::getenv("MACRO_HDR"); hdr && *hdr == '1') { // MACRO_HDR=1 [MACRO_HDR_PAPER_WHITE=200] [MACRO_HDR_PEAK=1000]
                const char* white = std::getenv("MACRO_HDR_PAPER_WHITE");
                const char* peak = std::getenv("MACRO_HDR_PEAK");
                m_renderer->RequestHdr(true, white ? float(std::atof(white)) : 200.0f, peak ? float(std::atof(peak)) : 1000.0f);
            }
        }
        return true;
    }
    void Shutdown() override { m_renderer.reset(); }
    SplatsId CreateSplats(const GaussianCloud& cloud) override {
        if (cloud.Count() == 0) { return {}; }
        SplatCloud c;
        c.cloud = cloud;
        c.covariance.resize(cloud.Count());
        for (std::size_t i = 0; i < cloud.Count(); ++i) { // Sigma = R S S R^T (upper triangle: xx xy xz yy yz zz)
            const Mat4 r = Mat4::Rotation(cloud.rotations[i]);
            const Vec3 sc = cloud.scales[i];
            float m[3][3];
            for (int a = 0; a < 3; ++a) {
                for (int b = 0; b < 3; ++b) { m[a][b] = r.m[b][a] * (b == 0 ? sc.x : b == 1 ? sc.y : sc.z); } // row a of R*S
            }
            auto dot = [&](int a, int b) { return m[a][0] * m[b][0] + m[a][1] * m[b][1] + m[a][2] * m[b][2]; };
            c.covariance[i] = {dot(0, 0), dot(0, 1), dot(0, 2), dot(1, 1), dot(1, 2), dot(2, 2)};
        }
        const std::uint32_t id = ++m_nextSplats;
        m_splatClouds.emplace(id, std::move(c));
        return SplatsId{id};
    }
    void DestroySplats(SplatsId id) override { m_splatClouds.erase(id.value); }
    NativeGraphics Native() const override { return m_renderer ? m_renderer->Native() : NativeGraphics{}; }
    bool ExportView(TextureId view, const NativeImageTarget& target) override {
        if (!m_renderer || m_renderer->Native().api != NativeGraphics::Api::Vulkan || !target.image) { return false; }
        m_exports.emplace_back(view, target);
        return true;
    }
    GraphicsApi Api() const override { return m_api; }
    void SetHdrOutput(bool on, float paperWhiteNits, float peakNits) override {
        if (m_renderer) { m_renderer->RequestHdr(on, paperWhiteNits, peakNits); }
    }
    float DisplayHeadroom() const override { return m_renderer ? m_renderer->Display().headroom : 1.0f; }
    std::string GpuSummary() const override { return m_renderer ? m_renderer->Capabilities().Summary() + m_tuned : std::string(); }
    std::string Description() const override {
        return m_renderer ? "gfx / " + m_renderer->BackendName() + (m_window.system == NativeWindow::System::None ? " (offscreen)" : "") : "gfx";
    }

    TextureId CreateTexture(const TextureDesc& desc, const void* pixels) override {
        LockGuard lock(m_mutex);
        const TextureId id{++m_next};
        Store(m_textures[id.value], desc, pixels);
        return id;
    }
    void UpdateTexture(TextureId id, const TextureDesc& desc, const void* pixels) override {
        LockGuard lock(m_mutex);
        auto it = m_textures.find(id.value);
        if (it == m_textures.end()) { return; }
        Store(it->second, desc, pixels);
        ++it->second.version;
    }
    void DestroyTexture(TextureId id) override {
        LockGuard lock(m_mutex); // (no frame is being recorded: Execute holds it)
        m_textures.erase(id.value);
        if (m_renderer) { m_renderer->ReleaseTexture("t" + std::to_string(id.value)); } // its GPU memory
    }
    // 3D (GfxScene3D): meshes are kept on the CPU side; gfx uploads them once per backend.
    bool GpuCulls() const override { return true; }
    bool SupportsRadiance2D() const override { return true; }
    bool SupportsBC7() const override { return m_renderer && m_renderer->Capabilities().textureBC7; }
    bool Supports3D() const override { return true; }
    void SetColorVisionFilter(std::uint8_t vision, float severity, bool simulate) override {
        const access::ColorVision cv = access::ColorVision(std::min<int>(vision, 4));
        m_vision = vision != 0 && severity > 0.0f;
        if (m_vision) { m_visionMatrix = simulate ? access::SimulationMatrix(cv, severity) : access::CorrectionMatrix(cv, severity); }
    }
    bool LinearBlending() const override { return true; }
    MeshId CreateMesh(const MeshData& mesh) override {
        LockGuard lock(m_mutex);
        const MeshId id{++m_next};
        m_scene.CreateMesh(id.value, mesh);
        return id;
    }
    void DestroyMesh(MeshId id) override {
        LockGuard lock(m_mutex);
        m_scene.DestroyMesh(id.value);
        if (m_renderer) { m_renderer->ReleaseMesh(id.value); } // its GPU memory (mesh passes key draws by the mesh id)
    }
    void UpdateMeshVertices(MeshId id, std::span<const Vertex3D> vertices) override {
        LockGuard lock(m_mutex);
        m_scene.UpdateVertices(id.value, vertices);
    }
    ShaderId CreateShader(const ShaderDesc& desc) override {
        LockGuard lock(m_mutex);
        const ShaderId id{++m_next};
        if (desc.program) {
            MaterialEntry& m = m_materials[id.value];
            gfx::KernelContext k(m.graph, m.uniforms);
            MaterialContext context(k);
            Expr root = desc.program(context);
            if (!root.graph) { root = k.Const(root.constant, root.constant, root.constant, root.constant); }
            m.graph.root = root.id;
            m.timeUniform = context.TimeUniform();
        } else {
            SetErrorLocked("gfx: GLSL materials only run on the OpenGL device - write the material in C++ ops (Material.hpp)");
        }
        return id;
    }
    void DestroyShader(ShaderId id) override {
        LockGuard lock(m_mutex);
        m_materials.erase(id.value);
    }

    void Execute(const RenderFrame& frame) override {
        LockGuard lock(m_mutex); // textures and materials stay put while the frame records them
        m_scene.SetDisplayHeadroom(m_renderer->Display().headroom); // (HDR: the tone map keeps highlights up to it)
        const auto W = std::uint32_t(std::max(1.0f, frame.framebufferSize.x)), H = std::uint32_t(std::max(1.0f, frame.framebufferSize.y));
        if (m_window.system != NativeWindow::System::None && (W != m_window.width || H != m_window.height)) {
            m_window.width = W, m_window.height = H;
            m_renderer->ResizeWindow(W, H);
        }
        const ImageDesc target{W, H, gfx::Format::RGBA16F};
        gfx::FrameBuilder& f = m_renderer->BeginFrame();
        // 3D views first: their images stand in for their target textures in the 2D draws below.
        const auto t3d = std::chrono::steady_clock::now();
        m_viewImages.clear();
        for (const View3D& view : frame.views3D) {
            m_viewImages[view.target.value] = m_scene.Record(f, view, [&](TextureId t) {
                if (const auto it = m_viewImages.find(t.value); it != m_viewImages.end()) { return it->second; } // (an earlier view of this frame)
                if (const auto k = m_keptTargets.find(t.value); k != m_keptTargets.end()) { return f.History("3D kept " + std::to_string(t.value), k->second); }
                return Use(f, t, Find(t));
            });
            if (view.keepTarget) { // (kept: sampled by 3D materials in later frames)
                const Image& img = m_viewImages[view.target.value];
                m_keptTargets[view.target.value] = img.desc;
                f.StoreHistory("3D kept " + std::to_string(view.target.value), img);
            }
            if (view.capture) { f.ReadbackLater(m_viewImages[view.target.value], view.capture); } // (View3D::capture: probes, tools)
            if (view.depthTarget.IsValid()) { m_viewImages[view.depthTarget.value] = m_scene.Depth(); } // (stands in for the texture like the colour)
            if (!view.splats.empty()) { m_viewImages[view.target.value] = DrawSplats(f, view, m_viewImages[view.target.value]); }
        }
        for (const auto& [view, target] : m_exports) { // VR: the eyes into the headset's images, in this frame's GPU work
            if (const auto it = m_viewImages.find(view.value); it != m_viewImages.end()) { f.Export(it->second, target); }
        }
        m_exports.clear();
        for (const Radiance2DJob& job : frame.radiance2D) { // 2D GI: the irradiance image stands in for job.output in the draws below
            const TextureEntry* field = Find(job.field);
            const TextureEntry* emission = Find(job.emission);
            if (!field || !emission || job.width <= 0 || job.height <= 0) { continue; }
            m_viewImages[job.output.value] = RadianceCascades2D(f, Use(f, job.field, field), Use(f, job.emission, emission), job);
        }
        const double scene3dMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t3d).count();
        const std::array<float, 4> clear = {SrgbToLinear(frame.clear[0]), SrgbToLinear(frame.clear[1]), SrgbToLinear(frame.clear[2]), frame.clear[3]};
        Image image = f.Raster("clear", target, {}, 0, {}, [](KernelContext&) { return Expr(0.0f); }, gfx::Blend::Opaque, {}, clear);
        m_stats = {};
        // Profiler: where the device's own CPU time goes (vertex expansion, recording the frame description, then the
        // renderer: compile or replay the plan + the backend).
        using Clock = std::chrono::steady_clock;
        auto msSince = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
        double expandMs = 0.0, recordMs = 0.0;
        const auto tStart = Clock::now();
        for (const DrawCommand& cmd : frame.commands) {
            m_vertices.clear();
            // Clip (framebuffer pixels, origin bottom-left = the raster's pixel space here).
            if (cmd.scissor[2] > cmd.scissor[0]) { f.SetScissor(cmd.scissor[0], cmd.scissor[1], cmd.scissor[2], cmd.scissor[3]); }
            else { f.ClearScissor(); }
            const auto tExpand = Clock::now();
            const bool instanced = cmd.kind == DrawCommand::Kind::Instances;
            if (instanced) {
                InstanceRecords(frame, cmd, W, H); // the GPU places the corners (SpriteVertex)
            } else {
                ExpandMesh(frame, cmd, W, H);
            }
            expandMs += msSince(tExpand);
            if (m_vertices.empty()) { continue; }
            const auto tRecord = Clock::now();
            struct AddOnExit { double& total; Clock::time_point t; ~AddOnExit() { total += std::chrono::duration<double, std::milli>(Clock::now() - t).count(); } } addRecord{recordMs, tRecord};
            const TextureEntry* t0 = Find(cmd.texture0);
            const TextureEntry* t1 = Find(cmd.texture1);
            std::vector<Image> textures = {Use(f, cmd.texture0, t0)};
            const gfx::Blend blend = cmd.blend == BlendMode::Opaque ? gfx::Blend::Opaque : cmd.blend == BlendMode::Additive ? gfx::Blend::Additive : cmd.blend == BlendMode::Multiply ? gfx::Blend::Multiply : gfx::Blend::Alpha;
            const bool linear0 = t0 && t0->desc.filter == TextureFilter::Linear, repeat0 = t0 && t0->desc.wrap == TextureWrap::Repeat;
            if (cmd.shader.IsValid()) {
                auto material = m_materials.find(cmd.shader.value);
                if (material == m_materials.end()) { continue; }
                textures.push_back(Use(f, cmd.texture1, t1));
                const TextureEntry* t2 = Find(cmd.texture2);
                textures.push_back(Use(f, cmd.texture2, t2)); // (input 2: white when the draw has none)
                const std::array<bool, 3> linear = {linear0, t1 && t1->desc.filter == TextureFilter::Linear, t2 && t2->desc.filter == TextureFilter::Linear};
                const MaterialEntry& entry = material->second;
                const float time = frame.time;
                const gfx::KernelFn program = [&](KernelContext& k) { return Instantiate(k, entry, linear, time); };
                image = instanced ? f.Raster(StepName("material", m_stats.drawCalls), target, m_vertices, kRecordFloats, SpriteVertex, 4, textures, program, blend, image)
                                  : f.Raster(StepName("material", m_stats.drawCalls), target, m_vertices, 4, textures, program, blend, image);
            } else {
                // Built-in shapes: both programs built once (4 variants) and reused - no graph building per draw.
                const gfx::KernelGraph& program = ShapeGraph(linear0, repeat0);
                image = instanced ? f.Raster(StepName("shapes", m_stats.drawCalls), target, m_vertices, kRecordFloats, SpriteVertexGraph(), 4, textures, program, blend, image)
                                  : f.Raster(StepName("mesh", m_stats.drawCalls), target, m_vertices, 4, textures,
                                             [&](KernelContext& k) { return ShapeProgram(k, linear0, repeat0); }, blend, image);
            }
            ++m_stats.drawCalls;
        }
        f.ClearScissor();
        if (m_vision && image.IsValid()) { // colour-vision filter over the whole frame (3D, 2D and UI), in linear light
            const auto& m = m_visionMatrix;
            const std::array<float, 4> r0{m[0], m[1], m[2], 0}, r1{m[3], m[4], m[5], 0}, r2{m[6], m[7], m[8], 0};
            const Image in[] = {image};
            image = f.Kernel("colour vision", in, image.desc, [&](KernelContext& k) {
                const Expr c = k.Sample(0), a = k.Uniform(r0), b = k.Uniform(r1), d = k.Uniform(r2);
                return Combine(c.x() * a.x() + c.y() * a.y() + c.z() * a.z(), c.x() * b.x() + c.y() * b.y() + c.z() * b.z(),
                               c.x() * d.x() + c.y() * d.y() + c.z() * d.z(), c.w());
            });
        }
        if (frame.capture) { f.ReadbackLater(image, frame.capture); } // screenshot (what the player sees), delivered when the GPU is done
        f.Present(f.EncodeForDisplay(image, m_renderer->Display())); // (SDR: unchanged)
        const auto tEnd = Clock::now();
        const gfx::FrameStats stats = m_renderer->EndFrame();
        m_scene.EndFrame();
        ReleaseStaging();
        const double endMs = msSince(tEnd), totalMs = msSince(tStart);
        m_profile.Add(stats);
        {
            LockGuard lock(m_timingMutex);
            m_timings.clear();
            for (const auto& s : stats.steps) { m_timings.emplace_back(s.name, s.ms); }
            double backendCpu = 0.0;
            for (const auto& s : stats.steps) { if (s.name.rfind("[cpu]", 0) == 0 || s.name.rfind("[wait]", 0) == 0) { backendCpu += s.ms; } }
            m_timings.emplace_back("[cpu] 3D scene: record views (draws, shadows, programs)", scene3dMs);
            m_timings.emplace_back("[cpu] 2D device: expand sprites to vertices", expandMs);
            m_timings.emplace_back("[cpu] 2D device: record frame (programs, textures)", recordMs);
            m_timings.emplace_back(stats.compiled ? "[cpu] gfx: compile the frame (plan cache miss)" : "[cpu] gfx: renderer, not itemised", std::max(0.0, endMs - backendCpu));
            m_timings.emplace_back("[cpu] 2D device: other", std::max(0.0, totalMs - expandMs - recordMs - endMs));
        }
        m_stats.instances = std::uint32_t(frame.instances.size());
        m_stats.vertices = std::uint32_t(frame.meshVertices.size());
    }

    RenderStats LastStats() const override { return m_stats; }
    std::vector<std::pair<std::string, double>> TakeTimings() override {
        LockGuard lock(m_timingMutex);
        return std::exchange(m_timings, {});
    }

    /// Step names carry the draw's index ("material 2"), so the profiler can tell the draws apart. Stable from frame
    /// to frame (the plan cache keys on them too).
    static std::string StepName(const char* kind, std::uint32_t index) { return std::string(kind) + " " + std::to_string(index); }

    /// MACRO_GPU_PROFILE=1: every ~2 s, the average cost per frame of every step (GPU time where the backend measures
    /// it: "[gpu]" / backend names, CPU otherwise), most expensive first. The first piece of the frame-time tool.
    struct Profile {
        bool enabled = [] { const char* e = std::getenv("MACRO_GPU_PROFILE"); return e && *e && *e != '0'; }();
        std::map<std::string, double> ms;
        std::uint32_t frames = 0;
        std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
        void Add(const gfx::FrameStats& stats) {
            if (!enabled) { return; }
            for (const auto& s : stats.steps) { ms[s.name] += s.ms; }
            ++frames;
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
            if (seconds < 2.0 || frames == 0) { return; }
            std::vector<std::pair<double, std::string>> rows;
            for (const auto& [name, total] : ms) { rows.emplace_back(total / frames, name); }
            std::sort(rows.rbegin(), rows.rend());
            LogPrintf(LogLevel::Info, "[profile] %u frames in %.1f s (%.1f fps), ms per frame:\n", frames, seconds, frames / seconds);
            for (std::size_t i = 0; i < rows.size() && i < 24; ++i) { LogPrintf(LogLevel::Info, "  %8.3f  %s\n", rows[i].first, rows[i].second.c_str()); }
            ms.clear(), frames = 0, since = std::chrono::steady_clock::now();
        }
    } m_profile;
    std::string TakeError() override {
        LockGuard lock(m_errorMutex);
        return std::exchange(m_error, {});
    }

private:
    static void Store(TextureEntry& t, const TextureDesc& desc, const void* pixels) {
        t.desc = desc;
        const std::size_t n = std::size_t(std::max(desc.width, 0)) * std::size_t(std::max(desc.height, 0));
        t.words.clear(), t.bytes.clear(), t.floats.clear(), t.staging.clear(), t.stagedVersion = 0, t.released = false;
        if (desc.format == PixelFormat::NV12) { // the planes copied into an RGBA8 carrier; colour made on the GPU (Use)
            if (pixels) { gfx::PackNv12Carrier({static_cast<const std::uint8_t*>(pixels), Nv12Bytes(desc.width, desc.height)}, std::uint32_t(desc.width), std::uint32_t(desc.height), t.words); }
            else { t.words.assign(std::size_t(gfx::Nv12CarrierWidth(std::uint32_t(desc.width))) * gfx::Nv12CarrierHeight(std::uint32_t(desc.height)), 0u); }
        } else if (desc.format == PixelFormat::BC7) { // every level's blocks, as they will be uploaded
            t.words.assign(gfx::CompressedWords(std::uint32_t(std::max(desc.width, 1)), std::uint32_t(std::max(desc.height, 1))), 0u);
            if (pixels) { std::memcpy(t.words.data(), pixels, t.words.size() * 4); }
        } else if (desc.format == PixelFormat::RGBA8) {
            t.words.assign(n, 0u);
            if (pixels) { std::memcpy(t.words.data(), pixels, n * 4); }
        } else if (desc.format == PixelFormat::R8) {
            t.bytes.assign(n, 0);
            if (pixels) { std::memcpy(t.bytes.data(), pixels, n); }
        } else { // RGBA16F: data, given as float[4]
            t.floats.assign(n * 4, 0.0f);
            if (pixels) { std::memcpy(t.floats.data(), pixels, t.floats.size() * sizeof(float)); }
        }
    }

    /// After a frame: upload copies two frames old are dropped (the backends have their own copy by then).
    void ReleaseStaging() {
        for (auto& [id, t] : m_textures) {
            if (!t.staging.empty() && ++t.stagingAge > 2) { std::vector<float>().swap(t.staging); }
            if (!t.words.empty() && m_renderer->TextureResident("t" + std::to_string(id), t.version)) {
                std::vector<std::uint32_t>().swap(t.words), t.released = true; // on the GPU: the CPU copy goes
            }
        }
    }

    const TextureEntry* Find(TextureId id) const {
        auto it = m_textures.find(id.value);
        return it == m_textures.end() ? nullptr : &it->second;
    }

    Image Use(gfx::FrameBuilder& f, TextureId id, const TextureEntry* t) {
        static const float kWhite[4] = {1, 1, 1, 1};
        if (const auto view = m_viewImages.find(id.value); view != m_viewImages.end()) { return view->second; } // rendered this frame
        if (!t || t->desc.width <= 0 || t->desc.height <= 0) { return f.Texture("white", {1, 1, gfx::Format::RGBA8}, kWhite, 0); }
        // 8-bit textures stay 8-bit on the GPU (one heap word per pixel, half of RGBA16F): data (normal /
        // metal-roughness / occlusion maps) as RGBA8, colour as SRGBA8 (decoded to linear when sampled - no banding).
        // Everything here is sampled by programs, which is what SRGBA8 requires.
        if (t->desc.format == PixelFormat::NV12) { // video: the carrier stays packed on the GPU, a kernel makes the colour
            const std::uint32_t w = std::uint32_t(t->desc.width), h = std::uint32_t(t->desc.height);
            const Image carrier = f.Texture("t" + std::to_string(id.value), {gfx::Nv12CarrierWidth(w), gfx::Nv12CarrierHeight(h), gfx::Format::RGBA8},
                                            std::span<const std::uint32_t>(t->words), t->version, gfx::TextureMode::Exact);
            const Image colour = gfx::Nv12ToLinear(f, "t" + std::to_string(id.value) + "rgb", carrier, w, h, {t->desc.videoBt709, t->desc.videoFullRange});
            m_viewImages[id.value] = colour; // (once a frame)
            return colour;
        }
        if (t->desc.format == PixelFormat::BC7) { // native, trilinear from its own mips (devices with SupportsBC7 only)
            const gfx::ImageDesc d{std::uint32_t(t->desc.width), std::uint32_t(t->desc.height), t->desc.srgb ? gfx::Format::BC7SRGB : gfx::Format::BC7};
            return f.Texture("t" + std::to_string(id.value), d, std::span<const std::uint32_t>(t->words), t->version, gfx::TextureMode::Filtered);
        }
        const bool rgba8 = t->desc.format == PixelFormat::RGBA8;
        const gfx::Format format = !rgba8 ? gfx::Format::RGBA16F : t->desc.srgb ? gfx::Format::SRGBA8 : gfx::Format::RGBA8;
        const gfx::ImageDesc d{std::uint32_t(t->desc.width), std::uint32_t(t->desc.height), format};
        // Mipmapped textures (3D materials) as native GPU textures where the backend has them: trilinear from the
        // mipmaps, as GL samples them (gfx::TextureMode::Filtered); the rest read exactly.
        const gfx::TextureMode mode = t->desc.mipmaps ? gfx::TextureMode::Filtered : gfx::TextureMode::Exact;
        if (rgba8) { return f.Texture("t" + std::to_string(id.value), d, std::span<const std::uint32_t>(t->words), t->version, mode); }
        return f.Texture("t" + std::to_string(id.value), d, t->Linear(), t->version);
    }

    /// One vertex: target pixel position, then the 4 varyings.
    void Push(float px, float py, const float* v) {
        m_vertices.push_back(px), m_vertices.push_back(py);
        m_vertices.insert(m_vertices.end(), v, v + 16);
    }

    /// One record per instance, everything already in target pixels / world units, so the vertex program is a few
    /// multiply-adds per corner. 26 floats instead of the 6 x 18 of a CPU-expanded quad:
    ///   0-1 centre (pixels)   2-3 corner x axis (pixels)   4-5 corner y axis (pixels)
    ///   6-7 centre (world)    8-9 x axis (world)          10-11 y axis (world)
    ///  12-15 uv rect          16-17 |half size|            18-21 colour (linear)   22-25 params (.w: shape)
    static constexpr std::uint32_t kRecordFloats = 26;
    void InstanceRecords(const RenderFrame& frame, const DrawCommand& cmd, std::uint32_t W, std::uint32_t H) {
        const Mat3& view = frame.views[cmd.view];
        const Vec2 aspect = frame.aspect[cmd.view];
        const bool builtin = !cmd.shader.IsValid();
        // The view is affine: pixel(p) = origin + p.x * ex + p.y * ey.
        const Vec2 o = view.TransformPoint({0.0f, 0.0f}), cx = view.TransformPoint({1.0f, 0.0f}) - o, cy = view.TransformPoint({0.0f, 1.0f}) - o;
        const float sx = 0.5f * float(W), sy = 0.5f * float(H);
        auto pixelPoint = [&](Vec2 p) { return Vec2{(o.x + p.x * cx.x + p.y * cy.x + 1.0f) * sx, (o.y + p.x * cx.y + p.y * cy.y + 1.0f) * sy}; };
        auto pixelVector = [&](Vec2 v) { return Vec2{(v.x * cx.x + v.y * cy.x) * sx, (v.x * cx.y + v.y * cy.y) * sy}; };
        const std::uint32_t end = std::min<std::uint32_t>(cmd.first + cmd.count, static_cast<std::uint32_t>(frame.instances.size()));
        m_vertices.resize(std::size_t(end > cmd.first ? end - cmd.first : 0) * kRecordFloats);
        float* r = m_vertices.data();
        for (std::uint32_t i = cmd.first; i < end; ++i, r += kRecordFloats) {
            const Instance2D& in = frame.instances[i];
            const float s = std::sin(in.rotation), c = std::cos(in.rotation);
            float shape = in.shape;
            const bool iso = shape >= 7.5f;
            if (iso) { shape -= 8.0f; }
            const float isoX = iso ? aspect.x : 1.0f;
            const Vec2 ax{c * in.halfSize.x * isoX, s * in.halfSize.x}, ay{-s * in.halfSize.y * isoX, c * in.halfSize.y};
            const Vec2 pc = pixelPoint(in.center), pax = pixelVector(ax), pay = pixelVector(ay);
            const auto colour = Linear(in.color);
            const float record[kRecordFloats] = {pc.x, pc.y, pax.x, pax.y, pay.x, pay.y, in.center.x, in.center.y, ax.x, ax.y, ay.x, ay.y,
                                                 in.uv[0], in.uv[1], in.uv[2], in.uv[3], std::fabs(in.halfSize.x), std::fabs(in.halfSize.y),
                                                 colour[0], colour[1], colour[2], colour[3], in.params[0], in.params[1], in.params[2], builtin ? shape : in.params[3]};
            std::copy(record, record + kRecordFloats, r);
        }
    }

    static const gfx::KernelGraph& SpriteVertexGraph() {
        static const gfx::KernelGraph g = gfx::BuildVertexProgram(SpriteVertex, 4);
        return g;
    }
    static const gfx::KernelGraph& ShapeGraph(bool linear, bool repeat) {
        static const std::array<gfx::KernelGraph, 4> graphs = [] {
            std::array<gfx::KernelGraph, 4> g;
            for (int i = 0; i < 4; ++i) { g[static_cast<std::size_t>(i)] = gfx::BuildProgram([i](KernelContext& k) { return ShapeProgram(k, i & 1, i & 2); }, 1); }
            return g;
        }();
        return graphs[static_cast<std::size_t>((linear ? 1 : 0) | (repeat ? 2 : 0))];
    }

    /// The vertex program for InstanceRecords: the corner's pixel and the four varyings ShapeProgram and materials
    /// read (local corner + uv, world position + |half size|, colour, params), as ExpandMesh writes them for meshes.
    static gfx::VertexOutput SpriteVertex(KernelContext& k) {
        Expr corner = k.Corner();
        Expr lx = corner.x(), ly = corner.y();
        auto pair = [&](int i) { return Combine(k.Instance(i), k.Instance(i + 1), 0.0f, 0.0f); };
        Expr pixel = pair(0) + pair(2) * lx + pair(4) * ly;
        Expr world = pair(6) + pair(8) * lx + pair(10) * ly;
        Expr tx = lx * 0.5f + 0.5f, ty = 0.5f - ly * 0.5f; // image rows top-down
        Expr u = k.Instance(12) + (k.Instance(14) - k.Instance(12)) * tx, v = k.Instance(13) + (k.Instance(15) - k.Instance(13)) * ty;
        return {pixel,
                {Combine(lx, ly, u, v), Combine(world.x(), world.y(), k.Instance(16), k.Instance(17)),
                 Combine(k.Instance(18), k.Instance(19), k.Instance(20), k.Instance(21)), Combine(k.Instance(22), k.Instance(23), k.Instance(24), k.Instance(25))}};
    }

    void ExpandMesh(const RenderFrame& frame, const DrawCommand& cmd, std::uint32_t W, std::uint32_t H) {
        const Mat3& view = frame.views[cmd.view];
        for (std::uint32_t k = cmd.first; k < cmd.first + cmd.count && k < frame.meshIndices.size(); ++k) {
            const std::uint32_t index = frame.meshIndices[k];
            if (index >= frame.meshVertices.size()) { continue; }
            const Vertex2D& vx = frame.meshVertices[index];
            const auto colour = Linear(vx.color);
            const Vec2 clip = view.TransformPoint(vx.position);
            float v[16] = {0, 0, vx.uv.x, vx.uv.y, vx.position.x, vx.position.y, 0, 0, colour[0], colour[1], colour[2], colour[3], 0, 0, 0, 0};
            Push((clip.x * 0.5f + 0.5f) * float(W), (clip.y * 0.5f + 0.5f) * float(H), v);
        }
    }

    // ---- Gaussian splats: projected and sorted on the CPU (only those in view), drawn as instanced Gaussians on top
    // of the view (no depth test against meshes yet; captures usually stand alone). Colours: SH bands up to 3.
    struct SplatCloud {
        GaussianCloud cloud;
        std::vector<std::array<float, 6>> covariance;
        std::vector<std::uint32_t> order;
    };
    static constexpr std::uint32_t kSplatFloats = 10; // centre px, major px, minor px, rgba (linear)
    static const gfx::KernelGraph& SplatVertexGraph() {
        static const gfx::KernelGraph g = gfx::BuildVertexProgram([](KernelContext& k) -> gfx::VertexOutput {
            const Expr corner = k.Corner() * 3.0f; // +-3 standard deviations
            auto pair = [&](int i) { return Combine(k.Instance(i), k.Instance(i + 1), 0.0f, 0.0f); };
            const Expr pixel = pair(0) + pair(2) * corner.x() + pair(4) * corner.y();
            return {pixel, {Combine(corner.x(), corner.y(), 0.0f, 0.0f), Combine(k.Instance(6), k.Instance(7), k.Instance(8), k.Instance(9))}};
        }, 2);
        return g;
    }
    static const gfx::KernelGraph& SplatFragmentGraph() {
        static const gfx::KernelGraph g = gfx::BuildProgram([](KernelContext& k) {
            const Expr p = k.Varying(0), c = k.Varying(1);
            const Expr a = Min(Exp((p.x() * p.x() + p.y() * p.y()) * -0.5f) * c.w(), Expr(0.99f));
            return Combine(c.x(), c.y(), c.z(), a);
        }, 2);
        return g;
    }
    static Vec3 SplatColour(const GaussianCloud& c, std::size_t i, Vec3 dir) {
        Vec3 col = c.colors[i];
        if (c.shDegree > 0 && !c.sh.empty()) {
            const float* f = &c.sh[i * c.ShPerSplat()];
            auto sh = [&](int k) { return Vec3{f[k * 3], f[k * 3 + 1], f[k * 3 + 2]}; };
            const float x = dir.x, y = dir.y, z = dir.z, xx = x * x, yy = y * y, zz = z * z;
            col = col - sh(0) * (0.4886025f * y) + sh(1) * (0.4886025f * z) - sh(2) * (0.4886025f * x);
            if (c.shDegree > 1) {
                col = col + sh(3) * (1.0925484f * x * y) - sh(4) * (1.0925484f * y * z) + sh(5) * (0.3153916f * (2 * zz - xx - yy)) -
                      sh(6) * (1.0925484f * x * z) + sh(7) * (0.5462742f * (xx - yy));
            }
            if (c.shDegree > 2) {
                col = col - sh(8) * (0.5900436f * y * (3 * xx - yy)) + sh(9) * (2.8906114f * x * y * z) - sh(10) * (0.4570458f * y * (4 * zz - xx - yy)) +
                      sh(11) * (0.3731763f * z * (2 * zz - 3 * xx - 3 * yy)) - sh(12) * (0.4570458f * x * (4 * zz - xx - yy)) +
                      sh(13) * (1.4453057f * z * (xx - yy)) - sh(14) * (0.5900436f * x * (xx - 3 * yy));
            }
        }
        return {std::max(col.x, 0.0f), std::max(col.y, 0.0f), std::max(col.z, 0.0f)};
    }
    Image DrawSplats(gfx::FrameBuilder& f, const View3D& view, Image image) {
        const float W = float(std::max(view.width, 1)), H = float(std::max(view.height, 1));
        m_splatInstances.clear();
        for (const SplatDraw3D& d : view.splats) {
            const auto it = m_splatClouds.find(d.splats.value);
            if (it == m_splatClouds.end()) { continue; }
            SplatCloud& sc = it->second;
            const GaussianCloud& c = sc.cloud;
            const Mat4 modelView = view.view * d.world, clip = view.projection * modelView;
            SortSplatsBackToFront(c.positions, modelView, view.projection, sc.order); // re-sorted every frame (CPU)
            const Vec3 camera = modelView.Inverse().TransformPoint({0, 0, 0});
            const float fx = view.projection.m[0][0] * W * 0.5f, fy = view.projection.m[1][1] * H * 0.5f;
            for (std::uint32_t i : sc.order) {
                const Vec3 p = c.positions[i];
                const Vec4 h = clip * Vec4{p.x, p.y, p.z, 1.0f};
                const Vec3 v = modelView.TransformPoint(p);
                const float z = -v.z;
                if (h.w <= 0.0f || z <= 1e-4f) { continue; }
                // 2D covariance: J (W Sigma W^T) J^T, W = the model-view rotation part.
                const auto& s6 = sc.covariance[i];
                const float S[3][3] = {{s6[0], s6[1], s6[2]}, {s6[1], s6[3], s6[4]}, {s6[2], s6[4], s6[5]}};
                float T[3][3], V[3][3];
                for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) { T[a][b] = modelView.m[b][a]; } } // rows of the 3x3
                for (int a = 0; a < 3; ++a) {
                    for (int b = 0; b < 3; ++b) {
                        float sum = 0;
                        for (int m = 0; m < 3; ++m) { for (int n = 0; n < 3; ++n) { sum += T[a][m] * S[m][n] * T[b][n]; } }
                        V[a][b] = sum;
                    }
                }
                const float J[2][3] = {{fx / z, 0, fx * v.x / (z * z)}, {0, fy / z, fy * v.y / (z * z)}};
                float C[2][2];
                for (int a = 0; a < 2; ++a) {
                    for (int b = 0; b < 2; ++b) {
                        float sum = 0;
                        for (int m = 0; m < 3; ++m) { for (int n = 0; n < 3; ++n) { sum += J[a][m] * V[m][n] * J[b][n]; } }
                        C[a][b] = sum;
                    }
                }
                const float A = C[0][0] + 0.3f, B = C[0][1], D = C[1][1] + 0.3f;
                const float mid = 0.5f * (A + D), rad = std::sqrt(0.25f * (A - D) * (A - D) + B * B);
                const float l1 = mid + rad, l2 = std::max(mid - rad, 0.1f);
                float ax = std::fabs(B) > 1e-6f ? B : (A >= D ? 1.0f : 0.0f), ay = std::fabs(B) > 1e-6f ? l1 - A : (A >= D ? 0.0f : 1.0f);
                const float len = std::sqrt(ax * ax + ay * ay);
                ax /= len, ay /= len;
                const float s1 = std::min(std::sqrt(l1), 512.0f), s2 = std::min(std::sqrt(l2), 512.0f);
                const float alpha = c.opacities[i] * d.opacity;
                if (alpha < 1.0f / 255.0f) { continue; }
                const Vec3 col = SplatColour(c, i, (p - camera).Normalized());
                // Pixels with row 0 at the top (the view image's orientation); y of the axes flips with it.
                const float cx = (h.x / h.w * 0.5f + 0.5f) * W, cy = (0.5f - h.y / h.w * 0.5f) * H;
                const float rec[kSplatFloats] = {cx, cy, ax * s1, -ay * s1, ay * s2, ax * s2,
                                                 SrgbToLinear(std::min(col.x, 1.0f)), SrgbToLinear(std::min(col.y, 1.0f)), SrgbToLinear(std::min(col.z, 1.0f)), alpha};
                m_splatInstances.insert(m_splatInstances.end(), rec, rec + kSplatFloats);
            }
        }
        if (m_splatInstances.empty()) { return image; }
        return f.Raster("splats", image.desc, m_splatInstances, kSplatFloats, SplatVertexGraph(), 2, {}, SplatFragmentGraph(), gfx::Blend::Alpha, image);
    }
    std::unordered_map<std::uint32_t, SplatCloud> m_splatClouds;
    std::uint32_t m_nextSplats = 0;
    std::vector<float> m_splatInstances;

    void SetError(const std::string& e) {
        LockGuard lock(m_errorMutex);
        m_error += (m_error.empty() ? "" : "\n") + e;
    }
    void SetErrorLocked(const std::string& e) { SetError(e); }

    GraphicsApi m_api;
    IGraphicsContext* m_context = nullptr;
    NativeWindow m_window{};
    std::unique_ptr<gfx::Renderer> m_renderer;
    IJobSystem* m_jobs = nullptr;
    VirtualFileSystem* m_files = nullptr;
    SpinLock m_mutex, m_errorMutex; // (std::mutex is unavailable in the single-threaded Web build)
    std::map<std::uint32_t, TextureEntry> m_textures;
    gfx3d::GfxScene3D m_scene;
    bool m_vision = false;              ///< colour-vision filter on (SetColorVisionFilter)
    access::Matrix3 m_visionMatrix{};
    std::string m_tuned; ///< boot-time tuning results, for the log
    std::unordered_map<std::uint32_t, Image> m_viewImages; ///< this frame's 3D view images, by target texture
    std::unordered_map<std::uint32_t, gfx::ImageDesc> m_keptTargets; ///< View3D::keepTarget images (histories), by target texture
    std::vector<std::pair<TextureId, NativeImageTarget>> m_exports; ///< ExportView requests for the next Execute
    std::map<std::uint32_t, MaterialEntry> m_materials;
    std::uint32_t m_next = 0;
    std::vector<float> m_vertices;
    RenderStats m_stats{};
    SpinLock m_timingMutex; ///< the render thread writes the timings, the main thread takes them
    std::vector<std::pair<std::string, double>> m_timings;
    std::string m_error;
};

} // namespace

std::unique_ptr<IRenderDevice> CreateGfxRenderDevice(GraphicsApi api) { return std::make_unique<GfxRenderDevice>(api); }

} // namespace macro
