// Renderer: compile cache + capture/replay (layer 2) driving a backend (layer 3: Software*.cpp, vulkan/).
#include "macro/core/Log.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <unordered_map>
#include "Backend.hpp"
#include <string_view>
#include "macro/core/JobSystem.hpp"

namespace macro::gfx {

namespace {

double Ms(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

struct Renderer::Impl {
    GpuCapabilities caps;
    bool capsProbed = false;
    IJobSystem* jobs = nullptr;
    std::unique_ptr<IJobSystem> ownJobs;
    CompileOptions options;
    FrameBuilder frame;
    std::unordered_map<std::uint64_t, Plan> cache;
    std::unique_ptr<IBackend> backend;
    std::string backendError, windowError;
    FrameOutput output;
    std::uint64_t lastContent = 0;
    bool lastChecked = false;           ///< the previous frame's content hash is in lastContent
    std::uint32_t changedStreak = 0, checkCountdown = 0; ///< FrameContent back-off (EndFrame)
    std::string lastText;
    std::vector<std::string> lastSlang;
    // Program cache (UseProgramCache).
    VirtualFileSystem* cacheFiles = nullptr;
    Uri cacheUri;
    std::uint64_t savedPrograms = 0, seenPrograms = 0;
    int quietFrames = 0;
};

Renderer::Renderer(IJobSystem* jobs, CompileOptions options, Backend backend) : m(std::make_unique<Impl>()) {
    if (!jobs) {
        m->ownJobs = std::make_unique<InlineJobSystem>();
        jobs = m->ownJobs.get();
    }
    m->jobs = jobs;
    m->options = options;
    if (m->options.debug < 0) {
        const char* env = std::getenv("MACRO_RENDER_DEBUG");
        const char* general = std::getenv("MACRO_DEBUG"); // MACRO_DEBUG=3: plans, 4: + generated code
        m->options.debug = env ? std::atoi(env) : general ? std::max(0, std::atoi(general) - 2) : 0;
    }
    if (backend == Backend::Default) {
#if defined(__wasm__)
        backend = Backend::WebGpu; // the Web build: WebGPU when the browser has it
#else
        const char* env = std::getenv("MACRO_RENDER_BACKEND");
        const std::string_view name = env ? env : "";
        backend = name == "vulkan" ? Backend::Vulkan : name == "metal" ? Backend::Metal : Backend::Software;
#endif
    }
    if (backend == Backend::Vulkan) {
        m->backend = CreateVulkanBackend(m->backendError);
        if (!m->backend) { LogPrintf(LogLevel::Warning, "[gfx] Vulkan unavailable (%s): using the software backend\n", m->backendError.c_str()); }
    }
    if (backend == Backend::WebGpu) {
        m->backend = CreateWebGpuBackend(m->backendError);
        if (!m->backend) { LogPrintf(LogLevel::Warning, "[gfx] WebGPU unavailable (%s): using the software backend\n", m->backendError.c_str()); }
    }
    if (backend == Backend::Metal) {
        m->backend = CreateMetalBackend(m->backendError);
        if (!m->backend) { LogPrintf(LogLevel::Warning, "[gfx] Metal unavailable (%s): using the software backend\n", m->backendError.c_str()); }
    }
    if (!m->backend) { m->backend = CreateSoftwareBackend(*jobs); }
}

Renderer::~Renderer() {
    if (m->cacheFiles && m->backend->ProgramsCompiled() != m->savedPrograms) { SaveProgramCache(); }
}

bool Renderer::UseProgramCache(VirtualFileSystem& files, const Uri& folder) {
    const std::string key = m->backend->ProgramCacheKey();
    if (key.empty()) { return false; }
    std::string base = folder.ToString();
    if (!base.empty() && base.back() != '/') { base += '/'; }
    m->cacheFiles = &files, m->cacheUri = Uri(base + key + ".bin");
    if (const auto bytes = files.ReadBytes(m->cacheUri)) {
        if (!m->backend->LoadProgramCache(*bytes) && m->options.debug > 0) {
            LogPrintf(LogLevel::Warning, "[gfx] %s: stale or damaged program cache ignored\n", m->cacheUri.ToString().c_str());
        }
    }
    m->savedPrograms = m->seenPrograms = m->backend->ProgramsCompiled();
    return true;
}

bool Renderer::SaveProgramCache() {
    if (!m->cacheFiles) { return false; }
    const ByteBuffer bytes = m->backend->SaveProgramCache();
    if (bytes.empty() || !m->cacheFiles->Write(m->cacheUri, bytes.data(), bytes.size())) { return false; }
    m->savedPrograms = m->backend->ProgramsCompiled();
    if (m->options.debug > 0) { LogPrintf(LogLevel::Warning, "[gfx] saved %zu bytes of compiled programs to %s\n", bytes.size(), m->cacheUri.ToString().c_str()); }
    return true;
}

FrameBuilder& Renderer::BeginFrame() {
    m->frame.Reset();
    m->frame.SetHostComputeAvailable(m->backend->SupportsHostCompute() && !std::getenv("MACRO_GFX_NO_HOST_COMPUTE")); // (A/B: interpreted kernels)
    m->frame.SetHardwareRayQuery(m->backend->SupportsRayQuery() && !std::getenv("MACRO_GFX_NO_RAY_QUERY")); // (A/B: the BVH walk)
    m->frame.SetFragmentStores(m->backend->Capabilities().fragmentStores);
    m->frame.SetFragmentInterlock(m->backend->Capabilities().fragmentStores && m->backend->Capabilities().fragmentInterlock && !std::getenv("MACRO_GFX_NO_INTERLOCK"));
    return m->frame;
}

FrameStats Renderer::EndFrame() {
    FrameStats stats;
    // Images up to 16384 x 16384: the heap layout counts words in 32 bits (16384^2 x 4 words fits); a bigger image
    // would wrap the layout and make the GPU write past its heap - refuse the frame instead (audit F-007).
    for (const FrameNode& n : m->frame.Nodes()) {
        // SRGBA8 is a texture format: only Texture / Upload nodes make it, and only programs (which decode it) read it.
        bool srgbBad = n.kind != NodeKind::Texture && n.kind != NodeKind::Upload && n.desc.format == Format::SRGBA8;
        if (n.kind == NodeKind::Raster && !n.program) { // the fixed-function raster samples without decoding
            for (std::uint32_t in : n.inputs) { srgbBad |= m->frame.Nodes()[in].desc.format == Format::SRGBA8; }
        }
        if (IsCompressed(n.desc.format) && (n.kind != NodeKind::Texture || n.textureMode != TextureMode::Filtered || !m->backend->Capabilities().textureBC7 ||
                                            (n.texturePacked.size() < CompressedWords(n.desc.width, n.desc.height) && !m->backend->TextureResident(n.history, n.version)))) {
            LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' is BC7 - Filtered textures with every level's blocks only, where GpuCapabilities::textureBC7\n", n.name.c_str());
            stats.skipped = true;
            return stats;
        }
        if (srgbBad) {
            LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' writes SRGBA8 or samples it without a program (SRGBA8: texture input of programs only)\n", n.name.c_str());
            stats.skipped = true;
            return stats;
        }
        // Filtered textures have no heap copy on backends with native textures: programs read them, nothing else.
        for (std::size_t j = 0; j < n.inputs.size(); ++j) {
            const FrameNode& in = m->frame.Nodes()[n.inputs[j]];
            if (in.kind != NodeKind::Texture || in.textureMode != TextureMode::Filtered) { continue; }
            const bool program = n.kind == NodeKind::Kernel || n.kind == NodeKind::Compute || (n.kind == NodeKind::Raster && n.program);
            if (!program || (n.hasBase && j + 1 == n.inputs.size())) {
                LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' reads the Filtered texture '%s' other than as a program input\n", n.name.c_str(), in.history.c_str());
                stats.skipped = true;
                return stats;
            }
        }
        // storage ops: kernels and compute steps, mesh passes reading buffers, and fragment programs of mesh passes
        // writing them where the device can (GpuCapabilities::fragmentStores: per-pixel lists; vertex programs only read)
        const bool memoryOps = ((n.kernel.OpKinds() | n.vertexProgram.OpKinds()) & 2u) != 0;
        const bool storageNode = n.kind == NodeKind::Storage || n.kind == NodeKind::Compute || memoryOps;
        const bool fragmentWrites = (n.kernel.OpKinds() & 4u) != 0;
        const bool rasterReads = n.kind == NodeKind::Raster && n.mesh && (n.vertexProgram.OpKinds() & 4u) == 0 &&
                                 (!fragmentWrites || m->frame.FragmentStores());
        if (storageNode && (!m->backend->SupportsStorage() || (memoryOps && n.kind != NodeKind::Kernel && n.kind != NodeKind::Compute && !rasterReads))) {
            LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' uses storage buffers, which %s\n", n.name.c_str(),
                         m->backend->SupportsStorage() ? "only kernels and compute steps can access so far" : ("the " + m->backend->Name() + " backend does not run yet").c_str());
            stats.skipped = true;
            return stats;
        }
        for (const KernelGraph* g : {&n.kernel, &n.vertexProgram}) { // loops used wrongly (KernelContext::Loop)
            if ((g->OpKinds() & 1u) && !AnalyseLoops(*g).valid) {
                LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' uses a loop value after its loop, a Clip inside a loop, or more than %d iterations / %d loops / %d levels\n",
                             n.name.c_str(), kMaxLoopCount, kMaxLoops, kMaxLoopDepth);
                stats.skipped = true;
                return stats;
            }
        }
        // Storage buffers: up to 2^30 words (word indices stay 32-bit with room); compute grids: what every Vulkan /
        // WebGPU device dispatches (65535 groups per dimension; compute steps run in groups of 64 along x, 1 along y).
        // Images: 16384.
        const std::uint32_t limit = n.kind == NodeKind::Storage ? (1u << 30) : n.kind == NodeKind::Compute ? 65535u * 64u : kMaxImageSide;
        // Images need both sides: a zero-size one divides by zero in every Present path (scale to fit the window).
        const bool image = n.kind == NodeKind::Upload || n.kind == NodeKind::Texture || n.kind == NodeKind::Kernel || n.kind == NodeKind::Raster;
        if (image && (n.desc.width == 0 || n.desc.height == 0)) {
            LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' is %u x %u (an image needs both sides)\n", n.name.c_str(), n.desc.width, n.desc.height);
            stats.skipped = true;
            return stats;
        }
        if (n.desc.width > limit || n.desc.height > (n.kind == NodeKind::Compute ? 65535u : limit)) {
            LogPrintf(LogLevel::Warning, "[gfx] frame skipped: '%s' is %u x %u, more than %u\n", n.name.c_str(), n.desc.width, n.desc.height, limit);
            stats.skipped = true;
            return stats;
        }
    }
    // (A frame's total size is checked where it is known, after the compiler aliases and drops images: each
    // backend refuses a heap larger than its device allows. Summing the nodes here refused VR frames that fit.)
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t shape = FrameShape(m->frame);
    const double shapeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    auto it = m->options.replay ? m->cache.find(shape) : m->cache.end();
    if (it == m->cache.end()) {
        if (m->cache.size() >= 32) { m->cache.clear(), m->backend->PlansEvicted(); } // simple bound; frames rarely have many shapes
        Plan plan = CompileFrame(m->frame, m->options);
        it = m->cache.insert_or_assign(shape, std::move(plan)).first;
        stats.compiled = true;
        m->lastText = it->second.text;
        m->lastSlang = it->second.slang;
        if (m->options.debug >= 1) { LogPrintf(LogLevel::Info, "%s", it->second.text.c_str()); }
        else if (it->second.stats.memoryErrors > 0 || (it->second.stats.memoryFindings > 0 && std::getenv("MACRO_GFX_MEMORY_CHECK"))) { // (errors always; the rest on request)
            const std::string& t = it->second.text;
            const std::size_t at = t.find("memory check (");
            LogPrintf(LogLevel::Warning, "[gfx] %s", at == std::string::npos ? "memory check\n" : t.c_str() + at);
        }
        if (m->options.debug >= 2) {
            for (const std::string& s : it->second.slang) { LogPrintf(LogLevel::Info, "%s", s.c_str()); }
        }
    }
    const Plan& plan = it->second;
    const FrameStats& ps = plan.stats;
    stats.recordedNodes = ps.recordedNodes;
    stats.fusedAway = ps.fusedAway;
    stats.deadRemoved = ps.deadRemoved;
    stats.transientImages = ps.transientImages;
    stats.transientBuffers = ps.transientBuffers;
    stats.memoryFindings = ps.memoryFindings, stats.memoryErrors = ps.memoryErrors;
    for (const Step& s : plan.steps) { stats.executedKernels += s.kind == StepKind::Kernel; }
    stats.compileMs = Ms(t0);

    const auto t1 = std::chrono::steady_clock::now();
    // Skipping unchanged frames needs a hash of all their data (vertices, pixels, uniforms): measured at ~2 ms per
    // frame for a 2D game on an M5, wasted while every frame changes. So it backs off: after 8 changed frames in a
    // row only every 8th frame is checked (a static screen is still caught within 8 frames).
    const bool canSkip = m->options.skipUnchanged && !plan.readsHistory && m->output.havePresented && plan.readbacks == 0 && plan.laterReadbacks == 0 &&
                         m->frame.PendingLaterReadbacks() == 0; // (a skipped frame delivers nothing: a static UI's screenshot never arrived)
    // Only two consecutive checked frames can be compared (unchecked ones were drawn without a hash), so the periodic
    // check looks at two frames in a row.
    const std::uint32_t phase = m->checkCountdown++ & 7;
    const bool check = canSkip && (m->changedStreak < 8 || phase == 0 || phase == 1);
    const std::uint64_t content = check ? FrameContent(m->frame, shape) : 0;
    const double contentMs = Ms(t1);
    if (check && m->lastChecked && content == m->lastContent) {
        stats.skipped = true;
        m->changedStreak = 0;
    } else {
        m->backend->Execute(plan, m->frame, m->output);
        m->lastContent = content;
        if (check && m->lastChecked) { ++m->changedStreak; }
        stats.steps = m->output.steps;
        stats.texturesUploaded = m->output.texturesUploaded;
        stats.barriers = m->output.barriers, stats.barriersSkipped = m->output.barriersSkipped;
        stats.gpuMemoryUsedMB = m->output.gpuMemoryUsedMB, stats.gpuMemoryBudgetMB = m->output.gpuMemoryBudgetMB;
    }
    m->lastChecked = check;
    stats.executeMs = Ms(t1);
    if (m->cacheFiles) { // save once compiling has settled (not every frame of a level that is still warming up)
        const std::uint64_t compiled = m->backend->ProgramsCompiled();
        m->quietFrames = compiled == m->seenPrograms ? m->quietFrames + 1 : 0;
        m->seenPrograms = compiled;
        if (m->quietFrames == 60 && compiled != m->savedPrograms) { SaveProgramCache(); }
    }
    stats.steps.push_back({"[cpu] frame shape hash (plan cache key)", shapeMs});
    stats.steps.push_back({"[cpu] frame content hash (skip unchanged frames)", contentMs});
    return stats;
}

const ImageData& Renderer::Presented() const { return m->output.presented; }
const ImageData* Renderer::Read(ReadbackId id) const { return id.value < m->output.readbacks.size() ? &m->output.readbacks[id.value] : nullptr; }
std::string Renderer::BackendName() const { return m->backend->Name(); }
const GpuCapabilities& Renderer::Capabilities() const {
    if (!m->capsProbed) { m->caps = m->backend->Capabilities(), m->capsProbed = true; }
    return m->caps;
}

std::string GpuCapabilities::Summary() const {
    std::string s = device + (cpu ? " (CPU)" : "") + ":";
    auto add = [&](bool on, const char* what) { if (on) { s += ' ', s += what, s += ','; } };
    if (subgroupSize) { s += " subgroup " + std::to_string(subgroupSize) + ","; }
    add(float16, "f16"), add(int8Dot, "i8dot"), add(int64, "i64"), add(atomics64, "atomic64"), add(matrixUnits, "matrix"), add(tensorOps, "tensor");
    add(rayQuery, "rayquery"), add(meshShaders, "mesh"), add(bindless, "bindless"), add(videoDecode, "video-decode"), add(videoEncode, "video-encode");
    if (!matrixShapes.empty()) { s += " matrix shapes [" + matrixShapes + "],"; }
    s += " buffer " + std::to_string(maxBufferBytes >> 20) + " MB, texture " + std::to_string(maxTextureSize);
    return s;
}
bool Renderer::TextureResident(std::string_view name, std::uint64_t version) const { return m->backend->TextureResident(std::string(name), version); }
void Renderer::ReleaseTexture(std::string_view name) { m->backend->ReleaseTexture(std::string(name)); }
void Renderer::ReleaseMesh(std::uint64_t key) { m->backend->ReleaseMesh(key); }
NativeGraphics Renderer::Native() const { return m->backend->Native(); }
bool Renderer::AttachWindow(const NativeWindow& window, PresentMode mode) { return m->backend->AttachWindow(window, mode, m->windowError); }
void Renderer::ResizeWindow(std::uint32_t width, std::uint32_t height) { m->backend->ResizeWindow(width, height); }
const std::string& Renderer::WindowError() const { return m->windowError; }
void Renderer::RequestHdr(bool on, float paperWhiteNits, float peakNits) { m->backend->RequestHdr(on, paperWhiteNits, peakNits); }
DisplayOutput Renderer::Display() const { return m->backend->Display(); }
const std::string& Renderer::BackendError() const { return m->backendError; }
CompileOptions& Renderer::Options() noexcept { return m->options; }
const std::string& Renderer::LastPlanText() const { return m->lastText; }
const std::vector<std::string>& Renderer::LastSlang() const { return m->lastSlang; }

} // namespace macro::gfx
