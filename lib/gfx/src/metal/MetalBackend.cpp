// Metal backend (layer 3, macOS / iOS). Same model as Vulkan and WebGPU - one heap buffer, parameter blocks,
// HeapLayout.cpp decides where everything goes - with kernels emitted as Metal Shading Language text
// (MslEmitter.cpp) and compiled by the driver at run time.
//
// Written in plain C++ against the Objective-C runtime: Send<R>(object, "selector:with:", a, b) is exactly
// [object selector:a with:b]. That keeps the file readable next to its Objective-C documentation, needs no .mm
// compiler mode, and builds (as a stub) everywhere.
//
// How the frame maps onto Metal:
//   - root offset: setBytes (Metal's push constants), 16 bytes per dispatch / draw;
//   - frame data: written into this frame slot's shared staging buffer, blitted into the heap (ordered on the GPU,
//     so the previous frame can still be reading its own data);
//   - one encoder per step: Metal orders encoders and tracks hazards between them (the "global barrier");
//   - 2 frames in flight: a slot's command buffer is waited for before the slot is reused;
//   - window: a CAMetalLayer on the NSView, present = letterboxed blit shader into the drawable.
#include "macro/core/Log.hpp"
#include "../Backend.hpp"

#include "macro/core/GraphicsBackends.hpp"
#if defined(__APPLE__) && MACRO_GRAPHICS_METAL
#include <objc/message.h>
#include <objc/runtime.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <filesystem>
#include <tuple>
#include <unordered_map>
#include "macro/core/Utf8Path.hpp"
#include "../Barriers.hpp"
#include "../HeapLayout.hpp"
#include "../MslEmitter.hpp"

extern "C" id MTLCreateSystemDefaultDevice(void);
extern "C" void* CGColorSpaceCreateWithName(const void* name); // CoreGraphics (EDR: an extended linear sRGB layer)
extern "C" void CGColorSpaceRelease(void* space);
extern "C" const void* const kCGColorSpaceExtendedLinearSRGB;
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);
#if defined(__x86_64__)
extern "C" void objc_msgSend_stret(void); // (Intel Macs: struct returns over 16 bytes)
#endif

namespace macro::gfx {

namespace {

using NSUInteger = unsigned long;
struct MTLSize { NSUInteger width, height, depth; };
struct MTLOrigin { NSUInteger x, y, z; };
struct MTLClearColor { double red, green, blue, alpha; };
struct MTLScissorRect { NSUInteger x, y, width, height; };
struct MTLViewport { double originX, originY, width, height, znear, zfar; };
struct NSRange { NSUInteger location, length; };
struct CGSizeD { double width, height; };
constexpr NSUInteger kDontSample = ~NSUInteger(0); // MTLCounterDontSample

// Metal enum values (MTLPixelFormat, MTLResourceOptions, ... from the Metal headers).
enum : NSUInteger {
    kRGBA8Unorm = 70, kRGBA8Unorm_sRGB = 71, kBGRA8Unorm = 80, kGpuFamilyMetal3 = 5001, kResourceUsageRead = 1, kRenderStageFragment = 2, kBGRA8Unorm_sRGB = 81, kRGBA16Float = 115, kRGBA32Float = 125,
    kResourceShared = 0, kResourceWriteCombined = 1, kResourcePrivate = 2u << 4,
    kStoragePrivate = 2, kUsageShaderRead = 1, kUsageRenderTarget = 4,
    kLoadLoad = 1, kLoadClear = 2, kStoreStore = 1, kTriangle = 3,
    kBlendOne = 1, kBlendSrcAlpha = 4, kBlendOneMinusSrcAlpha = 5,
    kDepth32Float = 252, kCompareLess = 1, kCompareLessEqual = 3, kCompareAlways = 7, kCullNone = 0, kCullFront = 1, kCullBack = 2, kWindingClockwise = 0,
};

/// [object selector...] with typed arguments and result.
template <class R = id, class... A>
R Send(id object, const char* selector, A... args) {
    return reinterpret_cast<R (*)(id, SEL, A...)>(objc_msgSend)(object, sel_registerName(selector), args...);
}
template <class R = id, class... A>
R SendClass(const char* cls, const char* selector, A... args) {
    return Send<R>(reinterpret_cast<id>(objc_getClass(cls)), selector, args...);
}
id Str(const char* s) { return SendClass("NSString", "stringWithUTF8String:", s); }
std::string Utf8(id s) {
    const char* c = s ? Send<const char*>(s, "UTF8String") : nullptr;
    return c ? c : "";
}
std::string Describe(id error) { return error ? Utf8(Send(error, "localizedDescription")) : "unknown error"; }
void Release(id& o) {
    if (o) { Send<void>(o, "release"); }
    o = nullptr;
}

NSUInteger PixelFormat(std::uint32_t code) { return code == 1 ? kRGBA8Unorm : code == 2 ? kRGBA16Float : kRGBA32Float; }
std::uint32_t FormatCode(Format f) { return f == Format::RGBA8 ? 1u : f == Format::RGBA16F ? 2u : 3u; }

struct Root { std::uint32_t x = 0, y = 0, z = 0, w = 0; };

class MetalBackend final : public IBackend {
public:
    ~MetalBackend() override {
        FinishAll(); // pending ReadbackLater callbacks still get their pixels
        for (auto& slot : m_slots) { Release(slot.upload), Release(slot.readback), Release(slot.samples), Release(slot.indirect); }
        for (auto& [key, t] : m_targets) { Release(t); }
        for (auto* table : {&m_kernels, &m_programs}) {
            for (auto& [key, p] : *table) { Release(p); }
        }
        for (auto& [key, p] : m_rasters) { Release(p); }
        for (auto& [key, t] : m_depthTargets) { Release(t); }
        for (auto& row : m_depthStates) { for (id& d : row) { Release(d); } }
        for (auto& [key, p] : m_loads) { Release(p); }
        for (NativeTexture& n : m_native) { Release(n.texture); }
        Release(m_textureTable);
        for (auto& [k, r] : m_rayScenes) { Release(r.accel), Release(r.vertices); }
        Release(m_rayTable);
        Release(m_archive);
        Release(m_pack), Release(m_present), Release(m_presentTexture), Release(m_layer), Release(m_heap), Release(m_queue), Release(m_device);
    }

    std::string Name() const override { return "metal: " + m_deviceName; }

    // ---- compiled programs kept between runs (MTLBinaryArchive): pipelines made once are found in the archive the
    // next time instead of compiled for the GPU again (the first-use hitches: 150-542 ms on the CI Macs).
    std::string ProgramCacheKey() const override {
        if (!ArchivesSupported()) { return {}; }
        std::string key = "metal-" + m_deviceName + "-" + Utf8(Send(SendClass("NSProcessInfo", "processInfo"), "operatingSystemVersionString"));
        for (char& c : key) { if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') { c = '_'; } }
        return key; // (another GPU or macOS version: another file - the archive is only valid for the one it was made on)
    }
    bool LoadProgramCache(const ByteBuffer& bytes) override {
        if (!ArchivesSupported() || bytes.empty()) { return false; }
        const std::string path = ArchiveTempPath();
        if (std::FILE* f = OpenFileUtf8(path, "wb")) {
            const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
            std::fclose(f);
            if (!ok) { return false; }
        } else {
            return false;
        }
        Release(m_archive);
        m_archive = NewArchive(path);
        std::error_code ec;
        std::filesystem::remove(PathFromUtf8(path), ec);
        return m_archive != nullptr;
    }
    ByteBuffer SaveProgramCache() override {
        if (!m_archive) { return {}; }
        const std::string path = ArchiveTempPath();
        id error = nullptr;
        id url = SendClass("NSURL", "fileURLWithPath:", Str(path.c_str()));
        if (!Send<bool, id, id*>(m_archive, "serializeToURL:error:", url, &error)) {
            // (seen on the CI Macs: "Failed to generate machO" - the archive is then of no use: stop filling it, and
            // pipelines compile as before. Info, not a warning: nothing is wrong with the frame.)
            LogPrintf(LogLevel::Info, "[metal] binary archive not saved (%s): pipelines are compiled at first use as before\n", Describe(error).c_str());
            Release(m_archive);
            m_archiveFailed = true;
            return {};
        }
        std::string data;
        ReadFileUtf8(path, data);
        std::error_code ec;
        std::filesystem::remove(PathFromUtf8(path), ec);
        ByteBuffer out(data.size());
        std::memcpy(out.data(), data.data(), data.size());
        return out;
    }
    std::uint64_t ProgramsCompiled() const override { return m_archived; }
    GpuCapabilities Capabilities() const override {
        GpuCapabilities c;
        c.device = m_deviceName;
        auto family = [&](NSUInteger f) { return Send<bool, NSUInteger>(m_device, "supportsFamily:", f); };
        constexpr NSUInteger kApple7 = 1007, kApple9 = 1009, kMetal3 = 5001;
        c.subgroupSize = 32, c.float16 = true, c.int64 = true, c.fragmentStores = true;
        c.fragmentInterlock = Send<bool>(m_device, "areRasterOrderGroupsSupported"); // (raster order groups: Apple GPUs)
        c.textureBC7 = m_nativeSupported && Send<bool, SEL>(m_device, "respondsToSelector:", sel_registerName("supportsBCTextureCompression")) &&
                       Send<bool>(m_device, "supportsBCTextureCompression") && !std::getenv("MACRO_GFX_NO_BC7"); // (Apple silicon Macs)
        c.matrixUnits = family(kApple7);                                  // simdgroup_matrix (M1 and later)
        c.tensorOps = TensorOpsAvailable();                               // Metal 4 tensor ops (macOS 26+: a probe kernel compiles)
        c.rayQuery = m_rayQuery; // (enabled: supportsRaytracing, Metal 3 argument buffers, MACRO_GFX_RAY_QUERY not 0)
        c.meshShaders = family(kMetal3);
        c.atomics64 = family(kApple9);                                    // 64-bit atomic min/max (M3 and later)
        c.bindless = m_nativeSupported;
        c.videoDecode = c.videoEncode = true;                             // VideoToolbox (Apple silicon)
        c.maxBufferBytes = Send<NSUInteger>(m_device, "maxBufferLength");
        c.maxTextureSize = 16384;
        return c;
    }
    void ReleaseTexture(const std::string& name) override {
        if (!m_heapState.textures.contains(name)) { return; }
        FinishAll(); // frames in flight may still read it
        const std::uint32_t native = gfx::ReleaseTexture(m_heapState, name);
        if (native < m_native.size() && m_native[native].texture) {
            NativeTexture& n = m_native[native];
            std::erase(m_nativeResident, n.texture);
            static_cast<std::uint64_t*>(Send<void*>(m_textureTable, "contents"))[native] = 0;
            Release(n.texture);
            n = {};
        }
    }
    void ReleaseMesh(std::uint64_t key) override { gfx::ReleaseMesh(m_heapState, key); }
    bool TextureResident(const std::string& name, std::uint64_t version) const override {
        const auto it = m_heapState.textures.find(name);
        return it != m_heapState.textures.end() && it->second.loaded && it->second.version == version;
    }
    bool SupportsStorage() const override { return true; }
    bool SupportsRayQuery() const override { return m_rayQuery; }

    bool Init(std::string& error) {
        m_device = MTLCreateSystemDefaultDevice();
        if (!m_device) { error = "no Metal device"; return false; }
        m_deviceName = Utf8(Send(m_device, "name"));
        m_queue = Send(m_device, "newCommandQueue");
        m_maxHeapBytes = Send<NSUInteger>(m_device, "maxBufferLength");
        InitCounters();
        m_pack = ComputePipeline(kMslPack);
        if (!m_pack) { error = "the Metal shader compiler rejected the built-in shaders"; return false; }
        // Native textures (TextureMode::Filtered): Metal 3 argument buffers, written as gpuResourceIDs.
        const char* off = std::getenv("MACRO_GFX_NATIVE_TEXTURES"); // "0": Exact everywhere (A/B comparisons)
        m_nativeSupported = Send<bool, NSUInteger>(m_device, "supportsFamily:", kGpuFamilyMetal3) && !(off && off[0] == '0');
        if (m_nativeSupported) {
            m_textureTable = Send<id, NSUInteger, NSUInteger>(m_device, "newBufferWithLength:options:", kNativeTextureSlots * 8, kResourceShared);
            m_nativeSupported = m_textureTable != nullptr;
            { // ray queries: Metal ray tracing + gpuResourceID argument buffers (the same Metal 3 layout)
                const char* rayOff = std::getenv("MACRO_GFX_RAY_QUERY");
                m_rayQuery = Send<bool>(m_device, "supportsRaytracing") && !(rayOff && rayOff[0] == '0');
            }
        }
        m_heapState.nativeTextures = m_nativeSupported;
        return true;
    }

    bool AttachWindow(const NativeWindow& window, PresentMode mode, std::string& error) override {
        if (window.system != NativeWindow::System::Cocoa || !window.window) { error = "Metal presents to Cocoa views (NSView) only"; return false; }
        id view = static_cast<id>(window.window);
        m_view = view;
        Release(m_layer);
        m_layer = Send(SendClass("CAMetalLayer", "layer"), "retain");
        Send<void, id>(m_layer, "setDevice:", m_device);
        Send<void, bool>(m_layer, "setFramebufferOnly:", true);
        Send<void, bool>(m_layer, "setDisplaySyncEnabled:", mode == PresentMode::VSync); // off: present at once (may tear)
        // A layer-hosting view: set the layer first, then ask for layer backing.
        Send<void, id>(view, "setLayer:", m_layer);
        Send<void, bool>(view, "setWantsLayer:", true);
        id nsWindow = Send(view, "window");
        Send<void, double>(m_layer, "setContentsScale:", nsWindow ? Send<double>(nsWindow, "backingScaleFactor") : 1.0);
        ResizeWindow(window.width, window.height);
        ConfigureLayer();
        return m_present != nullptr || (error = "present shader failed to compile", false);
    }

    /// The drawable's format: sRGB 8-bit (the GPU encodes linear -> sRGB as it writes - free, where a pow() per
    /// channel in the present shader cost as much as all the drawing on the M5), or with HDR asked for and an EDR
    /// screen, RGBA16Float in extended linear sRGB (1.0 = SDR white, brighter up to the screen's headroom).
    void ConfigureLayer() {
        if (!m_layer) { return; }
        id nsWindow = m_view ? Send(m_view, "window") : nullptr;
        id screen = nsWindow ? Send(nsWindow, "screen") : nullptr;
        const double potential = screen && Send<bool, SEL>(screen, "respondsToSelector:", sel_registerName("maximumPotentialExtendedDynamicRangeColorComponentValue"))
                                     ? Send<double>(screen, "maximumPotentialExtendedDynamicRangeColorComponentValue") : 1.0;
        const bool hdr = m_wantHdr && potential > 1.0;
        const NSUInteger format = hdr ? kRGBA16Float : kBGRA8Unorm_sRGB;
        Send<void, NSUInteger>(m_layer, "setPixelFormat:", format);
        Send<void, bool>(m_layer, "setWantsExtendedDynamicRangeContent:", hdr);
        void* space = hdr ? CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB) : nullptr;
        Send<void, void*>(m_layer, "setColorspace:", space);
        if (space) { CGColorSpaceRelease(space); }
        m_display = hdr ? DisplayOutput{DisplayEncoding::ExtendedLinear, 1.0f, m_paperWhiteNits, float(potential)} : DisplayOutput{};
        if (format != m_presentFormat || !m_present) {
            Release(m_present), Release(m_presentTexture);
            m_present = RenderPipeline(std::string("#define LINEAR_OUT 1\n") + kMslPresent, format, 0);
            m_presentTexture = RenderPipeline(std::string("#define LINEAR_OUT 1\n") + kMslPresentTexture, format, 0);
            m_presentFormat = format;
        }
    }
    void RequestHdr(bool on, float paperWhiteNits, float) override { m_wantHdr = on, m_paperWhiteNits = paperWhiteNits, ConfigureLayer(); }
    DisplayOutput Display() const override { return m_display; }

    void ResizeWindow(std::uint32_t width, std::uint32_t height) override {
        if (m_layer && width && height) { Send<void, CGSizeD>(m_layer, "setDrawableSize:", CGSizeD{double(width), double(height)}); }
    }

    void Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) override {
        void* pool = objc_autoreleasePoolPush(); // Metal hands out autoreleased objects (command buffers, encoders, drawables)
        ExecuteFrame(plan, frame, out);
        objc_autoreleasePoolPop(pool);
    }

private:
    static constexpr std::uint32_t kFramesInFlight = 2;
    struct Later {
        std::function<void(ImageData&&)> done;
        std::uint64_t offset = 0;
        ImageDesc desc{};
    };
    struct Slot {
        id commands = nullptr; // retained while in flight
        id upload = nullptr, readback = nullptr;
        NSUInteger uploadBytes = 0, readbackBytes = 0;
        id indirect = nullptr;     // draw arguments of GPU-counted mesh passes (written here, instance counts copied in)
        NSUInteger indirectBytes = 0;
        std::vector<Later> later;
        std::vector<std::pair<std::string, id>> profiled; ///< MACRO_GPU_PROFILE: committed per-step command buffers
        // GPU timestamps at the start and end of every pass (counter sample buffer), resolved when the frame is done.
        id samples = nullptr;
        NSUInteger samplesUsed = 0;
        std::vector<std::pair<std::string, NSUInteger>> sampleNames; ///< pass name, index of its start sample
        std::uint64_t cpuAtCommit = 0, gpuAtCommit = 0;              ///< sampleTimestamps: GPU ticks -> time
        std::chrono::steady_clock::time_point submitted{};
    };

    void ExecuteFrame(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) {
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        const auto tStart = std::chrono::steady_clock::now();
        Slot& slot = m_slots[m_frameNumber++ % kFramesInFlight];
        Finish(slot); // the frame that used this slot two frames ago
        const auto tSlot = std::chrono::steady_clock::now();
        const auto& nodes = frame.Nodes();
        // Acceleration structures (FrameBuilder::AccelerationStructure) before the layout stages their handles
        for (const Step& s : plan.steps) {
            if (s.kind != StepKind::Storage || !nodes[s.node].accelHandle) { continue; }
            if (!m_rayQuery || !PrepareRayScene(s.history, nodes[s.node])) {
                LogPrintf(LogLevel::Warning, "[metal] cannot build the acceleration structure '%s': frame skipped\n", s.history.c_str());
                return;
            }
        }
        const bool toWindow = m_layer != nullptr;
        const HeapFrame layout = LayoutHeapFrame(plan, frame, m_heapState, !toWindow);
        out.texturesUploaded = layout.texturesUploaded;
        if (!GrowHeap(layout.heapBytes)) { AbandonHeapFrame(m_heapState, layout); return; }

        // This slot's staging (frame data) and readback buffers; its previous frame has finished.
        const NSUInteger uploadBytes = NSUInteger(UploadWords(layout)) * 4;
        if (!Ensure(slot.upload, slot.uploadBytes, std::max<NSUInteger>(uploadBytes, 16), kResourceShared | kResourceWriteCombined)) {
            LogPrintf(LogLevel::Warning, "[metal] cannot allocate %lu bytes of upload buffer: frame skipped\n", (unsigned long)uploadBytes);
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        std::vector<HeapCopy> uploadCopies, textureCopies;
        if (uploadBytes) { WriteUploads(layout, static_cast<std::uint32_t*>(Send<void*>(slot.upload, "contents")), uploadCopies, &textureCopies); }
        for (const HeapBulk& b : layout.bulk) { // native textures new or resized
            if (b.texture == ~0u || (b.texture < m_native.size() && m_native[b.texture].texture && m_native[b.texture].desc == b.desc)) { continue; }
            if (!CreateNative(b.texture, b.desc)) { LogPrintf(LogLevel::Warning, "[metal] cannot allocate a %ux%u texture: frame skipped\n", b.desc.width, b.desc.height); AbandonHeapFrame(m_heapState, layout); return; }
        }
        if (!Ensure(slot.readback, slot.readbackBytes, std::max<NSUInteger>(NSUInteger(layout.readBytes), 16), kResourceShared)) {
            LogPrintf(LogLevel::Warning, "[metal] cannot allocate %llu bytes of readback buffer: frame skipped\n", (unsigned long long)layout.readBytes);
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        // GPU-counted mesh passes (MeshPass::countBuffer) draw indirectly: room for every draw's arguments (5 words).
        NSUInteger indirectNeed = 16, indirectUsed = 0;
        for (const Step& s : plan.steps) {
            const FrameNode& node = nodes[s.node];
            if (s.kind == StepKind::Raster && node.mesh && node.countBuffer >= 0) { indirectNeed += NSUInteger(node.draws.size()) * 20; }
        }
        if (!Ensure(slot.indirect, slot.indirectBytes, indirectNeed, kResourceShared)) {
            LogPrintf(LogLevel::Warning, "[metal] cannot allocate the indirect argument buffer: frame skipped\n");
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        // Render targets and depth buffers before anything is recorded: a missing one skips the frame here (nothing
        // half-encoded), instead of a render pass on a nil attachment.
        for (const Step& s : plan.steps) {
            if (s.kind != StepKind::Raster) { continue; }
            const FrameNode& node = nodes[s.node];
            std::uint32_t targetFormat = FormatCode(s.desc.format);
            if (targetFormat == 3 && node.blend != Blend::Opaque) { targetFormat = 2; }
            bool ok = Target(s.desc.width, s.desc.height, targetFormat) != nullptr;
            if (node.mesh) { ok = ok && DepthTarget(node.depthName + "," + std::to_string(s.desc.width) + "," + std::to_string(s.desc.height), s.desc.width, s.desc.height) != nullptr; }
            if (!ok) {
                LogPrintf(LogLevel::Warning, "[metal] cannot allocate a %ux%u render target for '%s': frame skipped\n", s.desc.width, s.desc.height, node.name.c_str());
                AbandonHeapFrame(m_heapState, layout);
            return;
            }
        }

        id cb = Send(Send(m_queue, "commandBuffer"), "retain");
        std::string passName = "upload frame data"; // the step the next pass belongs to (GPU timestamps)
        auto blit = [&] { return BlitEncoder(cb, slot, passName); };
        auto copy = [&](id src, std::uint64_t srcBytes, id dst, std::uint64_t dstBytes, std::uint64_t bytes) {
            if (bytes == 0) { return; }
            id e = blit();
            Send<void, id, NSUInteger, id, NSUInteger, NSUInteger>(e, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", src, srcBytes, dst, dstBytes, bytes);
            Send<void>(e, "endEncoding");
        };
        auto heapCopy = [&](std::uint32_t srcWords, std::uint32_t dstWords, std::uint32_t words) {
            copy(m_heap, std::uint64_t(srcWords) * 4, m_heap, std::uint64_t(dstWords) * 4, std::uint64_t(words) * 4);
        };
        // Runs of independent kernels share one concurrent compute encoder, with a memory barrier only where a kernel
        // touches what an earlier one in the run wrote (Barriers.hpp) - instead of an encoder each, which Metal
        // serialises on the (tracked) heap. Not while timing steps (one encoder each carries the samples).
        id runEncoder = nullptr;
        BarrierTracker barriers;
        const bool runs = !barriers.Full() && !m_profiling && !slot.samples;
        auto endRun = [&] {
            if (runEncoder) { Send<void>(runEncoder, "endEncoding"), runEncoder = nullptr; }
            barriers.Reset();
        };
        auto dispatch = [&](id pipeline, Root root, std::uint32_t width, std::uint32_t height, id texture, bool group64 = false, bool inRun = false) {
            if (inRun && !runEncoder) { runEncoder = Send<id, NSUInteger>(cb, "computeCommandEncoderWithDispatchType:", 1); } // MTLDispatchTypeConcurrent
            id e = inRun ? runEncoder : ComputeEncoder(cb, slot, passName);
            Send<void, id>(e, "setComputePipelineState:", pipeline);
            Send<void, id, NSUInteger, NSUInteger>(e, "setBuffer:offset:atIndex:", m_heap, 0, 0);
            Send<void, const void*, NSUInteger, NSUInteger>(e, "setBytes:length:atIndex:", &root, sizeof(root), 1);
            if (!m_nativeResident.empty()) { // native textures: the handle table, and the textures resident
                Send<void, id, NSUInteger, NSUInteger>(e, "setBuffer:offset:atIndex:", m_textureTable, 0, 2);
                Send<void, const id*, NSUInteger, NSUInteger>(e, "useResources:count:usage:", m_nativeResident.data(), m_nativeResident.size(), kResourceUsageRead);
            }
            if (!m_rayResident.empty()) { // ray tracing: the acceleration-structure table, and the structures resident
                Send<void, id, NSUInteger, NSUInteger>(e, "setBuffer:offset:atIndex:", m_rayTable, 0, 3);
                Send<void, const id*, NSUInteger, NSUInteger>(e, "useResources:count:usage:", m_rayResident.data(), m_rayResident.size(), kResourceUsageRead);
            }
            if (texture) { Send<void, id, NSUInteger>(e, "setTexture:atIndex:", texture, 0); }
            if (group64 || height == 1) { // (KernelContext::Shared: groups of 64 along x; 1-D work: 8x8 groups would leave 7 of 8 threads idle and split subgroups)
                // (Metal takes up to 2^32-1 groups per dimension: no grid limit concerns here)
                Send<void, MTLSize, MTLSize>(e, "dispatchThreadgroups:threadsPerThreadgroup:", MTLSize{(width + 63) / 64, height, 1}, MTLSize{64, 1, 1});
            } else {
                Send<void, MTLSize, MTLSize>(e, "dispatchThreadgroups:threadsPerThreadgroup:", MTLSize{(width + 7) / 8, (height + 7) / 8, 1}, MTLSize{8, 8, 1});
            }
            if (!inRun) { Send<void>(e, "endEncoding"); }
        };
        auto bindHeap = [&](id e, const Root& root) { // render encoders: both stages read the heap and the root
            Send<void, id, NSUInteger, NSUInteger>(e, "setVertexBuffer:offset:atIndex:", m_heap, 0, 0);
            Send<void, const void*, NSUInteger, NSUInteger>(e, "setVertexBytes:length:atIndex:", &root, sizeof(root), 1);
            Send<void, id, NSUInteger, NSUInteger>(e, "setFragmentBuffer:offset:atIndex:", m_heap, 0, 0);
            Send<void, const void*, NSUInteger, NSUInteger>(e, "setFragmentBytes:length:atIndex:", &root, sizeof(root), 1);
            if (!m_nativeResident.empty()) { // native textures: the handle table, and the textures resident
                Send<void, id, NSUInteger, NSUInteger>(e, "setFragmentBuffer:offset:atIndex:", m_textureTable, 0, 2);
                Send<void, const id*, NSUInteger, NSUInteger, NSUInteger>(e, "useResources:count:usage:stages:", m_nativeResident.data(), m_nativeResident.size(),
                                                                         kResourceUsageRead, kRenderStageFragment);
            }
        };
        auto draw = [&](id e, NSUInteger vertices) {
            Send<void, NSUInteger, NSUInteger, NSUInteger>(e, "drawPrimitives:vertexStart:vertexCount:", kTriangle, 0, vertices);
        };

        id openPass = nullptr; // a render encoder kept open across a chain of layered draws
        // MACRO_GPU_PROFILE: each step in its own command buffer, so the GPU's start/end times give its cost (Finish
        // reads them). Splits only between passes - a chain of layered draws stays one pass, timed as its last step.
        auto split = [&](std::string name) {
            if (!m_profiling || openPass) { return; }
            Send<void>(cb, "commit");
            slot.profiled.push_back({std::move(name), cb});
            cb = Send(Send(m_queue, "commandBuffer"), "retain");
        };
        for (const HeapCopy& c : uploadCopies) { copy(slot.upload, std::uint64_t(c.from) * 4, m_heap, std::uint64_t(c.to) * 4, std::uint64_t(c.words) * 4); }
        for (const HeapCopy& c : textureCopies) { // level 0 from the upload buffer, then the mipmaps
            const NativeTexture& n = m_native[c.to];
            if (IsCompressed(n.desc.format)) { // BC7: every level given as blocks (CompressedWords), copied one by one
                id e = blit();
                NSUInteger at = NSUInteger(c.from) * 4;
                std::uint32_t w = n.desc.width, h = n.desc.height;
                for (NSUInteger level = 0;; ++level) {
                    const NSUInteger rowBytes = NSUInteger((w + 3) / 4) * 16, levelBytes = rowBytes * ((h + 3) / 4);
                    Send<void, id, NSUInteger, NSUInteger, NSUInteger, MTLSize, id, NSUInteger, NSUInteger, MTLOrigin>(e,
                        "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:",
                        slot.upload, at, rowBytes, levelBytes, MTLSize{w, h, 1}, n.texture, 0, level, MTLOrigin{0, 0, 0});
                    at += levelBytes;
                    if (w == 1 && h == 1) { break; }
                    w = std::max(w / 2, 1u), h = std::max(h / 2, 1u);
                }
                Send<void>(e, "endEncoding");
                continue;
            }
            id e = blit();
            Send<void, id, NSUInteger, NSUInteger, NSUInteger, MTLSize, id, NSUInteger, NSUInteger, MTLOrigin>(e,
                "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:",
                slot.upload, NSUInteger(c.from) * 4, NSUInteger(n.desc.width) * 4, NSUInteger(n.desc.width) * n.desc.height * 4, MTLSize{n.desc.width, n.desc.height, 1},
                n.texture, 0, 0, MTLOrigin{0, 0, 0});
            Send<void, id>(e, "generateMipmapsForTexture:", n.texture);
            Send<void>(e, "endEncoding");
        }
        for (const HeapCopy& c : layout.uploads) { heapCopy(c.from, c.to, c.words); } // kept meshes
        split("upload frame data");
        auto& histories = m_heapState.histories;
        std::vector<std::pair<std::size_t, std::uint32_t>> commits;
        std::vector<std::size_t> reads;
        id presentFrom = nullptr; // the render target the window is presented from (no copy into the heap)
        for (std::size_t i = 0; i < plan.steps.size(); ++i) {
            const Step& s = plan.steps[i];
            const FrameNode& node = nodes[s.node];
            passName = s.name;
            const bool blitCopy = nodes[s.node].copyWords && s.storage == 2; // (CopyStorage)
            const bool inRun = runs && !blitCopy && barriers.Describe(plan, s, layout.slotOffset, false);
            if (!inRun) {
                endRun();
            } else if (runEncoder && barriers.Hazard()) {
                Send<void, NSUInteger>(runEncoder, "memoryBarrierWithScope:", 3); // MTLBarrierScopeBuffers | Textures
                barriers.Reset();
            }
            if (inRun) { barriers.Add(); }
            switch (s.kind) {
                case StepKind::Upload: heapCopy(layout.Root(i), layout.slotOffset[s.output], ImageWords(s.desc)); break;
                case StepKind::Texture:
                    if (layout.stepData[i] != ~0u) { heapCopy(layout.Root(i), layout.slotOffset[s.output], ImageWords(s.desc)); }
                    break;
                case StepKind::HistoryLoad: {
                    const HeapHistory& h = histories[s.history];
                    if (h.valid && s.output < plan.historyOf.size() && !plan.historyOf[s.output].empty()) { break; } // read in place: nothing to copy
                    if (h.valid) {
                        heapCopy(h.offset, layout.slotOffset[s.output], ImageWords(s.desc));
                    } else {
                        id e = blit();
                        Send<void, id, NSRange, unsigned char>(e, "fillBuffer:range:value:", m_heap,
                                                                 NSRange{NSUInteger(layout.slotOffset[s.output]) * 4, NSUInteger(Align4(ImageWords(s.desc))) * 4}, 0);
                        Send<void>(e, "endEncoding");
                    }
                    break;
                }
                case StepKind::HistoryStore: {
                    const std::uint32_t words = ImageWords(plan.buffers[s.inputs[0]]);
                    if (layout.pendingOffset[i] != ~0u) {
                        heapCopy(layout.slotOffset[s.inputs[0]], layout.pendingOffset[i], words);
                        commits.emplace_back(i, layout.pendingOffset[i]);
                    } else {
                        heapCopy(layout.slotOffset[s.inputs[0]], histories[s.history].offset, words);
                    }
                    histories[s.history].valid = true;
                    break;
                }
                case StepKind::Storage: break; // its data went with the frame's uploads
                case StepKind::Kernel: case StepKind::Compute:
                    if (const std::uint32_t words = nodes[s.node].copyWords; words && s.storage == 2) { // CopyStorage: a blit
                        heapCopy(layout.slotOffset[s.inputs[s.inputs.size() - 2]], layout.slotOffset[s.inputs.back()], words);
                        break;
                    }
                    dispatch(Kernel(s, plan, NativeInputMask(layout, s, s.inputs.size() - s.storage)), {layout.Root(i)}, s.desc.width, s.desc.height, nullptr, s.kind == StepKind::Compute && s.kernel.sharedWords > 0, inRun); break;
                case StepKind::Raster: {
                    // RGBA32F render targets are drawn in RGBA16F when blending (as on WebGPU: not every GPU blends 32-bit floats).
                    std::uint32_t targetFormat = FormatCode(s.desc.format);
                    if (targetFormat == 3 && node.blend != Blend::Opaque) { targetFormat = 2; }
                    const int blend = node.blend == Blend::Opaque ? 0 : node.blend == Blend::Alpha ? 1 : node.blend == Blend::Multiply ? 3 : 2;
                    id pipeline = node.program ? ProgramPipeline(s, plan, node, targetFormat, blend, NativeInputMask(layout, s, s.inputs.size() - (node.hasBase ? 1 : 0))) : FixedRaster(targetFormat, blend);
                    if (node.mesh) { // own render pass with a depth attachment; one draw per mesh (record = instance id)
                        // Consecutive passes of one view (same target, same depth) share ONE render pass: no reload of
                        // the base, no copy back to the heap and no depth store/load between them (tile memory stays).
                        const bool continues = i > 0 && RasterChainsToNext(plan, frame, i - 1, true), chainsOn = RasterChainsToNext(plan, frame, i, true);
                        id target = Target(s.desc.width, s.desc.height, targetFormat);
                        // Depth buffers by name and size (unnamed: not kept); a named one is loaded unless the pass clears it.
                        const std::string depthKey = node.depthName + "," + std::to_string(s.desc.width) + "," + std::to_string(s.desc.height);
                        const bool loadDepth = !node.clearDepth && !node.depthName.empty() && m_depthInitialised.contains(depthKey);
                        if (!node.depthName.empty() && DepthTarget(depthKey, s.desc.width, s.desc.height)) { m_depthInitialised.insert(depthKey); } // (exists: checked before recording)
                        // Counted pass starting its own render pass: each draw's instance count copied into its arguments
                        // (a blit before the pass; a pass that continues an open one keeps the plain draw).
                        std::vector<NSUInteger> indirectAt;
                        if (node.countBuffer >= 0 && !continues && s.storage > std::uint32_t(node.countBuffer)) {
                            const std::uint32_t countSlot = s.inputs[s.inputs.size() - (node.hasBase ? 1 : 0) - s.storage + std::uint32_t(node.countBuffer)];
                            auto* base = static_cast<std::uint8_t*>(Send<void*>(slot.indirect, "contents"));
                            id be = nullptr;
                            indirectAt.assign(node.draws.size(), ~NSUInteger(0));
                            for (std::size_t d = 0; d < node.draws.size(); ++d) {
                                const MeshDraw& md = node.draws[d];
                                if (md.vertexCount == 0 || md.instances == 0 || indirectUsed + 20 > slot.indirectBytes) { continue; }
                                auto* w = reinterpret_cast<std::uint32_t*>(base + indirectUsed);
                                if (layout.meshIndex[i][d] != ~0u) { w[0] = md.vertexCount, w[1] = 0, w[2] = 0, w[3] = layout.meshFirst[i][d], w[4] = std::uint32_t(d) << 16; } // (indexCount, instanceCount, indexStart, baseVertex, baseInstance)
                                else { w[0] = md.vertexCount, w[1] = 0, w[2] = layout.meshFirst[i][d], w[3] = std::uint32_t(d) << 16; } // (vertexCount, instanceCount, vertexStart, baseInstance)
                                if (!be) { be = blit(); }
                                Send<void, id, NSUInteger, id, NSUInteger, NSUInteger>(be, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", m_heap,
                                                                                    NSUInteger(layout.slotOffset[countSlot] + md.countWord) * 4, slot.indirect, indirectUsed + 4, 4);
                                indirectAt[d] = indirectUsed, indirectUsed += 20;
                            }
                            if (be) { Send<void>(be, "endEncoding"); }
                        }
                        id e = continues ? openPass : nullptr;
                        if (!e) {
                            id pass = SendClass("MTLRenderPassDescriptor", "renderPassDescriptor");
                            id attachment = Send<id, NSUInteger>(Send(pass, "colorAttachments"), "objectAtIndexedSubscript:", 0);
                            Send<void, id>(attachment, "setTexture:", target);
                            Send<void, NSUInteger>(attachment, "setLoadAction:", kLoadClear);
                            Send<void, NSUInteger>(attachment, "setStoreAction:", kStoreStore);
                            Send<void, MTLClearColor>(attachment, "setClearColor:", MTLClearColor{node.clear[0], node.clear[1], node.clear[2], node.clear[3]});
                            id depth = Send(pass, "depthAttachment");
                            Send<void, id>(depth, "setTexture:", DepthTarget(depthKey, s.desc.width, s.desc.height));
                            Send<void, NSUInteger>(depth, "setLoadAction:", loadDepth ? kLoadLoad : kLoadClear);
                            Send<void, NSUInteger>(depth, "setStoreAction:", kStoreStore);
                            Send<void, double>(depth, "setClearDepth:", 1.0);
                            SampleRenderPass(pass, slot, chainsOn ? "3D passes from " + s.name + " on (one pass)" : s.name);
                            e = Send<id, id>(cb, "renderCommandEncoderWithDescriptor:", pass);
                        }
                        if (node.hasBase && !continues) { // the target starts as the base image (no depth test or write)
                            Send<void, id>(e, "setRenderPipelineState:", LoadPipeline(targetFormat, true));
                            Send<void, id>(e, "setDepthStencilState:", DepthState(false, false));
                            bindHeap(e, {layout.slotOffset[s.inputs.back()], s.desc.width, s.desc.height, FormatCode(s.desc.format)});
                            draw(e, 3);
                        }
                        if (pipeline) {
                            Send<void, id>(e, "setRenderPipelineState:", pipeline);
                            Send<void, id>(e, "setDepthStencilState:", DepthState(node.depthTest, node.depthWrite));
                            // front faces wind clockwise in the framebuffer: MslEmitter negates y (as Vulkan's frontFace)
                            Send<void, NSUInteger>(e, "setCullMode:", node.cull == Cull::None ? kCullNone : node.cull == Cull::Back ? kCullBack : kCullFront);
                            Send<void, NSUInteger>(e, "setFrontFacingWinding:", kWindingClockwise);
                            bindHeap(e, {layout.Root(i)});
                            // MTLPrimitiveType: point 0, line 1, triangle 3
                            const NSUInteger prim = node.topology == Topology::Triangles ? kTriangle : node.topology == Topology::Lines ? 1 : 0;
                            for (std::size_t d = 0; d < node.draws.size(); ++d) {
                                const NSUInteger count = node.draws[d].vertexCount;
                                if (count == 0 || node.draws[d].instances == 0) { continue; }
                                const bool indirect = d < indirectAt.size() && indirectAt[d] != ~NSUInteger(0);
                                if (indirect && layout.meshIndex[i][d] != ~0u) {
                                    Send<void, NSUInteger, NSUInteger, id, NSUInteger, id, NSUInteger>(e, "drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:indirectBufferOffset:",
                                                                                                prim, 1, m_heap, NSUInteger(layout.meshIndex[i][d]) * 4, slot.indirect, indirectAt[d]);
                                    continue;
                                }
                                if (indirect) {
                                    Send<void, NSUInteger, id, NSUInteger>(e, "drawPrimitives:indirectBuffer:indirectBufferOffset:", prim, slot.indirect, indirectAt[d]);
                                    continue;
                                }
                                if (layout.meshIndex[i][d] != ~0u) { // indexed: the heap is the index buffer (MTLIndexTypeUInt32 = 1)
                                    Send<void, NSUInteger, NSUInteger, NSUInteger, id, NSUInteger, NSUInteger, long, NSUInteger>(
                                        e, "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:baseVertex:baseInstance:", prim, count, 1,
                                        m_heap, NSUInteger(layout.meshIndex[i][d]) * 4, NSUInteger(node.draws[d].instances), long(layout.meshFirst[i][d]), NSUInteger(d) << 16);
                                } else {
                                    Send<void, NSUInteger, NSUInteger, NSUInteger, NSUInteger, NSUInteger>(
                                        e, "drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:", prim, NSUInteger(layout.meshFirst[i][d]), count,
                                        NSUInteger(node.draws[d].instances), NSUInteger(d) << 16); // (instance = draw << 16 | copy)
                                }
                            }
                        }
                        if (chainsOn) { openPass = e; break; } // the next pass continues in this one
                        openPass = nullptr;
                        Send<void>(e, "endEncoding");
                        dispatch(m_pack, {layout.slotOffset[s.output], s.desc.width, s.desc.height, FormatCode(s.desc.format)}, s.desc.width, s.desc.height, target);
                        break;
                    }
                    const NSUInteger vertices = node.RasterVertexCount();
                    // Layered drawing keeps the render target from one draw to the next (HeapLayout.hpp).
                    const bool continues = i > 0 && RasterChainsToNext(plan, frame, i - 1), chainsOn = RasterChainsToNext(plan, frame, i);
                    // Layered draws share ONE render pass: Apple GPUs keep the target in tile memory for the whole chain
                    // and write it out once, instead of loading and storing it around every draw.
                    id target = Target(s.desc.width, s.desc.height, targetFormat);
                    id e = continues ? openPass : nullptr;
                    if (!e) {
                        id pass = SendClass("MTLRenderPassDescriptor", "renderPassDescriptor");
                        id attachment = Send<id, NSUInteger>(Send(pass, "colorAttachments"), "objectAtIndexedSubscript:", 0);
                        Send<void, id>(attachment, "setTexture:", target);
                        Send<void, NSUInteger>(attachment, "setLoadAction:", continues ? kLoadLoad : kLoadClear);
                        Send<void, NSUInteger>(attachment, "setStoreAction:", kStoreStore);
                        Send<void, MTLClearColor>(attachment, "setClearColor:", MTLClearColor{node.clear[0], node.clear[1], node.clear[2], node.clear[3]});
                        SampleRenderPass(pass, slot, chainsOn ? "draws from " + s.name + " on (one pass)" : s.name);
                        e = Send<id, id>(cb, "renderCommandEncoderWithDescriptor:", pass);
                    }
                    if (node.program && node.hasBase && !continues) { // the target starts as the base image
                        Send<void, id>(e, "setRenderPipelineState:", LoadPipeline(targetFormat));
                        bindHeap(e, {layout.slotOffset[s.inputs.back()], s.desc.width, s.desc.height, FormatCode(s.desc.format)});
                        draw(e, 3);
                    }
                    if (vertices >= 3 && pipeline) {
                        MTLScissorRect clip{0, 0, s.desc.width, s.desc.height}; // pixel y = row here (top-down rows)
                        if (node.Scissored()) {
                            const int x0 = std::clamp(node.scissor[0], 0, int(s.desc.width)), y0 = std::clamp(node.scissor[1], 0, int(s.desc.height));
                            const int x1 = std::clamp(node.scissor[2], x0, int(s.desc.width)), y1 = std::clamp(node.scissor[3], y0, int(s.desc.height));
                            clip = {NSUInteger(x0), NSUInteger(y0), NSUInteger(x1 - x0), NSUInteger(y1 - y0)};
                        }
                        Send<void, MTLScissorRect>(e, "setScissorRect:", clip);
                        Send<void, id>(e, "setRenderPipelineState:", pipeline);
                        bindHeap(e, {layout.Root(i)});
                        draw(e, vertices);
                    }
                    if (chainsOn) { openPass = e; break; } // the next draw continues in this pass
                    openPass = nullptr;
                    Send<void>(e, "endEncoding");
                    if (toWindow && m_presentTexture && RasterOnlyPresented(plan, i)) { presentFrom = target; break; } // skip the copy into the heap
                    if (!chainsOn) { dispatch(m_pack, {layout.slotOffset[s.output], s.desc.width, s.desc.height, FormatCode(s.desc.format)}, s.desc.width, s.desc.height, target); }
                    break;
                }
                case StepKind::Present:
                    if (toWindow) {
                        PresentToLayer(cb, slot, plan.buffers[s.inputs[0]], layout.slotOffset[s.inputs[0]], presentFrom);
                        break;
                    }
                    [[fallthrough]];
                case StepKind::Readback:
                    copy(m_heap, std::uint64_t(layout.slotOffset[s.inputs[0]]) * 4, slot.readback, layout.readOffset[i],
                         std::uint64_t(ImageWords(plan.buffers[s.inputs[0]])) * 4);
                    if (s.kind == StepKind::Readback && s.readback == kNone) {
                        slot.later.push_back({node.done, layout.readOffset[i], plan.buffers[s.inputs[0]]}); // no wait: Finish delivers it
                    } else {
                        reads.push_back(i);
                    }
                    break;
            }
            if (!inRun) { split(s.name); }
        }
        endRun();
        for (const auto& [step, pending] : commits) {
            const Step& s = plan.steps[step];
            heapCopy(pending, histories[s.history].offset, ImageWords(plan.buffers[s.inputs[0]]));
        }
        const auto t0 = std::chrono::steady_clock::now();
        if (slot.samples) { Send<void, std::uint64_t*, std::uint64_t*>(m_device, "sampleTimestamps:gpuTimestamp:", &slot.cpuAtCommit, &slot.gpuAtCommit); }
        Send<void>(cb, "commit");
        slot.commands = cb, slot.submitted = t0;
        const double commitMs = ms(t0, std::chrono::steady_clock::now());
        if (!reads.empty()) { Finish(slot); } // the CPU needs this frame's pixels now
        const auto tWaited = std::chrono::steady_clock::now();

        out.steps = m_gpuSteps; // with frames in flight: the newest frame the GPU has finished
        out.readbacks.assign(plan.readbacks, {});
        const auto* mapped = static_cast<const char*>(Send<void*>(slot.readback, "contents"));
        for (std::size_t i : reads) {
            const Step& s = plan.steps[i];
            const ImageDesc& d = plan.buffers[s.inputs[0]];
            ImageData img{d, std::vector<float>(std::size_t(d.width) * d.height * 4)};
            UnpackPixels(d.format, reinterpret_cast<const std::uint32_t*>(mapped + layout.readOffset[i]), std::size_t(d.width) * d.height, img.rgba.data());
            if (s.kind == StepKind::Present) {
                out.presented = std::move(img), out.havePresented = true;
            } else {
                out.readbacks[s.readback] = std::move(img);
            }
        }
        out.steps.push_back({"[cpu] wait for a free frame slot", ms(tStart, tSlot)});
        out.steps.push_back({"[cpu] layout, record", ms(tSlot, t0) - m_drawableWaitMs});
        if (toWindow) { out.steps.push_back({"[wait] next drawable (VSync)", m_drawableWaitMs}); }
        out.steps.push_back({"[cpu] commit", commitMs});
        m_drawableWaitMs = 0.0;
        if (!reads.empty()) { out.steps.push_back({"[cpu] wait for the GPU (readback)", ms(t0, tWaited)}); }
    }

    // ---- GPU timestamps per pass ---------------------------------------------------------------------------------
    // Apple GPUs sample counters at pass (stage) boundaries: one start and one end timestamp per encoder gives the
    // GPU time of every step without splitting the frame (MACRO_GPU_PROFILE's way). Skipped where unsupported.
    static constexpr NSUInteger kSamples = 1024; // per frame slot: 512 passes
    void InitCounters() {
        if (!Send<bool, SEL>(m_device, "respondsToSelector:", sel_registerName("supportsCounterSampling:")) ||
            !Send<bool, NSUInteger>(m_device, "supportsCounterSampling:", 0)) { // MTLCounterSamplingPointAtStageBoundary
            return;
        }
        id sets = Send(m_device, "counterSets"), timestamp = nullptr;
        for (NSUInteger i = 0, n = sets ? Send<NSUInteger>(sets, "count") : 0; i < n; ++i) {
            id set = Send<id, NSUInteger>(sets, "objectAtIndex:", i);
            if (Utf8(Send(set, "name")) == "timestamp") { timestamp = set; } // MTLCommonCounterSetTimestamp
        }
        if (!timestamp) { return; }
        id desc = Send(SendClass("MTLCounterSampleBufferDescriptor", "alloc"), "init");
        Send<void, id>(desc, "setCounterSet:", timestamp);
        Send<void, NSUInteger>(desc, "setStorageMode:", 0); // shared: resolved on the CPU
        Send<void, NSUInteger>(desc, "setSampleCount:", kSamples);
        for (Slot& slot : m_slots) {
            id error = nullptr;
            slot.samples = Send<id, id, id*>(m_device, "newCounterSampleBufferWithDescriptor:error:", desc, &error);
            if (!slot.samples) { LogPrintf(LogLevel::Warning, "[metal] no GPU timestamps: %s\n", Describe(error).c_str()); break; }
        }
        Release(desc);
    }
    /// Claims a start/end sample pair for a pass named `name`; kDontSample when out of samples or unsupported.
    NSUInteger ClaimSamples(Slot& slot, const std::string& name) {
        if (!slot.samples || slot.samplesUsed + 2 > kSamples) { return kDontSample; }
        const NSUInteger i = slot.samplesUsed;
        slot.samplesUsed += 2;
        slot.sampleNames.emplace_back(name, i);
        return i;
    }
    id Attachment0(id passDescriptor) { return Send<id, NSUInteger>(Send(passDescriptor, "sampleBufferAttachments"), "objectAtIndexedSubscript:", 0); }
    id BlitEncoder(id cb, Slot& slot, const std::string& name) {
        const NSUInteger i = ClaimSamples(slot, name);
        if (i == kDontSample) { return Send(cb, "blitCommandEncoder"); }
        id pass = SendClass("MTLBlitPassDescriptor", "blitPassDescriptor");
        id a = Attachment0(pass);
        Send<void, id>(a, "setSampleBuffer:", slot.samples);
        Send<void, NSUInteger>(a, "setStartOfEncoderSampleIndex:", i);
        Send<void, NSUInteger>(a, "setEndOfEncoderSampleIndex:", i + 1);
        return Send<id, id>(cb, "blitCommandEncoderWithDescriptor:", pass);
    }
    id ComputeEncoder(id cb, Slot& slot, const std::string& name) {
        const NSUInteger i = ClaimSamples(slot, name);
        if (i == kDontSample) { return Send(cb, "computeCommandEncoder"); }
        id pass = SendClass("MTLComputePassDescriptor", "computePassDescriptor");
        id a = Attachment0(pass);
        Send<void, id>(a, "setSampleBuffer:", slot.samples);
        Send<void, NSUInteger>(a, "setStartOfEncoderSampleIndex:", i);
        Send<void, NSUInteger>(a, "setEndOfEncoderSampleIndex:", i + 1);
        return Send<id, id>(cb, "computeCommandEncoderWithDescriptor:", pass);
    }
    /// Render passes: start of the vertex stage .. end of the fragment stage.
    void SampleRenderPass(id passDescriptor, Slot& slot, const std::string& name) {
        const NSUInteger i = ClaimSamples(slot, name);
        if (i == kDontSample) { return; }
        id a = Attachment0(passDescriptor);
        Send<void, id>(a, "setSampleBuffer:", slot.samples);
        Send<void, NSUInteger>(a, "setStartOfVertexSampleIndex:", i);
        Send<void, NSUInteger>(a, "setEndOfVertexSampleIndex:", kDontSample);
        Send<void, NSUInteger>(a, "setStartOfFragmentSampleIndex:", kDontSample);
        Send<void, NSUInteger>(a, "setEndOfFragmentSampleIndex:", i + 1);
    }
    /// After the slot's frame finished: GPU time per pass name, summed, as "[gpu] name".
    void ResolveSamples(Slot& slot) {
        if (!slot.samples || slot.samplesUsed == 0) { return; }
        std::uint64_t cpuNow = 0, gpuNow = 0;
        Send<void, std::uint64_t*, std::uint64_t*>(m_device, "sampleTimestamps:gpuTimestamp:", &cpuNow, &gpuNow);
        // GPU ticks -> ns from the two clocks sampled at commit and now. sampleTimestamps' CPU clock is in nanoseconds
        // (measured on an M5: scaling it by the mach timebase gave times 41.67x too long).
        const double nsPerGpuTick = gpuNow > slot.gpuAtCommit ? double(cpuNow - slot.cpuAtCommit) / double(gpuNow - slot.gpuAtCommit) : 1.0;
        id data = Send<id, NSRange>(slot.samples, "resolveCounterRange:", NSRange{0, slot.samplesUsed});
        const auto* ts = data ? static_cast<const std::uint64_t*>(Send<const void*>(data, "bytes")) : nullptr;
        if (ts) {
            std::vector<std::pair<std::string, double>> passes;
            for (const auto& [name, i] : slot.sampleNames) {
                const std::uint64_t a = ts[i], b = ts[i + 1];
                if (a == ~0ull || b == ~0ull || b < a) { continue; } // MTLCounterErrorValue / not sampled
                const double ms = double(b - a) * nsPerGpuTick / 1e6;
                auto it = std::find_if(passes.begin(), passes.end(), [&](const auto& p) { return p.first == name; });
                if (it == passes.end()) { passes.emplace_back(name, ms); } else { it->second += ms; }
            }
            for (auto& [name, ms] : passes) { m_gpuSteps.push_back({"[gpu] " + name, ms}); }
            if (!m_reportedTimings && !passes.empty()) {
                m_reportedTimings = true;
                LogPrintf(LogLevel::Warning, "[gfx] Metal GPU timestamps: on (%zu passes per frame)\n", passes.size());
            }
        }
        slot.samplesUsed = 0;
        slot.sampleNames.clear();
    }

    void PresentToLayer(id cb, Slot& slot, const ImageDesc& d, std::uint32_t offset, id fromTexture) {
        const auto t0 = std::chrono::steady_clock::now();
        id drawable = Send(m_layer, "nextDrawable"); // waits for a free drawable (this is where VSync paces the loop)
        m_drawableWaitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!drawable) { return; }
        id texture = Send(drawable, "texture");
        const double cw = double(Send<NSUInteger>(texture, "width")), ch = double(Send<NSUInteger>(texture, "height"));
        const double scale = std::min(cw / d.width, ch / d.height);
        const double vw = std::max(1.0, std::round(d.width * scale)), vh = std::max(1.0, std::round(d.height * scale));
        id pass = SendClass("MTLRenderPassDescriptor", "renderPassDescriptor");
        id attachment = Send<id, NSUInteger>(Send(pass, "colorAttachments"), "objectAtIndexedSubscript:", 0);
        Send<void, id>(attachment, "setTexture:", texture);
        Send<void, NSUInteger>(attachment, "setLoadAction:", kLoadClear);
        Send<void, NSUInteger>(attachment, "setStoreAction:", kStoreStore);
        Send<void, MTLClearColor>(attachment, "setClearColor:", MTLClearColor{0, 0, 0, 1});
        SampleRenderPass(pass, slot, "present to the window");
        id e = Send<id, id>(cb, "renderCommandEncoderWithDescriptor:", pass);
        Send<void, MTLViewport>(e, "setViewport:", MTLViewport{std::floor((cw - vw) / 2), std::floor((ch - vh) / 2), vw, vh, 0, 1});
        if (fromTexture) {
            Send<void, id>(e, "setRenderPipelineState:", m_presentTexture);
            Send<void, id, NSUInteger>(e, "setFragmentTexture:atIndex:", fromTexture, 0);
        } else {
            Send<void, id>(e, "setRenderPipelineState:", m_present);
            const Root root{offset, d.width, d.height, FormatCode(d.format)};
            Send<void, id, NSUInteger, NSUInteger>(e, "setFragmentBuffer:offset:atIndex:", m_heap, 0, 0);
            Send<void, const void*, NSUInteger, NSUInteger>(e, "setFragmentBytes:length:atIndex:", &root, sizeof(root), 1);
        }
        Send<void, NSUInteger, NSUInteger, NSUInteger>(e, "drawPrimitives:vertexStart:vertexCount:", kTriangle, 0, 3);
        Send<void>(e, "endEncoding");
        Send<void, id>(cb, "presentDrawable:", drawable);
    }

    /// Waits for the slot's frame, then delivers its ReadbackLater results and GPU time.
    void Finish(Slot& slot) {
        if (!slot.commands) { return; }
        Send<void>(slot.commands, "waitUntilCompleted");
        if (Send<NSUInteger>(slot.commands, "status") == 5) { // MTLCommandBufferStatusError
            LogPrintf(LogLevel::Warning, "[metal] frame failed: %s\n", Describe(Send(slot.commands, "error")).c_str());
        }
        const double gpu = Send<double>(slot.commands, "GPUEndTime") - Send<double>(slot.commands, "GPUStartTime");
        m_gpuSteps.assign(1, {"[gpu] whole frame (command buffer)", gpu * 1000.0});
        ResolveSamples(slot);
        if (!slot.profiled.empty()) {
            m_gpuSteps.clear();
            for (auto& [name, commands] : slot.profiled) {
                m_gpuSteps.push_back({"[gpu] " + name, (Send<double>(commands, "GPUEndTime") - Send<double>(commands, "GPUStartTime")) * 1000.0});
                Release(commands);
            }
            m_gpuSteps.push_back({"[gpu] last part", gpu * 1000.0});
            slot.profiled.clear();
        }
        Release(slot.commands);
        std::vector<Later> later = std::move(slot.later);
        slot.later.clear();
        const auto* mapped = static_cast<const char*>(Send<void*>(slot.readback, "contents"));
        for (Later& l : later) {
            ImageData img{l.desc, std::vector<float>(std::size_t(l.desc.width) * l.desc.height * 4)};
            UnpackPixels(l.desc.format, reinterpret_cast<const std::uint32_t*>(mapped + l.offset), std::size_t(l.desc.width) * l.desc.height, img.rgba.data());
            l.done(std::move(img));
        }
    }
    void FinishAll() {
        for (std::uint32_t k = 0; k < kFramesInFlight; ++k) { Finish(m_slots[(m_frameNumber + k) % kFramesInFlight]); }
    }

    bool GrowHeap(std::uint64_t needed) {
        if (needed <= m_heapBytes) { return true; }
        if (needed > m_maxHeapBytes) {
            LogPrintf(LogLevel::Warning, "[metal] frame needs %llu bytes of heap, the device allows %llu\n", (unsigned long long)needed, (unsigned long long)m_maxHeapBytes);
            return false;
        }
        FinishAll(); // nothing may still use the old heap
        const std::uint64_t size = std::min<std::uint64_t>(m_maxHeapBytes, std::max<std::uint64_t>(needed + needed / 2, 1u << 20)) & ~std::uint64_t(3);
        id heap = Send<id, NSUInteger, NSUInteger>(m_device, "newBufferWithLength:options:", NSUInteger(size), kResourcePrivate);
        if (!heap) { // keep the old heap (and what it holds); this frame is skipped
            LogPrintf(LogLevel::Warning, "[metal] cannot allocate a %llu-byte heap: frame skipped\n", (unsigned long long)size);
            return false;
        }
        const std::uint64_t keep = std::min<std::uint64_t>(m_heapBytes, std::uint64_t(m_heapState.persistentEnd) * 4);
        if (m_heap && keep > 0) { // histories and textures live at the start: carry them over
            id cb = Send(m_queue, "commandBuffer");
            id e = Send(cb, "blitCommandEncoder");
            Send<void, id, NSUInteger, id, NSUInteger, NSUInteger>(e, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", m_heap, 0, heap, 0, NSUInteger(keep));
            Send<void>(e, "endEncoding");
            Send<void>(cb, "commit");
            Send<void>(cb, "waitUntilCompleted");
        }
        Release(m_heap);
        m_heap = heap, m_heapBytes = size;
        return true;
    }

    /// false: no buffer (out of memory) - bytes is 0 so the next frame tries again; the caller skips its frame.
    bool Ensure(id& buffer, NSUInteger& bytes, NSUInteger needed, NSUInteger options) {
        // Room to spare when growing; a big one-off (a scene's textures) is not kept: shrunk when 4x too big.
        if (buffer && bytes >= needed && !(bytes > (NSUInteger(16) << 20) && bytes > needed * 4)) { return true; }
        Release(buffer);
        bytes = needed + (needed > (NSUInteger(64) << 20) ? 0 : needed / 2);
        buffer = Send<id, NSUInteger, NSUInteger>(m_device, "newBufferWithLength:options:", bytes, options);
        if (!buffer) { bytes = 0; }
        return buffer != nullptr;
    }

    id Target(std::uint32_t w, std::uint32_t h, std::uint32_t format) {
        id& t = m_targets[{w, h, format}];
        if (!t) {
            id desc = SendClass<id, NSUInteger, NSUInteger, NSUInteger, bool>("MTLTextureDescriptor", "texture2DDescriptorWithPixelFormat:width:height:mipmapped:",
                                                                             PixelFormat(format), w, h, false);
            Send<void, NSUInteger>(desc, "setUsage:", kUsageRenderTarget | kUsageShaderRead);
            Send<void, NSUInteger>(desc, "setStorageMode:", kStoragePrivate);
            t = Send<id, id>(m_device, "newTextureWithDescriptor:", desc);
        }
        return t;
    }

    /// A mesh pass's depth buffer ("name,w,h"; Depth32Float, private to the GPU).
    id DepthTarget(const std::string& key, std::uint32_t w, std::uint32_t h) {
        id& t = m_depthTargets[key];
        if (!t) {
            id desc = SendClass<id, NSUInteger, NSUInteger, NSUInteger, bool>("MTLTextureDescriptor", "texture2DDescriptorWithPixelFormat:width:height:mipmapped:",
                                                                             kDepth32Float, w, h, false);
            Send<void, NSUInteger>(desc, "setUsage:", kUsageRenderTarget);
            Send<void, NSUInteger>(desc, "setStorageMode:", kStoragePrivate);
            t = Send<id, id>(m_device, "newTextureWithDescriptor:", desc);
        }
        return t;
    }

    id DepthState(bool test, bool write) {
        id& d = m_depthStates[test ? 1 : 0][write ? 1 : 0];
        if (!d) {
            id desc = Send(SendClass("MTLDepthStencilDescriptor", "alloc"), "init");
            Send<void, NSUInteger>(desc, "setDepthCompareFunction:", test ? kCompareLessEqual : kCompareAlways); // (less-or-equal, as Vulkan / software: the lit passes reuse the pre-pass depth)
            Send<void, bool>(desc, "setDepthWriteEnabled:", write);
            d = Send<id, id>(m_device, "newDepthStencilStateWithDescriptor:", desc);
            Release(desc);
        }
        return d;
    }

    // ---- shaders and pipelines ---------------------------------------------------------------------------

    id Library(const std::string& source) {
        id options = Send(SendClass("MTLCompileOptions", "alloc"), "init");
        if (source.find("MetalPerformancePrimitives") != std::string::npos) { // tensor ops: MSL 4
            Send<void, NSUInteger>(options, "setLanguageVersion:", 0x40000); // MTLLanguageVersion4_0
        } else if (source.find("struct NativeTextures") != std::string::npos || source.find("struct RayScenes") != std::string::npos) { // gpuResourceID argument buffers: Metal 3 layout
            Send<void, NSUInteger>(options, "setLanguageVersion:", 0x30000); // MTLLanguageVersion3_0
        }
        // Fast maths (Metal's default): measured on an M5, Turbo Racers 1.16 W -> 0.79 W at 60 fps. Results differ from
        // the software backend in the last bits of pow/exp/sin. MACRO_METAL_FAST_MATH=0 gives exact IEEE maths (the
        // cross-backend tests use it).
        static const bool fast = [] { const char* e = std::getenv("MACRO_METAL_FAST_MATH"); return !e || *e != '0'; }();
        if (Send<bool, SEL>(options, "respondsToSelector:", sel_registerName("setMathMode:"))) {
            Send<void, long>(options, "setMathMode:", fast ? 2 : 0); // MTLMathModeFast / MTLMathModeSafe
        } else {
            Send<void, bool>(options, "setFastMathEnabled:", fast);
        }
        if (Send<bool, SEL>(options, "respondsToSelector:", sel_registerName("setPreserveInvariance:"))) {
            Send<void, bool>(options, "setPreserveInvariance:", true); // ([[invariant]] positions: the depth pre-pass and the lit pass must agree)
        }
        id error = nullptr;
        id library = Send<id, id, id, id*>(m_device, "newLibraryWithSource:options:error:", Str(source.c_str()), options, &error);
        Release(options);
        if (!library) {
            LogPrintf(LogLevel::Warning, "[metal] shader compile failed: %s\n%s\n", Describe(error).c_str(), source.c_str());
        } else if (m_debug >= 2) {
            LogPrintf(LogLevel::Warning, "[metal] compiled:\n%s\n", source.c_str());
        }
        return library;
    }

    /// Metal 4 tensor ops: compiles a small TensorMatMul kernel once (needs the MSL 4 compiler and the Metal
    /// Performance Primitives headers); the failure is logged once. MACRO_METAL_TENSOR_OPS=0 turns them off.
    bool TensorOpsAvailable() const {
        if (m_tensorProbe < 0) {
            const char* e = std::getenv("MACRO_METAL_TENSOR_OPS");
            bool ok = !(e && *e == '0');
            if (ok) {
                id pipeline = const_cast<MetalBackend*>(this)->ComputePipeline(TensorMatMulMsl(64, 32, 32, 0, 1, 2, false, true));
                ok = pipeline != nullptr;
                Release(pipeline);
                LogPrintf(LogLevel::Info, "[metal] tensor ops: %s\n", ok ? "available (matmul on mpp::tensor_ops)" : "not available (the probe kernel did not compile: simdgroup matrices instead)");
            }
            m_tensorProbe = ok ? 1 : 0;
        }
        return m_tensorProbe == 1;
    }
    mutable int m_tensorProbe = -1;

    id ComputePipeline(const std::string& source) {
        id library = Library(source);
        if (!library) { return nullptr; }
        id function = Send<id, id>(library, "newFunctionWithName:", Str("kmain"));
        id error = nullptr;
        id pipeline = nullptr;
        if (function) {
            id desc = Send(SendClass("MTLComputePipelineDescriptor", "alloc"), "init");
            Send<void, id>(desc, "setComputeFunction:", function);
            pipeline = ArchivedPipeline(desc, false, &error);
            Release(desc);
        }
        if (!pipeline) { LogPrintf(LogLevel::Warning, "[metal] compute pipeline failed: %s\n", Describe(error).c_str()); }
        Release(function), Release(library);
        return pipeline;
    }
    bool ArchivesSupported() const {
        return m_device && Send<bool, SEL>(m_device, "respondsToSelector:", sel_registerName("newBinaryArchiveWithDescriptor:error:")) &&
               !(std::getenv("MACRO_METAL_ARCHIVE") && *std::getenv("MACRO_METAL_ARCHIVE") == '0');
    }
    std::string ArchiveTempPath() const { // (the archive API reads and writes files: a private temporary one)
        const char* dir = std::getenv("TMPDIR"); // (macOS: the user's private temporary folder)
        return std::string(dir && *dir ? dir : "/tmp") + "/macro-metal-archive-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".bin";
    }
    /// A binary archive: loaded from `path` ("" = a new, empty one).
    id NewArchive(const std::string& path) {
        id desc = Send(SendClass("MTLBinaryArchiveDescriptor", "alloc"), "init");
        if (!path.empty()) { Send<void, id>(desc, "setUrl:", SendClass("NSURL", "fileURLWithPath:", Str(path.c_str()))); }
        id error = nullptr;
        id archive = Send<id, id, id*>(m_device, "newBinaryArchiveWithDescriptor:error:", desc, &error);
        Release(desc);
        if (!archive && !path.empty()) { LogPrintf(LogLevel::Info, "[metal] saved binary archive not usable (%s): starting a new one\n", Describe(error).c_str()); }
        return archive;
    }
    /// The pipeline for `desc` (compute or render): from the archive when it has it, else compiled and added to it.
    id ArchivedPipeline(id desc, bool render, id* error) {
        if (!m_archive && !m_archiveFailed && ArchivesSupported()) { m_archive = NewArchive(""); }
        const char* make = render ? "newRenderPipelineStateWithDescriptor:options:reflection:error:" : "newComputePipelineStateWithDescriptor:options:reflection:error:";
        id pipeline = nullptr;
        if (m_archive) {
            Send<void, id>(desc, "setBinaryArchives:", SendClass("NSArray", "arrayWithObject:", m_archive));
            constexpr NSUInteger kFailOnBinaryArchiveMiss = 1u << 2; // MTLPipelineOptionFailOnBinaryArchiveMiss
            id ignored = nullptr;
            pipeline = Send<id, id, NSUInteger, void*, id*>(m_device, make, desc, kFailOnBinaryArchiveMiss, nullptr, &ignored);
            if (pipeline) { return pipeline; }
        }
        pipeline = Send<id, id, NSUInteger, void*, id*>(m_device, make, desc, 0, nullptr, error);
        if (pipeline && m_archive) {
            id addError = nullptr;
            if (Send<bool, id, id*>(m_archive, render ? "addRenderPipelineFunctionsWithDescriptor:error:" : "addComputePipelineFunctionsWithDescriptor:error:", desc, &addError)) {
                ++m_archived;
            }
        }
        return pipeline;
    }

    /// blend: 0 opaque, 1 alpha (src-alpha, one-minus-src-alpha), 2 additive (src-alpha, one).
    /// depth: the pipeline draws in a mesh pass (Depth32Float attachment).
    id RenderPipeline(const std::string& source, NSUInteger pixelFormat, int blend, bool depth = false) {
        id library = Library(source);
        if (!library) { return nullptr; }
        id vs = Send<id, id>(library, "newFunctionWithName:", Str("vs")), fs = Send<id, id>(library, "newFunctionWithName:", Str("fs"));
        id desc = Send(SendClass("MTLRenderPipelineDescriptor", "alloc"), "init");
        Send<void, id>(desc, "setVertexFunction:", vs);
        Send<void, id>(desc, "setFragmentFunction:", fs);
        id attachment = Send<id, NSUInteger>(Send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
        Send<void, NSUInteger>(attachment, "setPixelFormat:", pixelFormat);
        if (depth) { Send<void, NSUInteger>(desc, "setDepthAttachmentPixelFormat:", kDepth32Float); }
        if (blend != 0) {
            const NSUInteger dst = blend == 1 || blend == 3 ? kBlendOneMinusSrcAlpha : kBlendOne;
            Send<void, bool>(attachment, "setBlendingEnabled:", true);
            Send<void, NSUInteger>(attachment, "setSourceRGBBlendFactor:", blend == 3 ? NSUInteger(6) /* MTLBlendFactorDestinationColor */ : NSUInteger(kBlendSrcAlpha));
            Send<void, NSUInteger>(attachment, "setDestinationRGBBlendFactor:", dst);
            Send<void, NSUInteger>(attachment, "setSourceAlphaBlendFactor:", kBlendSrcAlpha);
            Send<void, NSUInteger>(attachment, "setDestinationAlphaBlendFactor:", dst);
        }
        id error = nullptr;
        id pipeline = ArchivedPipeline(desc, true, &error);
        if (!pipeline) { LogPrintf(LogLevel::Warning, "[metal] render pipeline failed: %s\n", Describe(error).c_str()); }
        Release(desc), Release(vs), Release(fs), Release(library);
        return pipeline;
    }

    id Kernel(const Step& s, const Plan& plan, std::uint32_t native) {
        std::vector<Format> inputs;
        std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(s.desc.format) * 0x9e3779b97f4a7c15ull) ^ (std::uint64_t(s.storage) << 56) ^
                            (s.kind == StepKind::Compute ? 0x8000000000000000ull : 0u);
        for (std::uint32_t in : s.inputs) {
            inputs.push_back(plan.buffers[in].format);
            key = key * 31 + std::uint64_t(plan.buffers[in].format) + 1;
        }
        key = key * 31 + native;
        id& p = m_kernels[key];
        if (!p) { p = ComputePipeline(EmitKernelMsl(s.kernel, inputs, s.desc.format, s.storage, s.kind == StepKind::Compute, native)); }
        return p;
    }

    id ProgramPipeline(const Step& s, const Plan& plan, const FrameNode& node, std::uint32_t targetFormat, int blend, std::uint32_t native) {
        std::vector<Format> textures;
        std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(targetFormat) << 56) ^ (std::uint64_t(blend) << 40) ^ (std::uint64_t(node.varyings) << 48);
        if (node.instanced || node.mesh) { key ^= node.vertexProgram.Hash() * 0xff51afd7ed558ccdull; } // the vertex stage is part of the pipeline
        if (node.mesh) { key ^= (0x5bd1e995ull << 20) ^ (std::uint64_t(node.topology) << 9); } // cull and depth state are set on the encoder
        for (std::size_t i = 0; i < s.inputs.size() - (node.hasBase ? 1 : 0); ++i) {
            textures.push_back(plan.buffers[s.inputs[i]].format);
            key = key * 31 + std::uint64_t(textures.back()) + 1;
        }
        key = (key * 31 + native) * 31 + s.storage;
        id& p = m_programs[key];
        if (!p) {
            p = RenderPipeline(EmitRasterMsl(s.kernel, textures, node.varyings, node.instanced || node.mesh ? &node.vertexProgram : nullptr, node.mesh, native, s.storage,
                                             node.mesh && node.topology == Topology::Points),
                               PixelFormat(targetFormat), blend, node.mesh);
        }
        return p;
    }

    id FixedRaster(std::uint32_t targetFormat, int blend) {
        id& p = m_rasters[{targetFormat, blend}];
        if (!p) { p = RenderPipeline(kMslRaster, PixelFormat(targetFormat), blend); }
        return p;
    }

    /// depth: for a mesh pass (its render pass has a depth attachment).
    /// A mipmapped texture for native index `index`; its gpuResourceID goes into the handle table.
    bool CreateNative(std::uint32_t index, const ImageDesc& desc) {
        if (m_native.size() <= index) { m_native.resize(index + 1); }
        NativeTexture& n = m_native[index];
        if (n.texture) { FinishAll(); } // resized (rare): frames in flight may still sample the old one
        id desc2 = SendClass<id, NSUInteger, NSUInteger, NSUInteger, bool>("MTLTextureDescriptor", "texture2DDescriptorWithPixelFormat:width:height:mipmapped:",
                                                                          desc.format == Format::SRGBA8 ? kRGBA8Unorm_sRGB : desc.format == Format::BC7 ? NSUInteger(152) /* MTLPixelFormatBC7_RGBAUnorm */
                                                                          : desc.format == Format::BC7SRGB ? NSUInteger(153) /* BC7_RGBAUnorm_sRGB */ : kRGBA8Unorm, desc.width, desc.height, true);
        Send<void, NSUInteger>(desc2, "setUsage:", kUsageShaderRead);
        Send<void, NSUInteger>(desc2, "setStorageMode:", kStoragePrivate);
        id t = Send<id, id>(m_device, "newTextureWithDescriptor:", desc2);
        if (!t) { return false; }
        if (n.texture) {
            std::erase(m_nativeResident, n.texture);
            Release(n.texture);
        }
        n.texture = t, n.desc = desc;
        m_nativeResident.push_back(t);
        static_cast<std::uint64_t*>(Send<void*>(m_textureTable, "contents"))[index] = Send<std::uint64_t>(t, "gpuResourceID");
        return true;
    }

    id LoadPipeline(std::uint32_t targetFormat, bool depth = false) {
        id& p = m_loads[targetFormat | (depth ? 0x100u : 0u)];
        if (!p) { p = RenderPipeline(kMslLoad, PixelFormat(targetFormat), 0, depth); }
        return p;
    }

    id m_view = nullptr; ///< the window's NSView (not retained: the app owns it)
    bool m_wantHdr = false;
    float m_paperWhiteNits = 200.0f;
    DisplayOutput m_display{};
    NSUInteger m_presentFormat = 0;
    id m_archive = nullptr;        // MTLBinaryArchive (ArchivedPipeline)
    std::uint64_t m_archived = 0;  // pipelines added to it (ProgramsCompiled: the Renderer saves when this moves)
    bool m_archiveFailed = false;  // it could not be saved: not used again this run
    id m_device = nullptr, m_queue = nullptr, m_heap = nullptr, m_layer = nullptr, m_pack = nullptr, m_present = nullptr, m_presentTexture = nullptr;
    std::string m_deviceName;
    double m_drawableWaitMs = 0.0;
    bool m_reportedTimings = false; ///< this frame's wait in nextDrawable (reported as a wait, not as work)
    std::uint64_t m_heapBytes = 0, m_maxHeapBytes = 0;
    HeapState m_heapState = [] { HeapState st; st.indexedMeshes = true; return st; }(); // indexed meshes: the heap is the index buffer
    // Native textures (TextureMode::Filtered): mipmapped MTLTextures; m_textureTable holds their gpuResourceIDs by index.
    struct NativeTexture {
        id texture = nullptr;
        ImageDesc desc{};
    };
    bool m_nativeSupported = false;
    // Hardware ray tracing: one primitive acceleration structure per scene; m_rayTable = their gpuResourceIDs by slot
    // (the handle's first word), bound at buffer 3 for kernels with ray queries (MslEmitter.cpp, RayQueryOp).
    struct RayScene { id vertices = nullptr, accel = nullptr; std::uint64_t version = 0; std::uint32_t slot = 0; };
    std::unordered_map<std::string, RayScene> m_rayScenes;
    std::vector<id> m_rayResident;
    id m_rayTable = nullptr;
    bool m_rayQuery = false;
    struct AccelSizes { NSUInteger accelerationStructureSize, buildScratchBufferSize, refitScratchBufferSize; };
    AccelSizes SizesFor(id descriptor) {
#if defined(__x86_64__) // (structs over 16 bytes come back through objc_msgSend_stret there; arm64 uses x8 with plain objc_msgSend)
        AccelSizes out{};
        reinterpret_cast<void (*)(AccelSizes*, id, SEL, id)>(objc_msgSend_stret)(&out, m_device, sel_registerName("accelerationStructureSizesWithDescriptor:"), descriptor);
        return out;
#else
        return Send<AccelSizes, id>(m_device, "accelerationStructureSizesWithDescriptor:", descriptor);
#endif
    }
    bool PrepareRayScene(const std::string& key, const FrameNode& node) {
        auto it = m_rayScenes.find(key);
        if (it == m_rayScenes.end()) {
            if (m_rayScenes.size() >= kRaySceneSlots) { return false; }
            it = m_rayScenes.emplace(key, RayScene{}).first;
            it->second.slot = std::uint32_t(m_rayScenes.size() - 1);
        }
        RayScene& r = it->second;
        (*node.accelHandle)[0] = r.slot, (*node.accelHandle)[1] = 0, (*node.accelHandle)[3] = 0;
        if (r.accel && r.version == node.version) { return true; }
        const NSUInteger triangles = node.accelVertices.size() / 9;
        if (triangles == 0) { return false; }
        if (!m_rayTable) {
            m_rayTable = Send<id, NSUInteger, NSUInteger>(m_device, "newBufferWithLength:options:", kRaySceneSlots * 8, kResourceShared);
            if (!m_rayTable) { return false; }
        }
        if (r.accel) { FinishAll(); } // a new version: frames in flight may still trace the old structure (rare: static scenes)
        Release(r.accel), Release(r.vertices);
        r.vertices = Send<id, const void*, NSUInteger, NSUInteger>(m_device, "newBufferWithBytes:length:options:", node.accelVertices.data(), triangles * 36, kResourceShared);
        id geometry = SendClass("MTLAccelerationStructureTriangleGeometryDescriptor", "descriptor");
        Send<void, id>(geometry, "setVertexBuffer:", r.vertices);
        Send<void, NSUInteger>(geometry, "setVertexStride:", 12);
        Send<void, NSUInteger>(geometry, "setTriangleCount:", triangles);
        Send<void, bool>(geometry, "setOpaque:", true);
        id descriptor = SendClass("MTLPrimitiveAccelerationStructureDescriptor", "descriptor");
        Send<void, id>(descriptor, "setGeometryDescriptors:", SendClass("NSArray", "arrayWithObject:", geometry));
        const AccelSizes sizes = SizesFor(descriptor);
        r.accel = Send<id, NSUInteger>(m_device, "newAccelerationStructureWithSize:", sizes.accelerationStructureSize);
        id scratch = Send<id, NSUInteger, NSUInteger>(m_device, "newBufferWithLength:options:", std::max<NSUInteger>(sizes.buildScratchBufferSize, 16), kResourcePrivate);
        if (!r.vertices || !r.accel || !scratch) { Release(scratch); return false; }
        // Built at once on its own command buffer (scenes change rarely): ready before this frame's kernels run.
        id cb = Send(m_queue, "commandBuffer");
        id enc = Send(cb, "accelerationStructureCommandEncoder");
        Send<void, id, id, id, NSUInteger>(enc, "buildAccelerationStructure:descriptor:scratchBuffer:scratchBufferOffset:", r.accel, descriptor, scratch, 0);
        Send<void>(enc, "endEncoding");
        Send<void>(cb, "commit");
        Send<void>(cb, "waitUntilCompleted");
        Release(scratch);
        static_cast<std::uint64_t*>(Send<void*>(m_rayTable, "contents"))[r.slot] = Send<std::uint64_t>(r.accel, "gpuResourceID");
        r.version = node.version;
        m_rayResident.clear();
        for (auto& [k, scene] : m_rayScenes) { if (scene.accel) { m_rayResident.push_back(scene.accel); } }
        return true;
    }
    id m_textureTable = nullptr;
    std::vector<NativeTexture> m_native;
    std::vector<id> m_nativeResident; // every native texture: made resident on each encoder that may sample them
    Slot m_slots[kFramesInFlight];
    std::uint64_t m_frameNumber = 0;
    std::vector<FrameStats::StepTime> m_gpuSteps;
    std::unordered_map<std::uint64_t, id> m_kernels, m_programs;
    std::map<std::pair<std::uint32_t, int>, id> m_rasters;
    std::map<std::uint32_t, id> m_loads;
    std::map<std::string, id> m_depthTargets;       ///< mesh passes' depth buffers by "name,w,h"
    std::set<std::string> m_depthInitialised;       ///< depth buffers drawn into (loadable)
    id m_depthStates[2][2] = {};                    ///< [test][write]
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, id> m_targets;
    bool m_profiling = [] {
        const char* env = std::getenv("MACRO_GPU_PROFILE");
        return env && *env && *env != '0';
    }();
    int m_debug = [] {
        const char* env = std::getenv("MACRO_RENDER_DEBUG");
        return env ? std::atoi(env) : 0;
    }();
};

} // namespace

std::unique_ptr<IBackend> CreateMetalBackend(std::string& error) {
    auto backend = std::make_unique<MetalBackend>();
    if (!backend->Init(error)) { return nullptr; }
    return backend;
}

} // namespace macro::gfx

#else

namespace macro::gfx {
std::unique_ptr<IBackend> CreateMetalBackend(std::string& error) {
    error = "Metal exists only on Apple platforms";
    return nullptr;
}
} // namespace macro::gfx

#endif
