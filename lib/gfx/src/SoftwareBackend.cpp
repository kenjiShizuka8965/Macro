// The software backend's executor: walks a plan's steps over CPU buffers (kernels: SoftwareKernels.cpp, triangles:
// SoftwareRaster.cpp). The reference every GPU backend is compared against.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <unordered_map>
#include "Backend.hpp"
#include "Software.hpp"
#include "HeapLayout.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/NativeWindow.hpp"

namespace macro::gfx {

namespace {
/// What the GPU backends store: SRGBA8 colour goes through the 8-bit sRGB code (alpha: plain 8-bit), so the
/// software backend samples the very same values.
float RoundTexel(Format f, float v, std::size_t index) {
    if (f != Format::SRGBA8) { return RoundTo(f, v); }
    return index % 4 == 3 ? RoundTo(Format::RGBA8, v) : SrgbDecodeTable()[SrgbByte(v)];
}
} // namespace

namespace {

double Ms(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

class SoftwareBackend final : public IBackend {
public:
    explicit SoftwareBackend(IJobSystem& jobs) : m_jobs(jobs) {}
    std::string Name() const override { return "software"; }
    GpuCapabilities Capabilities() const override {
        GpuCapabilities c;
        c.device = "software", c.cpu = true, c.int64 = true, c.atomics64 = true, c.bindless = true, c.fragmentStores = true, c.fragmentInterlock = true;
        c.maxBufferBytes = std::uint64_t(1) << 32, c.maxTextureSize = 16384;
        return c;
    }
    void ReleaseTexture(const std::string& name) override { m_textures.erase(name); }
    bool TextureResident(const std::string& name, std::uint64_t version) const override {
        const auto it = m_textures.find(name);
        return it != m_textures.end() && it->second.loaded && it->second.version == version;
    }
    bool SupportsStorage() const override { return true; }
    bool SupportsHostCompute() const override { return true; }
    void PlansEvicted() override { m_programs.clear(); }

    // Presenting: the platform gives us a function that copies RGBA8 pixels into the window (NativeWindow::blitRgba8).
    // We do what the GPU backends' present blit does: scale to fit (black bars), flip row 0 to the top, encode sRGB.
    // PresentMode is ignored: CPU blits are not synchronised with the display (use the frame limiter).
    bool AttachWindow(const NativeWindow& window, PresentMode, std::string& error) override {
        if (!window.blitRgba8) {
            error = "this window cannot show CPU pixels";
            return false;
        }
        m_window = window;
        return true;
    }
    void ResizeWindow(std::uint32_t width, std::uint32_t height) override { m_window.width = width, m_window.height = height; }

    void Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) override {
        out.steps.clear();
        out.texturesUploaded = 0;
        m_buffers.resize(plan.buffers.size());
        m_slots.assign(plan.buffers.size(), nullptr);
        for (std::size_t i = 0; i < plan.buffers.size(); ++i) {
            if (!plan.textureOf[i].empty()) { // read in place from the texture store
                m_slots[i] = &m_textures[plan.textureOf[i]].image;
                continue;
            }
            if (!plan.storageOf[i].empty()) { m_slots[i] = nullptr; continue; } // storage: Views() by name
            m_slots[i] = &m_buffers[i];
            if (m_buffers[i].desc.width != plan.buffers[i].width || m_buffers[i].desc.height != plan.buffers[i].height) { Fill(m_buffers[i], plan.buffers[i]); }
        }
        out.readbacks.assign(plan.readbacks, {});
        // History stores copy the image *now* (its buffer may be reused by a later step of this frame - aliasing only
        // keeps a buffer alive until its last reader) and commit at the end (a load later in this frame must still
        // see the previous frame's image).
        // Stores go into m_pending (its allocation is kept: commit swaps it with the old image, which becomes next
        // frame's pending). A history that this frame stores and loads once is read in place: the old image is dead
        // after the frame (the store replaces it), so even an aliased slot writing over it later does no harm.
        std::vector<std::string> stored;
        std::map<std::string, int, std::less<>> loads;
        for (const Step& s : plan.steps) { if (s.kind == StepKind::HistoryLoad) { ++loads[s.history]; } }
        for (const Step& s : plan.steps) { if (s.kind == StepKind::HistoryStore) { loads[s.history] += 100; } }
        m_scratch.resize(m_jobs.WorkerCount() + 1);
        for (const Step& s : plan.steps) {
            const FrameNode& node = frame.Nodes()[s.node];
            const auto t0 = std::chrono::steady_clock::now();
            switch (s.kind) {
                case StepKind::Upload: {
                    Buffer& b = (*m_slots[s.output]);
                    b.desc = s.desc;
                    b.px.resize(node.pixels.size());
                    for (std::size_t i = 0; i < node.pixels.size(); ++i) { b.px[i] = RoundTexel(s.desc.format, node.pixels[i], i); }
                    break;
                }
                case StepKind::Texture: {
                    TextureEntry& t = m_textures[s.history];
                    if (!t.loaded || t.version != node.version || t.image.desc != s.desc) {
                        t.image.desc = s.desc;
                        t.image.px.assign(std::size_t(s.desc.width) * s.desc.height * 4, 0.0f);
                        if (!node.texturePacked.empty()) { // 8-bit words: decode (SRGBA8: through the sRGB table)
                            const std::size_t px = std::min(node.texturePacked.size(), t.image.px.size() / 4);
                            UnpackPixels(s.desc.format == Format::SRGBA8 ? Format::SRGBA8 : Format::RGBA8, node.texturePacked.data(), px, t.image.px.data());
                        } else {
                            const std::size_t n = std::min(node.texture.size(), t.image.px.size());
                            for (std::size_t i = 0; i < n; ++i) { t.image.px[i] = RoundTexel(s.desc.format, node.texture[i], i); }
                        }
                        t.version = node.version, t.loaded = true;
                        ++out.texturesUploaded;
                    }
                    break;
                }
                case StepKind::HistoryLoad: {
                    if (s.output < plan.historyOf.size() && !plan.historyOf[s.output].empty()) { // read in place: the stored image itself
                        Buffer& stored = m_history[s.history];
                        if (stored.desc != s.desc) { Fill(stored, s.desc); }
                        m_slots[s.output] = &stored;
                        break;
                    }
                    auto it = m_history.find(s.history);
                    if (it != m_history.end() && it->second.desc == s.desc && loads[s.history] == 101) { // stored this frame, loaded once
                        m_slots[s.output] = &it->second;
                        break;
                    }
                    Buffer& b = (*m_slots[s.output]);
                    if (it != m_history.end() && it->second.desc == s.desc) {
                        b = it->second;
                    } else {
                        Fill(b, s.desc);
                    }
                    break;
                }
                case StepKind::HistoryStore: {
                    const Buffer& src = *m_slots[s.inputs[0]];
                    Buffer& p = m_pending[s.history];
                    p.desc = src.desc;
                    p.px.assign(src.px.begin(), src.px.end()); // (no allocation once the size is known)
                    if (std::find(stored.begin(), stored.end(), s.history) == stored.end()) { stored.push_back(s.history); } // (twice: the last wins)
                    break;
                }
                case StepKind::Raster:
                    if (node.program) {
                        std::vector<const Buffer*> textures;
                        const std::size_t count = s.inputs.size() - (node.hasBase ? 1 : 0) - s.storage;
                        for (std::size_t i = 0; i < count; ++i) { textures.push_back(m_slots[s.inputs[i]]); }
                        std::vector<StorageView> views; // a mesh pass's storage buffers: after the textures, before the base
                        for (std::size_t j = count; j < count + s.storage; ++j) {
                            StorageEntry& b = m_storage[plan.storageOf[s.inputs[j]]];
                            views.push_back({b.words.data(), std::uint32_t(b.words.size())});
                        }
                        const Buffer* base = node.hasBase ? m_slots[s.inputs.back()] : nullptr;
                        // a prebuilt program's uniforms start at the pass's base (MeshPass::uniforms)
                        std::vector<std::array<float, 4>> local;
                        if (node.uniformBase != 0) {
                            const auto& all = frame.Uniforms();
                            local.assign(all.begin() + std::ptrdiff_t(std::min<std::size_t>(node.uniformBase, all.size())), all.end());
                        }
                        const auto& uniforms = node.uniformBase != 0 ? local : frame.Uniforms();
                        if (node.mesh) {
                            std::vector<float> local;
                            std::vector<float>& depth = node.depthName.empty() ? local : m_depth[node.depthName];
                            RasteriseMeshes(node, Program(s), textures, base, *m_slots[s.output], uniforms, m_jobs, m_scratch, depth, views);
                        } else {
                            RasteriseProgram(node, Program(s), textures, base, *m_slots[s.output], uniforms, m_jobs, m_scratch);
                        }
                    } else {
                        Rasterise(node, s.inputs.empty() ? nullptr : &(*m_slots[s.inputs[0]]), (*m_slots[s.output]), m_jobs);
                    }
                    out.steps.push_back({"[cpu] " + s.name, Ms(t0)}); // the software backend's steps are CPU work
                    break;
                case StepKind::Storage: {
                    StorageEntry& b = m_storage[s.history];
                    if (!b.loaded || (!node.storageData.empty() && b.version != node.version) || b.words.size() != node.words) {
                        b.words.assign(node.words, 0u);
                        std::copy_n(node.storageData.begin(), std::min<std::size_t>(node.storageData.size(), node.words), b.words.begin());
                        b.loaded = true, b.version = node.version;
                    }
                    break;
                }
                case StepKind::Kernel: case StepKind::Compute: {
                    const std::size_t images = s.inputs.size() - s.storage;
                    std::vector<const Buffer*> ins;
                    for (std::size_t j = 0; j < images; ++j) { ins.push_back(&(*m_slots[s.inputs[j]])); }
                    std::vector<StorageView> views;
                    for (std::size_t j = images; j < s.inputs.size(); ++j) {
                        StorageEntry& b = m_storage[plan.storageOf[s.inputs[j]]];
                        views.push_back({b.words.data(), std::uint32_t(b.words.size())});
                    }
                    if (s.kind == StepKind::Compute && node.host) { // HostCompute: native CPU code over the buffers
                        std::vector<HostBuffer> host;
                        for (const StorageView& v : views) { host.push_back({v.words, v.count}); }
                        node.host(host, &m_jobs);
                    } else if (s.kind == StepKind::Compute && node.copyWords && views.size() == 2) { // CopyStorage: memcpy
                        std::copy_n(views[0].words, std::min({node.copyWords, views[0].count, views[1].count}), views[1].words);
                    } else if (s.kind == StepKind::Compute) {
                        Buffer grid; // only its size: a compute step writes no image
                        grid.desc = s.desc;
                        RunKernel(Program(s), ins, grid, frame.Uniforms(), m_jobs, m_scratch, views, true);
                    } else {
                        Buffer& o = (*m_slots[s.output]);
                        if (o.desc.width != s.desc.width || o.desc.height != s.desc.height) { Fill(o, s.desc); }
                        o.desc = s.desc;
                        o.px.resize(std::size_t(s.desc.width) * s.desc.height * 4);
                        RunKernel(Program(s), ins, o, frame.Uniforms(), m_jobs, m_scratch, views);
                    }
                    out.steps.push_back({"[cpu] " + s.name, Ms(t0)}); // the software backend's steps are CPU work
                    break;
                }
                case StepKind::Readback:
                    if (s.readback == kNone) { // ReadbackLater: the CPU already has it
                        node.done({(*m_slots[s.inputs[0]]).desc, (*m_slots[s.inputs[0]]).px});
                    } else {
                        out.readbacks[s.readback] = {(*m_slots[s.inputs[0]]).desc, (*m_slots[s.inputs[0]]).px};
                    }
                    break;
                case StepKind::Present:
                    if (m_window.blitRgba8) {
                        PresentToWindow(*m_slots[s.inputs[0]]);
                        out.steps.push_back({"[cpu] present (convert + blit to the window)", Ms(t0)});
                    } else {
                        out.presented = {(*m_slots[s.inputs[0]]).desc, (*m_slots[s.inputs[0]]).px};
                        out.havePresented = true;
                    }
                    break;
            }
        }
        for (const std::string& name : stored) { std::swap(m_history[name], m_pending[name]); }
    }

private:
    void PresentToWindow(const Buffer& image) {
        static const std::array<std::uint8_t, 4096> srgb = [] { // linear 0..1 in 4096 steps -> sRGB byte
            std::array<std::uint8_t, 4096> t{};
            for (std::size_t i = 0; i < t.size(); ++i) {
                const double v = double(i) / double(t.size() - 1);
                const double e = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
                t[i] = std::uint8_t(std::lround(e * 255.0));
            }
            return t;
        }();
        const std::uint32_t sw = image.desc.width, sh = image.desc.height;
        const std::uint32_t W = m_window.width ? m_window.width : sw, H = m_window.height ? m_window.height : sh;
        if (sw == 0 || sh == 0 || W == 0 || H == 0) { return; }
        m_present.assign(std::size_t(W) * H * 4, 0);
        const double scale = std::min(double(W) / sw, double(H) / sh);
        const auto dw = std::uint32_t(sw * scale), dh = std::uint32_t(sh * scale);
        const std::uint32_t ox = (W - dw) / 2, oy = (H - dh) / 2;
        const int r = m_window.blitBgra ? 2 : 0, b = 2 - r; // byte order the window wants
        auto encode = [&](float v) { return srgb[std::size_t(std::clamp(v, 0.0f, 1.0f) * 4095.0f + 0.5f)]; };
        m_jobs.ParallelFor(dh, 16, [&](std::uint32_t begin, std::uint32_t end, std::uint32_t) {
            for (std::uint32_t y = begin; y < end; ++y) {
                const std::uint32_t srcY = sh - 1 - std::min(sh - 1, std::uint32_t(y / scale)); // row 0 of the image is the bottom
                const float* src = image.px.data() + std::size_t(srcY) * sw * 4;
                std::uint8_t* dst = m_present.data() + (std::size_t(oy + y) * W + ox) * 4;
                for (std::uint32_t x = 0; x < dw; ++x, dst += 4) {
                    const float* p = src + std::size_t(dw == sw ? x : std::min(sw - 1, std::uint32_t(x / scale))) * 4;
                    dst[r] = encode(p[0]), dst[1] = encode(p[1]), dst[b] = encode(p[2]), dst[3] = 255;
                }
            }
        });
        m_window.blitRgba8(m_window.blitUser, m_present.data(), W, H);
    }

    const KernelProgram& Program(const Step& s) {
        auto it = m_programs.find(&s);
        if (it == m_programs.end()) { it = m_programs.emplace(&s, CompileKernel(s.kernel)).first; }
        return it->second;
    }

    IJobSystem& m_jobs;
    NativeWindow m_window; ///< blitRgba8 set: present into this window
    std::vector<std::uint8_t> m_present; ///< the window image (RGBA8, top row first)
    std::vector<Buffer> m_buffers;
    std::map<std::string, Buffer> m_history;
    std::map<std::string, Buffer, std::less<>> m_pending; ///< this frame's history stores (allocations kept between frames)
    struct TextureEntry {
        Buffer image;
        std::uint64_t version = 0;
        bool loaded = false;
    };
    std::map<std::string, TextureEntry> m_textures; // std::map: pointers to entries stay valid as it grows
    struct StorageEntry {
        std::vector<std::uint32_t> words;
        std::uint64_t version = 0;
        bool loaded = false;
    };
    std::map<std::string, StorageEntry> m_storage;
    std::vector<Buffer*> m_slots;                   // plan slot -> transient buffer or texture
    std::vector<std::vector<float>> m_scratch; // one register file per worker
    std::unordered_map<std::string, std::vector<float>> m_depth; // mesh passes' depth buffers, by name
    std::unordered_map<const Step*, KernelProgram> m_programs; // kernel steps of cached plans, compiled once
};

} // namespace

std::unique_ptr<IBackend> CreateSoftwareBackend(IJobSystem& jobs) { return std::make_unique<SoftwareBackend>(jobs); }

} // namespace macro::gfx
