// WebGPU backend (layer 3, Web build). Same model as the Vulkan backend - one heap buffer, parameter blocks,
// HeapLayout.cpp decides where everything goes - with kernels emitted as WGSL text (WgslEmitter.cpp). The browser
// side is apps/web/macro_webgpu.js: this file builds one command list per frame and hands it over in a single
// call (few wasm <-> JS crossings), the JS side turns it into WebGPU passes.
//
// Differences from Vulkan, all forced by WebGPU:
//   - no push constants: the root offset is a uniform vec4 bound with a dynamic offset (one 256-byte entry each);
//   - copyBufferToBuffer cannot copy a buffer onto itself: heap -> heap copies are a small compute shader;
//   - the CPU can never wait for the GPU (the browser's main thread must not block): Readback cannot be answered
//     in the same frame. ReadbackLater works as everywhere; Present without a canvas fills Presented() a few
//     frames late; a plain Readback logs a warning once and stays empty.
//   - no GPU timestamps (an optional feature): FrameStats::steps has the CPU side only.
#include "macro/core/Log.hpp"
#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include "../Backend.hpp"
#include "../HeapLayout.hpp"
#include "../WgslEmitter.hpp"

#define MACRO_WGPU_IMPORT(name) __attribute__((import_module("wgpu"), import_name(#name)))
extern "C" {
MACRO_WGPU_IMPORT(available) int wgpu_available();
MACRO_WGPU_IMPORT(error_count) int wgpu_error_count();
MACRO_WGPU_IMPORT(has_canvas) int wgpu_has_canvas();
MACRO_WGPU_IMPORT(max_heap_kib) int wgpu_max_heap_kib();
MACRO_WGPU_IMPORT(float32_blendable) int wgpu_float32_blendable();
MACRO_WGPU_IMPORT(subgroup_size) int wgpu_subgroup_size();
MACRO_WGPU_IMPORT(timings) int wgpu_timings(std::uint32_t* words, int maxWords);
MACRO_WGPU_IMPORT(pipeline) int wgpu_pipeline(int kind, const char* code, int length, int format, int blend, int mesh);
MACRO_WGPU_IMPORT(heap) void wgpu_heap(std::uint32_t bytes, std::uint32_t keepBytes);
MACRO_WGPU_IMPORT(frame) void wgpu_frame(const void* staged, std::uint32_t stagedBytes, std::uint32_t frameBaseBytes, const std::uint32_t* roots,
                                         std::uint32_t rootCount, const std::uint32_t* commands, std::uint32_t commandCount);
}

namespace macro::gfx {

int WebGpuErrors() { return wgpu_error_count(); }

namespace {

enum Command : std::uint32_t { kDispatch = 1, kFill = 2, kRaster = 3, kRead = 4, kPresent = 5, kMesh = 6 };
enum PipelineKind : int { kKernelPipeline = 0, kRasterPipeline = 1, kPackPipeline = 2, kPresentPipeline = 3 };

std::uint32_t FormatCode(Format f) { return f == Format::RGBA8 ? 1u : f == Format::RGBA16F ? 2u : 3u; }

/// A readback on its way: JS copies the bytes into `words` and sets `status` (1 done, 2 failed) after mapAsync.
struct PendingRead {
    std::vector<std::uint32_t> words;
    volatile std::uint32_t status = 0;
    ImageDesc desc{};
    std::function<void(ImageData&&)> done; // ReadbackLater; empty for Present
};

class WebGpuBackend final : public IBackend {
public:
    std::string Name() const override { return "webgpu"; }
    void ReleaseTexture(const std::string& name) override { (void)gfx::ReleaseTexture(m_heap, name); } // (the queue orders later reuse)
    void ReleaseMesh(std::uint64_t key) override { gfx::ReleaseMesh(m_heap, key); }
    bool TextureResident(const std::string& name, std::uint64_t version) const override {
        const auto it = m_heap.textures.find(name);
        return it != m_heap.textures.end() && it->second.loaded && it->second.version == version;
    }
    bool SupportsStorage() const override { return true; }
    GpuCapabilities Capabilities() const override {
        GpuCapabilities c;
        c.device = Name();
        c.subgroupSize = m_subgroupSize; // ("subgroups" with a fixed size; 0 otherwise - SubgroupAdd is not used then)
        return c;
    }

    bool Init(std::string& error) {
        if (!wgpu_available()) { error = "no WebGPU device (the browser has no WebGPU, or MacroWebGpu.init was not awaited)"; return false; }
        m_maxHeapBytes = std::uint64_t(wgpu_max_heap_kib()) * 1024;
        m_float32Blend = wgpu_float32_blendable() != 0;
        const char* noSubgroups = std::getenv("MACRO_GFX_NO_SUBGROUPS");
        m_subgroupSize = noSubgroups ? 0u : std::uint32_t(std::max(wgpu_subgroup_size(), 0));
        SetWgslSubgroups(m_subgroupSize > 0);
        m_copy = Pipeline(kKernelPipeline, kWgslCopy);
        m_pack = Pipeline(kPackPipeline, kWgslPack);
        return true;
    }

    bool AttachWindow(const NativeWindow&, PresentMode, std::string& error) override {
        if (!wgpu_has_canvas()) { error = "no canvas: pass one to MacroWebGpu.init({ canvas })"; return false; }
        m_canvas = true;
        return true;
    }

    void Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) override {
        const auto t0 = std::chrono::steady_clock::now();
        Deliver(out);
        const auto& nodes = frame.Nodes();
        HeapFrame layout = LayoutHeapFrame(plan, frame, m_heap, !m_canvas);
        InlineBulk(layout); // the JS side takes one block of frame data
        out.texturesUploaded = layout.texturesUploaded;
        if (layout.heapBytes > m_heapBytes) {
            if (layout.heapBytes > m_maxHeapBytes) {
                LogPrintf(LogLevel::Warning, "[webgpu] frame needs %llu bytes of heap, the device allows %llu\n", (unsigned long long)layout.heapBytes,
                             (unsigned long long)m_maxHeapBytes);
                AbandonHeapFrame(m_heap, layout);
                return;
            }
            const std::uint64_t size = std::min<std::uint64_t>(m_maxHeapBytes, std::max<std::uint64_t>(layout.heapBytes + layout.heapBytes / 2, 1u << 20));
            // (keep what the old heap holds: the new layout's persistent end can lie past its end)
            const std::uint64_t keep = std::min<std::uint64_t>(std::uint64_t(m_heap.persistentEnd) * 4u, m_heapBytes);
            wgpu_heap(std::uint32_t(size & ~std::uint64_t(3)), m_heapBytes == 0 ? 0u : std::uint32_t(keep & ~std::uint64_t(3)));
            m_heapBytes = size & ~std::uint64_t(3);
        }

        m_roots.clear(), m_commands.clear();
        auto root = [&](std::uint32_t x, std::uint32_t y = 0, std::uint32_t z = 0, std::uint32_t w = 0) {
            m_roots.insert(m_roots.end(), {x, y, z, w});
            return std::uint32_t(m_roots.size() / 4 - 1);
        };
        auto copy = [&](std::uint32_t src, std::uint32_t dst, std::uint32_t words) {
            if (words == 0) { return; }
            const std::uint32_t groups = (words + 63) / 64, gx = std::min(groups, 65535u), gy = (groups + gx - 1) / gx;
            m_commands.insert(m_commands.end(), {kDispatch, std::uint32_t(m_copy), root(src, dst, words), gx, gy});
        };
        auto read = [&](std::uint32_t offset, const ImageDesc& d, std::function<void(ImageData&&)> done) {
            auto& r = *m_pending.emplace_back(std::make_unique<PendingRead>());
            r.words.resize(ImageWords(d)), r.desc = d, r.done = std::move(done);
            m_commands.insert(m_commands.end(), {kRead, offset * 4, ImageWords(d) * 4, std::uint32_t(reinterpret_cast<std::uintptr_t>(r.words.data())),
                                                 std::uint32_t(reinterpret_cast<std::uintptr_t>(&r.status))});
        };
        for (const HeapCopy& c : layout.uploads) { copy(c.from, c.to, c.words); } // kept meshes
        auto& histories = m_heap.histories;
        std::vector<std::pair<std::size_t, std::uint32_t>> commits;
        auto& names = m_passNames[m_frameNo % kNameFrames];
        names.clear();
        for (std::size_t i = 0; i < plan.steps.size(); ++i) {
            const Step& s = plan.steps[i];
            const FrameNode& node = nodes[s.node];
            names.emplace_back(std::uint32_t(m_commands.size()), s.name); // GPU pass times come back by command offset
            switch (s.kind) {
                case StepKind::Upload: copy(layout.Root(i), layout.slotOffset[s.output], ImageWords(s.desc)); break;
                case StepKind::Texture:
                    if (layout.stepData[i] != ~0u) { copy(layout.Root(i), layout.slotOffset[s.output], ImageWords(s.desc)); }
                    break;
                case StepKind::HistoryLoad: {
                    const HeapHistory& h = histories[s.history];
                    if (h.valid && s.output < plan.historyOf.size() && !plan.historyOf[s.output].empty()) { break; } // read in place: nothing to copy
                    if (h.valid) {
                        copy(h.offset, layout.slotOffset[s.output], ImageWords(s.desc));
                    } else {
                        m_commands.insert(m_commands.end(), {kFill, layout.slotOffset[s.output] * 4, Align4(ImageWords(s.desc)) * 4});
                    }
                    break;
                }
                case StepKind::HistoryStore: {
                    const std::uint32_t words = ImageWords(plan.buffers[s.inputs[0]]);
                    if (layout.pendingOffset[i] != ~0u) {
                        copy(layout.slotOffset[s.inputs[0]], layout.pendingOffset[i], words);
                        commits.emplace_back(i, layout.pendingOffset[i]);
                    } else {
                        copy(layout.slotOffset[s.inputs[0]], histories[s.history].offset, words);
                    }
                    histories[s.history].valid = true;
                    break;
                }
                case StepKind::Storage: break; // its data went with the frame's uploads
                case StepKind::Kernel: case StepKind::Compute:
                    if (s.kind == StepKind::Compute) { // groups of 64 along x (KernelContext::Shared, and linear buffers: the emitter matches)
                        m_commands.insert(m_commands.end(), {kDispatch, std::uint32_t(Kernel(s, plan)), root(layout.Root(i)), (s.desc.width + 63) / 64, s.desc.height});
                    } else {
                        m_commands.insert(m_commands.end(), {kDispatch, std::uint32_t(Kernel(s, plan)), root(layout.Root(i)), (s.desc.width + 7) / 8,
                                                             (s.desc.height + 7) / 8});
                    }
                    break;
                case StepKind::Raster: {
                    // rgba32float cannot blend without the float32-blendable feature: draw in rgba16float then.
                    std::uint32_t targetFormat = FormatCode(s.desc.format);
                    if (targetFormat == 3 && node.blend != Blend::Opaque && !m_float32Blend) { targetFormat = 2; }
                    const int blend = node.blend == Blend::Opaque ? 0 : node.blend == Blend::Alpha ? 1 : node.blend == Blend::Multiply ? 3 : 2;
                    const int pipeline = node.program ? ProgramPipeline(s, plan, node, targetFormat, blend) : RasterPipeline(targetFormat, blend);
                    std::uint32_t load = 0, loadRoot = 0;
                    if (node.mesh) { // own render pass with a depth attachment; one draw per mesh (record = instance index)
                        if (node.hasBase) {
                            load = std::uint32_t(LoadPipeline(targetFormat, true));
                            loadRoot = root(layout.slotOffset[s.inputs.back()], s.desc.width, s.desc.height, FormatCode(s.desc.format));
                        }
                        // Depth buffers by name (unnamed: a fresh one, not kept); a named one is loaded unless the pass clears it.
                        const std::string depthKey = node.depthName + "," + std::to_string(s.desc.width) + "," + std::to_string(s.desc.height);
                        const bool loadDepth = !node.clearDepth && !node.depthName.empty() && m_depthInitialised.contains(depthKey);
                        if (!node.depthName.empty()) { m_depthInitialised.insert(depthKey); }
                        auto [it, added] = m_depthIds.try_emplace(node.depthName, std::uint32_t(m_depthIds.size() + 1));
                        const bool continues = i > 0 && RasterChainsToNext(plan, frame, i - 1, true), chainsOn = RasterChainsToNext(plan, frame, i, true);
                        m_commands.insert(m_commands.end(), {kMesh, std::uint32_t(pipeline), s.desc.width, s.desc.height, targetFormat,
                                                             std::uint32_t(reinterpret_cast<std::uintptr_t>(node.clear.data())), root(layout.Root(i)),
                                                             std::uint32_t(m_pack), root(layout.slotOffset[s.output], s.desc.width, s.desc.height, FormatCode(s.desc.format)),
                                                             load, loadRoot, it->second, loadDepth ? 1u : 0u, (continues ? 1u : 0u) | (chainsOn ? 2u : 0u),
                                                             std::uint32_t(node.draws.size())});
                        // per draw: first vertex, count, first index word (~0: not indexed), copies, the GPU count's heap word (~0: none)
                        const bool counted = node.countBuffer >= 0 && s.storage > std::uint32_t(node.countBuffer);
                        const std::uint32_t countSlot = counted ? s.inputs[s.inputs.size() - (node.hasBase ? 1 : 0) - s.storage + std::uint32_t(node.countBuffer)] : 0;
                        for (std::size_t d = 0; d < node.draws.size(); ++d) {
                            m_commands.insert(m_commands.end(), {layout.meshFirst[i][d], node.draws[d].vertexCount, layout.meshIndex[i][d], node.draws[d].instances,
                                                                 counted ? layout.slotOffset[countSlot] + node.draws[d].countWord : ~0u});
                        }
                        break;
                    }
                    const std::uint32_t vertices = node.RasterVertexCount();
                    // Layered drawing keeps the render target from one draw to the next (HeapLayout.hpp).
                    const bool continues = i > 0 && RasterChainsToNext(plan, frame, i - 1), chainsOn = RasterChainsToNext(plan, frame, i);
                    const std::uint32_t flags = (continues ? 1u : 0u) | (chainsOn ? 2u : 0u);
                    if (node.program && node.hasBase && !continues) { // the target starts as the base image
                        load = std::uint32_t(LoadPipeline(targetFormat));
                        loadRoot = root(layout.slotOffset[s.inputs.back()], s.desc.width, s.desc.height, FormatCode(s.desc.format));
                    }
                    m_commands.insert(m_commands.end(), {kRaster, std::uint32_t(pipeline), s.desc.width, s.desc.height, targetFormat,
                                                         std::uint32_t(reinterpret_cast<std::uintptr_t>(node.clear.data())), root(layout.Root(i)), vertices,
                                                         std::uint32_t(m_pack), root(layout.slotOffset[s.output], s.desc.width, s.desc.height, FormatCode(s.desc.format)),
                                                         load, loadRoot, flags, std::uint32_t(node.scissor[0]), std::uint32_t(node.scissor[1]),
                                                         std::uint32_t(node.scissor[2]), std::uint32_t(node.scissor[3])});
                    break;
                }
                case StepKind::Readback:
                    if (s.readback == kNone) {
                        read(layout.slotOffset[s.inputs[0]], plan.buffers[s.inputs[0]], node.done);
                    } else if (!m_warnedReadback) {
                        LogPrintf(LogLevel::Warning, "[webgpu] Readback cannot be answered in the same frame on the Web (the page must not block): "
                                             "use ReadbackLater\n");
                        m_warnedReadback = true;
                    }
                    break;
                case StepKind::Present: {
                    const ImageDesc& d = plan.buffers[s.inputs[0]];
                    if (m_canvas) {
                        if (!m_present) { m_present = Pipeline(kPresentPipeline, kWgslPresent); }
                        m_commands.insert(m_commands.end(), {kPresent, std::uint32_t(m_present), root(layout.slotOffset[s.inputs[0]], d.width, d.height, FormatCode(d.format)),
                                                             d.width, d.height});
                    } else {
                        read(layout.slotOffset[s.inputs[0]], d, {}); // becomes Presented() when it arrives
                    }
                    break;
                }
            }
        }
        for (const auto& [step, pending] : commits) {
            const Step& s = plan.steps[step];
            copy(pending, histories[s.history].offset, ImageWords(plan.buffers[s.inputs[0]]));
        }
        out.readbacks.assign(plan.readbacks, {});
        const auto t1 = std::chrono::steady_clock::now();
        wgpu_frame(layout.staged.data(), std::uint32_t(layout.staged.size() * 4), layout.frameBase * 4, m_roots.data(), std::uint32_t(m_roots.size() / 4),
                   m_commands.data(), std::uint32_t(m_commands.size()));
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        ++m_frameNo;
        out.steps.clear();
        TakeGpuTimings(out);
        out.steps.push_back({"[cpu] layout, pack, record", ms(t0, t1)});
        out.steps.push_back({"[cpu] hand the frame to the browser (WebGPU calls)", ms(t1, std::chrono::steady_clock::now())});
    }

private:
    /// The newest frame the GPU finished (a few frames back): its pass times, named by the step that opened each pass.
    void TakeGpuTimings(FrameOutput& out) {
        std::uint32_t words[2 + 2 * 256];
        const int n = wgpu_timings(words, int(std::size(words)));
        if (n < 2 || m_frameNo - words[0] > kNameFrames) { return; } // nothing new, or older than the names kept
        if (!m_reportedTimings) { m_reportedTimings = true, LogPrintf(LogLevel::Warning, "[gfx] WebGPU GPU timestamps: on (%u passes per frame)\n", words[1]); }
        const auto& names = m_passNames[words[0] % kNameFrames];
        const std::uint32_t passes = std::min<std::uint32_t>(words[1], std::uint32_t(std::min(n, int(std::size(words))) - 2) / 2); // trust neither count blindly
        for (std::uint32_t k = 0; k < passes; ++k) {
            const std::uint32_t at = words[2 + k * 2];
            float ms = 0.0f;
            std::memcpy(&ms, &words[3 + k * 2], 4);
            const std::string* name = nullptr; // the last step that started at or before this command
            for (const auto& [offset, stepName] : names) { if (offset <= at) { name = &stepName; } }
            out.steps.push_back({"[gpu] " + (name ? *name : std::string("(frame start)")), double(ms)});
        }
    }
    static constexpr std::uint32_t kNameFrames = 64; // timestamp results can come back many frames later (slow GPUs, emulation)
    std::vector<std::pair<std::uint32_t, std::string>> m_passNames[kNameFrames];
    std::uint32_t m_frameNo = 0;
    bool m_reportedTimings = false;

    /// Readbacks the browser has finished since the last frame: callbacks, or the newest Present.
    void Deliver(FrameOutput& out) {
        for (auto it = m_pending.begin(); it != m_pending.end();) {
            PendingRead& r = **it;
            if (r.status == 0) { ++it; continue; }
            if (r.status == 1) {
                ImageData img{r.desc, std::vector<float>(std::size_t(r.desc.width) * r.desc.height * 4)};
                UnpackPixels(r.desc.format, r.words.data(), std::size_t(r.desc.width) * r.desc.height, img.rgba.data());
                if (r.done) {
                    r.done(std::move(img));
                } else {
                    out.presented = std::move(img), out.havePresented = true;
                }
            }
            it = m_pending.erase(it);
        }
    }

    int Pipeline(int kind, const std::string& code, int format = 0, int blend = 0, int mesh = 0) {
        return wgpu_pipeline(kind, code.data(), int(code.size()), format, blend, mesh);
    }

    int Kernel(const Step& s, const Plan& plan) {
        std::vector<Format> inputs;
        std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(s.desc.format) * 0x9e3779b97f4a7c15ull) ^ (std::uint64_t(s.storage) << 56) ^
                            (s.kind == StepKind::Compute ? 0x8000000000000000ull : 0u);
        for (std::uint32_t in : s.inputs) {
            inputs.push_back(plan.buffers[in].format);
            key = key * 31 + std::uint64_t(plan.buffers[in].format) + 1;
        }
        auto it = m_kernels.find(key);
        if (it != m_kernels.end()) { return it->second; }
        const int id = Pipeline(kKernelPipeline, EmitKernelWgsl(s.kernel, inputs, s.desc.format, s.storage, s.kind == StepKind::Compute));
        m_kernels.emplace(key, id);
        return id;
    }

    int RasterPipeline(std::uint32_t format, int blend) {
        const auto key = std::make_pair(format, blend);
        auto it = m_rasters.find(key);
        if (it != m_rasters.end()) { return it->second; }
        const int id = Pipeline(kRasterPipeline, kWgslRaster, int(format), blend);
        m_rasters.emplace(key, id);
        return id;
    }

    int ProgramPipeline(const Step& s, const Plan& plan, const FrameNode& node, std::uint32_t targetFormat, int blend) {
        std::vector<Format> textures;
        std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(targetFormat) << 56) ^ (std::uint64_t(blend) << 40) ^ (std::uint64_t(node.varyings) << 48);
        if (node.instanced || node.mesh) { key ^= node.vertexProgram.Hash() * 0xff51afd7ed558ccdull; } // the vertex stage is part of the pipeline
        // mesh state for the JS side: bit 4 mesh, bits 0-1 cull (0 none, 1 back, 2 front), bit 2 depth test, bit 3 depth write,
        // bits 5-6 topology (0 triangles, 1 lines, 2 points)
        const int mesh = node.mesh ? 16 | int(node.cull) | (node.depthTest ? 4 : 0) | (node.depthWrite ? 8 : 0) | (int(node.topology) << 5) : 0;
        key ^= std::uint64_t(mesh) << 32;
        for (std::size_t i = 0; i < s.inputs.size() - (node.hasBase ? 1 : 0); ++i) {
            textures.push_back(plan.buffers[s.inputs[i]].format);
            key = key * 31 + std::uint64_t(textures.back()) + 1;
        }
        key = key * 31 + s.storage;
        auto it = m_programs.find(key);
        if (it != m_programs.end()) { return it->second; }
        const int id = Pipeline(kRasterPipeline, EmitRasterWgsl(s.kernel, textures, node.varyings, node.instanced || node.mesh ? &node.vertexProgram : nullptr, node.mesh, s.storage),
                                int(targetFormat), blend, mesh);
        m_programs.emplace(key, id);
        return id;
    }

    /// `depth`: for a mesh pass (its render pass has a depth attachment; the load neither tests nor writes it).
    int LoadPipeline(std::uint32_t targetFormat, bool depth = false) {
        int& id = m_loads[targetFormat | (depth ? 0x100u : 0u)];
        if (!id) { id = Pipeline(kRasterPipeline, kWgslLoad, int(targetFormat), 0, depth ? 16 : 0); }
        return id;
    }

    std::unordered_map<std::string, std::uint32_t> m_depthIds; ///< mesh passes' depth buffer names -> ids for the JS side
    std::unordered_set<std::string> m_depthInitialised;        ///< "name,w,h" depth buffers drawn into (loadable)
    HeapState m_heap = [] { HeapState s; s.indexedMeshes = true; return s; }(); // indexed meshes: the heap is the index buffer
    std::unordered_map<std::uint64_t, int> m_programs;
    std::map<std::uint32_t, int> m_loads;
    std::uint64_t m_heapBytes = 0, m_maxHeapBytes = 0;
    std::uint32_t m_subgroupSize = 0;
    bool m_float32Blend = false, m_canvas = false, m_warnedReadback = false;
    int m_copy = 0, m_pack = 0, m_present = 0;
    std::unordered_map<std::uint64_t, int> m_kernels;
    std::map<std::pair<std::uint32_t, int>, int> m_rasters;
    std::vector<std::uint32_t> m_roots, m_commands;
    std::list<std::unique_ptr<PendingRead>> m_pending;
};

} // namespace

std::unique_ptr<IBackend> CreateWebGpuBackend(std::string& error) {
    auto backend = std::make_unique<WebGpuBackend>();
    if (!backend->Init(error)) { return nullptr; }
    return backend;
}

} // namespace macro::gfx
