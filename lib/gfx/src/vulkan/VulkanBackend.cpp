// Vulkan backend (layer 3). The design is GpuInterface.md's model on a Vulkan 1.3 feature level (dynamic rendering,
// synchronization2), the level GTX 10-series drivers expose:
//   - One heap: a single storage buffer holds every image (packed at its format), the per-frame parameter blocks and
//     vertex data. Kernels and raster shaders read it through one descriptor; a 4-byte push constant ("root") says
//     where the dispatch's parameter block is.
//   - Kernels: SPIR-V emitted from the fused graph (SpirvEmitter.cpp), compiled into pipelines once per shape and
//     cached. Rasters: one fixed vertex/fragment pair (shaders/Raster.slang, compiled ahead of time) drawing with
//     dynamic rendering into a colour image, then copied into the heap.
//   - Memory: plan buffers, history images and the frame's data get heap offsets each frame; one upload buffer and
//     one copy bring CPU data in; one readback buffer takes results out.
//   - Synchronisation: one global barrier between steps (GpuInterface.md: a single barrier type, no per-resource
//     state tracking), plus image layout transitions for raster targets.
//   - Frames in flight: two frame slots, each with its own command buffer, fence, upload/readback buffers and query
//     pool. The CPU records frame N+1 while the GPU runs frame N; it waits only for a slot from two frames ago, for a
//     readback it was asked for, or when the heap must grow. The shared heap needs no copies per slot: one queue runs
//     the submissions in order, and each command buffer starts with a global barrier against the previous one.
//   - Windows: AttachWindow makes a surface and swapchain; the Present step copies its heap image into a staging
//     image and blits that to the swapchain image (scaled to fit, flipped to top-down, sRGB-encoded by the blit).
// Debugging: MACRO_VK_VALIDATION=1 enables Khronos' validation layer; MACRO_VK_DEVICE=<text> picks a device by name.
#include "macro/core/Log.hpp"
#include "macro/core/Utf8Path.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string_view>
#include <unordered_map>
#include "../Backend.hpp"
#include "../Barriers.hpp"
#include "../HeapLayout.hpp"
#include "../SpirvEmitter.hpp"
#include "RasterShaders.inl"
#include "VulkanApi.hpp"

namespace macro::gfx {

std::atomic<int> g_vulkanValidationErrors{0};
int VulkanValidationErrors() { return g_vulkanValidationErrors.load(); }

namespace {
/// MACRO_GFX_DUMP_SPIRV=dir: every shader module this backend creates is written there too (CI runs spirv-val on them).
void DumpSpirv(const std::uint32_t* words, std::size_t bytes, const char* kind) {
    static const char* dir = std::getenv("MACRO_GFX_DUMP_SPIRV");
    if (!dir || !*dir) { return; }
    static std::atomic<int> counter{0};
    const std::string path = std::string(dir) + "/" + kind + std::to_string(counter++) + ".spv";
    if (std::FILE* file = macro::OpenFileUtf8(path, "wb")) { std::fwrite(words, 1, bytes, file), std::fclose(file); }
}
} // namespace

namespace {


VkFormat ToVk(Format f) {
    switch (f) {
        case Format::RGBA8: case Format::SRGBA8: return VK_FORMAT_R8G8B8A8_UNORM; // (SRGBA8 is never a target)
        case Format::RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case Format::RGBA32F: break;
    }
    return VK_FORMAT_R32G32B32A32_SFLOAT;
}

VKAPI_ATTR VkBool32 VKAPI_CALL OnValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { ++g_vulkanValidationErrors; }
    if (severity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)) {
        LogPrintf(LogLevel::Warning, "[vulkan] %s\n", data->pMessage);
    }
    return VK_FALSE;
}

struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct Target { // colour image a Raster step draws into (or a mesh pass's depth buffer)
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    bool initialised = false; // depth: in DEPTH_ATTACHMENT_OPTIMAL since an earlier pass
};

struct ComputePipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::vector<std::uint32_t> uniforms; // frame uniform index per parameter-block slot
    std::vector<std::uint32_t> spirv;    // kept for the program cache's warm-up list (made again at the next load)
    std::uint64_t lastUsed = 0;          // (the frame it was last looked up in: the warm-up list keeps the recent ones)
};

struct FrameSlot { // what one frame in flight owns
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE; // swapchain image ready (signalled by vkAcquireNextImageKHR)
    bool inFlight = false;
    GpuBuffer upload, readback;
    GpuBuffer indirect;            // draw arguments of GPU-counted mesh passes (host-written, instance counts copied in)
    VkDeviceSize indirectUsed = 0; // bytes of `indirect` this frame has used
    VkQueryPool queries = VK_NULL_HANDLE;
    std::uint32_t queryCount = 0, queriesUsed = 0;
    std::vector<std::string> timedNames;
    std::vector<GpuBuffer> retired; // buffers this frame's commands still use: freed when it finishes
    std::vector<VkAccelerationStructureKHR> retiredAccel; // acceleration structures replaced in this frame (same rule)
    std::chrono::steady_clock::time_point submitted{};
    struct Later { std::function<void(ImageData&&)> done; VkDeviceSize offset; ImageDesc desc; };
    std::vector<Later> later; // ReadbackLater results in this slot's readback buffer, delivered by Finish
};

struct StagingImage { // the presented image, in its own format, as the source of the blit to the swapchain
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    ImageDesc desc{};
    VkFilter filter = VK_FILTER_LINEAR;
};

constexpr std::uint32_t kFramesInFlight = 2;

// Platform surface create-infos, declared here so no platform header (Xlib, Wayland, windows.h) is needed. The
// layouts are the ones in vulkan_xlib.h / vulkan_wayland.h / vulkan_win32.h.
struct XlibSurfaceInfo { VkStructureType sType; const void* pNext; VkFlags flags; void* display; unsigned long window; };
struct TwoHandleSurfaceInfo { VkStructureType sType; const void* pNext; VkFlags flags; void* first; void* second; };
using PfnCreateSurface = VkResult(VKAPI_PTR*)(VkInstance, const void*, const VkAllocationCallbacks*, VkSurfaceKHR*);
constexpr VkStructureType kWaylandSurfaceInfo = VkStructureType(1000006000);
constexpr VkStructureType kWin32SurfaceInfo = VkStructureType(1000009000);

constexpr VkShaderStageFlags kAllStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

class VulkanBackend final : public IBackend {
public:
    ~VulkanBackend() override { Destroy(); }
    std::string Name() const override { return "vulkan: " + m_deviceName; }
    GpuCapabilities Capabilities() const override {
        GpuCapabilities c;
        c.device = m_deviceName, c.cpu = m_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        auto has = [&](const char* e) { return std::find(m_deviceExtensions.begin(), m_deviceExtensions.end(), e) != m_deviceExtensions.end(); };
        VkPhysicalDeviceSubgroupProperties sub{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &sub;
        m_api.vkGetPhysicalDeviceProperties2(m_physical, &p2);
        c.subgroupSize = (sub.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) ? sub.subgroupSize : 0;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f.pNext = &f12;
        m_api.vkGetPhysicalDeviceFeatures2(m_physical, &f);
        c.float16 = f12.shaderFloat16, c.int64 = f.features.shaderInt64, c.atomics64 = f12.shaderBufferInt64Atomics;
        c.fragmentStores = f.features.fragmentStoresAndAtomics;
        c.fragmentInterlock = m_interlock;
        c.textureBC7 = m_bc7;
        c.int8Dot = has("VK_KHR_shader_integer_dot_product");
        c.matrixUnits = has("VK_KHR_cooperative_matrix") || has("VK_NV_cooperative_matrix");
        if (has("VK_KHR_cooperative_matrix") && m_api.vkGetInstanceProcAddr) { // which shapes / types (the matrix op picks from these)
            const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR>(
                m_api.vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR"));
            std::uint32_t n = 0;
            if (get && get(m_physical, &n, nullptr) == VK_SUCCESS && n > 0) {
                std::vector<VkCooperativeMatrixPropertiesKHR> props(n, {VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR});
                get(m_physical, &n, props.data());
                auto type = [](VkComponentTypeKHR t) {
                    switch (t) {
                        case VK_COMPONENT_TYPE_FLOAT16_KHR: return "f16";
                        case VK_COMPONENT_TYPE_FLOAT32_KHR: return "f32";
                        case VK_COMPONENT_TYPE_SINT8_KHR: return "s8";
                        case VK_COMPONENT_TYPE_UINT8_KHR: return "u8";
                        case VK_COMPONENT_TYPE_SINT32_KHR: return "s32";
                        case VK_COMPONENT_TYPE_UINT32_KHR: return "u32";
                        default: return "?";
                    }
                };
                for (const auto& p : props) {
                    if (!c.matrixShapes.empty()) { c.matrixShapes += "; "; }
                    c.matrixShapes += std::to_string(p.MSize) + "x" + std::to_string(p.NSize) + "x" + std::to_string(p.KSize) + " " + type(p.AType) + "*" + type(p.BType) + "+" +
                                      type(p.CType) + "->" + type(p.ResultType) + (p.scope == VK_SCOPE_SUBGROUP_KHR ? " sg" : " wg");
                }
            }
        }
        c.rayQuery = m_rayQuery; // (enabled: the extensions and features are there and MACRO_GFX_RAY_QUERY is not 0)
        c.meshShaders = has("VK_EXT_mesh_shader");
        c.bindless = m_nativeSupported;
        c.videoDecode = has("VK_KHR_video_decode_queue"), c.videoEncode = has("VK_KHR_video_encode_queue");
        c.maxBufferBytes = m_props.limits.maxStorageBufferRange, c.maxTextureSize = m_props.limits.maxImageDimension2D;
        return c;
    }
    void ReleaseTexture(const std::string& name) override {
        if (!m_device || !m_heapState.textures.contains(name)) { return; } // (after Destroy: textures released late at shutdown)
        FinishAll(); // frames in flight may still read it
        const std::uint32_t native = gfx::ReleaseTexture(m_heapState, name);
        if (native < m_native.size() && m_native[native].t.image) {
            WriteNativeDescriptor(native, m_nativeDummy.t.view);
            NativeTexture& n = m_native[native];
            m_api.vkDestroyImageView(m_device, n.t.view, nullptr), m_api.vkDestroyImage(m_device, n.t.image, nullptr), m_api.vkFreeMemory(m_device, n.t.memory, nullptr);
            n = {};
        }
    }
    void ReleaseMesh(std::uint64_t key) override { gfx::ReleaseMesh(m_heapState, key); } // (its space is reused by later frames: queue order)
    bool TextureResident(const std::string& name, std::uint64_t version) const override {
        const auto it = m_heapState.textures.find(name);
        return it != m_heapState.textures.end() && it->second.loaded && it->second.version == version;
    }
    bool SupportsStorage() const override { return true; }
    bool SupportsRayQuery() const override { return m_rayQuery; }

    bool Init(std::string& error);
    void Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) override;
    bool AttachWindow(const NativeWindow& window, PresentMode mode, std::string& error) override;
    std::string ProgramCacheKey() const override;
    bool LoadProgramCache(const ByteBuffer& bytes) override;
    ByteBuffer SaveProgramCache() override;
    void WarmUp(const ByteBuffer& bytes, std::size_t at);
    std::size_t m_warmedUp = 0;
    std::uint64_t ProgramsCompiled() const override { return m_programsCompiled; }
    NativeGraphics Native() const override {
        NativeGraphics n;
        n.api = NativeGraphics::Api::Vulkan;
        n.instance = reinterpret_cast<std::uintptr_t>(m_instance), n.physicalDevice = reinterpret_cast<std::uintptr_t>(m_physical);
        n.device = reinterpret_cast<std::uintptr_t>(m_device), n.queueFamily = m_queueFamily, n.queueIndex = 0;
        return n;
    }
    void ResizeWindow(std::uint32_t width, std::uint32_t height) override {
        m_windowWidth = width, m_windowHeight = height, m_swapchainDirty = true;
    }
    void RequestHdr(bool on, float paperWhiteNits, float peakNits) override {
        m_wantHdr = on, m_paperWhiteNits = paperWhiteNits, m_peakNits = peakNits, m_swapchainDirty = true;
    }
    DisplayOutput Display() const override { return m_display; }

private:
    // ---- setup ----
    bool CreateInstance(std::string& error);
    bool PickDevice(std::string& error);
    bool CreateDevice(std::string& error);
    bool CreateShared(std::string& error);
    void Destroy();

    // ---- frames in flight ----
    void Finish(FrameSlot& slot); // wait for the slot's frame, collect its timings, free what it retired
    void FinishAll();

    // ---- window ----
    void DetachWindow();
    bool RecreateSwapchain();
    std::uint32_t AcquireImage(FrameSlot& slot); // ~0u: nothing to present into this frame (minimised, lost)
    void RecordBlitToWindow(const ImageDesc& d, std::uint32_t heapOffsetWords, std::uint32_t imageIndex, VkImage fromTarget = VK_NULL_HANDLE);
    void RecordExport(const ImageDesc& d, std::uint32_t heapOffsetWords, const NativeImageTarget& target);

    // ---- resources ----
    std::uint32_t MemoryType(std::uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const;
    bool CreateStaging(const ImageDesc& d, StagingImage& out);
    void AbandonSubmit(FrameSlot& slot, bool acquired);
    bool CreateBuffer(GpuBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, bool deviceAddress = false);
    // Hardware ray tracing: one bottom-level structure over a scene's triangles + a top-level one with one instance.
    struct RayScene {
        GpuBuffer vertices, instance, blasMemory, tlasMemory, scratch;
        VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
        VkDeviceAddress tlasAddress = 0;
        std::uint64_t version = 0;
        std::uint32_t triangles = 0;
        bool needsBuild = false;
    };
    bool PrepareRayScene(const std::string& key, const FrameNode& node);
    void RecordRayBuilds();
    void DestroyRayScene(RayScene& r);
    VkDeviceAddress DeviceAddress(const GpuBuffer& b);
    std::unordered_map<std::string, RayScene> m_rayScenes;
    bool m_rayQuery = false;
    // GPU memory: VK_EXT_memory_budget (how much the system lets us use), VK_EXT_memory_priority (our heap and render
    // targets evicted last), VK_EXT_pageable_device_local_memory (the driver may page instead of failing).
    bool m_memoryBudget = false, m_memoryPriority = false;
    bool m_interlock = false; // VK_EXT_fragment_shader_interlock (pixel) enabled
    bool m_bc7 = false;       // textureCompressionBC enabled (Format::BC7 native textures)
    PFN_vkGetPhysicalDeviceMemoryProperties2 m_getMemoryProperties2 = nullptr;
    std::uint64_t m_budgetBytes = 0, m_usedBytes = 0, m_budgetFrame = ~0ull;
    void QueryBudget();
    void DestroyBuffer(GpuBuffer& b);
    bool CreateTarget(VkImageCreateInfo info, VkImageAspectFlags aspect, Target& t);
    Target& RasterTarget(const ImageDesc& d);
    Target& DepthTarget(const std::string& name, std::uint32_t width, std::uint32_t height);
    const ComputePipeline& Kernel(const Step& s, const Plan& plan, std::uint32_t native);
    VkPipeline RasterPipeline(Blend blend, Format format);
    VkPipeline ProgramPipeline(const Step& s, const Plan& plan, const FrameNode& node, std::uint32_t native); // raster programs
    VkPipeline GraphicsPipeline(VkShaderModule vs, VkShaderModule fs, Blend blend, Format format, const FrameNode* mesh = nullptr);

    // ---- recording helpers ----
    void Barrier();
    void ImageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                      VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);
    void Copy(VkBuffer src, VkDeviceSize srcOffset, VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize bytes);

    vk::Api m_api;
    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memory{};
    VkPhysicalDeviceProperties m_props{};
    std::vector<std::string> m_deviceExtensions; ///< what the device offers (Capabilities)
    std::uint32_t m_queueFamily = 0;
    bool m_surfaceExtensions = false, m_swapchainExtension = false;
    bool m_colorSpaces = false, m_hdrMetadata = false; ///< VK_EXT_swapchain_colorspace / VK_EXT_hdr_metadata enabled
    bool m_wantHdr = false;
    float m_paperWhiteNits = 200.0f, m_peakNits = 1000.0f;
    DisplayOutput m_display{};                         ///< what the current swapchain expects
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_queue = VK_NULL_HANDLE;
    std::string m_deviceName;

    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkDescriptorSet m_set = VK_NULL_HANDLE;
    FrameSlot m_slots[kFramesInFlight];
    std::uint64_t m_frameNumber = 0;
    VkCommandBuffer m_cmd = VK_NULL_HANDLE; // the current slot's, for the recording helpers
    std::vector<FrameStats::StepTime> m_gpuSteps; // timings of the most recently finished frame
    bool m_timestamps = false;
    bool m_deviceLost = false; ///< submit / fence reported a lost or hung GPU: Execute does nothing from then on

    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> m_swapImages;
    std::vector<VkSemaphore> m_rendered; // per swapchain image: its commands finished, it may be presented
    VkFormat m_swapFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D m_swapExtent{};
    PresentMode m_presentMode = PresentMode::VSync;
    std::uint32_t m_windowWidth = 0, m_windowHeight = 0;
    bool m_swapchainDirty = false;
    StagingImage m_staging;
    std::vector<StagingImage> m_exportStagings; ///< Export (VR eyes, foveated insets): blit sources, one per size (a frame exports several sizes)
    VkPipelineCache m_pipelineCache = VK_NULL_HANDLE; // driver-compiled pipelines, kept between runs (UseProgramCache)
    std::uint64_t m_programsCompiled = 0;
    VkShaderModule m_rasterVs = VK_NULL_HANDLE, m_rasterFs = VK_NULL_HANDLE;

    GpuBuffer m_heap;
    HeapState m_heapState = [] { HeapState s; s.indexedMeshes = true; return s; }(); // histories + textures (persistent part of the heap); indexed meshes drawn from the heap
    std::unordered_map<std::uint64_t, ComputePipeline> m_kernels;
    std::map<std::pair<int, int>, VkPipeline> m_rasterPipelines;
    std::unordered_map<std::uint64_t, VkPipeline> m_programs;
    std::map<std::uint64_t, Target> m_targets;
    struct ByNameSize { // (name, size) against a string_view key too: pair's operator< needs equal types (libstdc++, MSVC)
        using is_transparent = void;
        template <class A, class B> bool operator()(const A& a, const B& b) const noexcept {
            const std::string_view an = a.first, bn = b.first;
            return an < bn || (an == bn && a.second < b.second);
        }
    };
    std::map<std::pair<std::string, std::uint64_t>, Target, ByNameSize> m_depthTargets; ///< mesh passes' depth buffers, by name and size

    // Native textures (TextureMode::Filtered): images with mipmaps in set 1 (an array of kNativeTextureSlots sampled
    // images + one trilinear clamp sampler), indexed by HeapTexture::offset. Unused slots hold a 1x1 image.
    struct NativeTexture {
        Target t;
        ImageDesc desc{};
        std::uint32_t levels = 1;
    };
    bool m_nativeSupported = false;
    std::vector<NativeTexture> m_native;
    NativeTexture m_nativeDummy;
    bool m_nativeDummyReady = false; // in SHADER_READ_ONLY layout
    VkDescriptorSetLayout m_textureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_textureSet = VK_NULL_HANDLE;
    VkSampler m_sampler = VK_NULL_HANDLE;
    bool CreateNative(std::uint32_t index, const ImageDesc& desc);
    void WriteNativeDescriptor(std::uint32_t index, VkImageView view);
    void RecordNativeUpload(VkBuffer upload, VkDeviceSize offset, const NativeTexture& t);
    void LevelBarrier(VkImage image, std::uint32_t level, std::uint32_t count, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                      VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);
};

// ---------------------------------------------------------------------------------------------- setup

bool VulkanBackend::Init(std::string& error) {
    if (!m_api.LoadLoader()) { error = "no Vulkan loader on this system"; return false; }
    return CreateInstance(error) && PickDevice(error) && CreateDevice(error) && CreateShared(error);
}

bool VulkanBackend::CreateInstance(std::string& error) {
    std::uint32_t count = 0;
    m_api.vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    m_api.vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
    auto has = [&](const char* name) { return std::any_of(available.begin(), available.end(), [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; }); };

    std::vector<const char*> extensions, layers;
    const char* validation = std::getenv("MACRO_VK_VALIDATION");
    if (validation && validation[0] == '1') {
        std::uint32_t layerCount = 0;
        m_api.vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
        std::vector<VkLayerProperties> layerProps(layerCount);
        m_api.vkEnumerateInstanceLayerProperties(&layerCount, layerProps.data());
        for (const auto& l : layerProps) {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) { layers.push_back("VK_LAYER_KHRONOS_validation"); }
        }
        if (layers.empty()) { LogPrintf(LogLevel::Warning, "[vulkan] MACRO_VK_VALIDATION=1 but the validation layer is not installed\n"); }
        if (has(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) { extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME); }
    }
    // Surfaces: enabled whenever the loader has them, so a window can be attached at any time.
    if (has(VK_KHR_SURFACE_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        for (const char* platform : {"VK_KHR_xlib_surface", "VK_KHR_wayland_surface", "VK_KHR_win32_surface", "VK_EXT_metal_surface"}) {
            if (has(platform)) { extensions.push_back(platform), m_surfaceExtensions = true; }
        }
        if (has("VK_EXT_swapchain_colorspace")) { extensions.push_back("VK_EXT_swapchain_colorspace"), m_colorSpaces = true; } // (HDR swapchains)
    }
    // What OpenXR (or another sharer) asked for: GetVulkanDeviceRequest, set before the renderer starts.
    const VulkanDeviceRequest& request = GetVulkanDeviceRequest();
    for (const std::string& e : request.instanceExtensions) {
        if (!has(e.c_str())) { error = "Vulkan instance extension " + e + " (needed by VR) is not available"; return false; }
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* x) { return e == x; })) { extensions.push_back(e.c_str()); }
    }
    VkInstanceCreateFlags flags = 0;
    if (has(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) { // MoltenVK lists its devices only with this
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "MacroEngine";
    app.pEngineName = "MacroEngine";
    app.apiVersion = std::max<std::uint32_t>(VK_API_VERSION_1_3, request.minApiVersion);
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.flags = flags;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = std::uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = std::uint32_t(layers.size());
    info.ppEnabledLayerNames = layers.data();
    if (m_api.vkCreateInstance(&info, nullptr, &m_instance) != VK_SUCCESS) { error = "vkCreateInstance failed (no Vulkan 1.3 driver?)"; return false; }
    if (!m_api.LoadInstance(m_instance)) { error = "missing Vulkan instance functions"; return false; }
    if (!layers.empty() && m_api.vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT dbg{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dbg.pfnUserCallback = OnValidation;
        m_api.vkCreateDebugUtilsMessengerEXT(m_instance, &dbg, nullptr, &m_messenger);
    }
    return true;
}

bool VulkanBackend::PickDevice(std::string& error) {
    std::uint32_t count = 0;
    m_api.vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    m_api.vkEnumeratePhysicalDevices(m_instance, &count, devices.data());
    const char* wanted = std::getenv("MACRO_VK_DEVICE");
    // VR: the headset's runtime names the GPU it composites on; only that one will do.
    const auto& pick = GetVulkanDeviceRequest().pickPhysicalDevice;
    const VkPhysicalDevice required = pick ? reinterpret_cast<VkPhysicalDevice>(static_cast<std::uintptr_t>(pick(reinterpret_cast<std::uintptr_t>(m_instance)))) : VK_NULL_HANDLE;
    int bestScore = -1;
    struct Seen { std::string line; bool gpu; };
    std::vector<Seen> seen; // every device and why it was or was not usable (printed when the choice looks wrong)
    std::string rejected;
    bool rejectedGpu = false;
    for (VkPhysicalDevice d : devices) {
        VkPhysicalDeviceProperties p{};
        m_api.vkGetPhysicalDeviceProperties(d, &p);
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f.pNext = &f13;
        m_api.vkGetPhysicalDeviceFeatures2(d, &f);
        std::uint32_t qCount = 0;
        m_api.vkGetPhysicalDeviceQueueFamilyProperties(d, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qCount);
        m_api.vkGetPhysicalDeviceQueueFamilyProperties(d, &qCount, queues.data());
        std::uint32_t family = qCount;
        for (std::uint32_t i = 0; i < qCount; ++i) {
            if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) { family = i; break; }
        }
        std::string missing;
        if (required && d != required) { missing += "not the GPU the VR runtime uses "; }
        if (p.apiVersion < VK_API_VERSION_1_3) {
            missing += "Vulkan " + std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." + std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) +
                       " (needs 1.3) ";
        }
        if (!f13.dynamicRendering) { missing += "no dynamicRendering "; }
        if (!f13.synchronization2) { missing += "no synchronization2 "; }
        if (family == qCount) { missing += "no graphics+compute queue "; }
        const bool gpu = p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
        const char* type = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? "discrete GPU" : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated GPU"
                         : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? "virtual GPU" : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "CPU" : "other";
        seen.push_back({std::string(p.deviceName) + " [" + type + ", driver Vulkan " + std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." +
                            std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) + "." + std::to_string(VK_API_VERSION_PATCH(p.apiVersion)) + "]: " +
                            (missing.empty() ? std::string("usable") : "rejected - " + missing),
                        gpu});
        if (!missing.empty()) {
            rejectedGpu = rejectedGpu || gpu;
            rejected += std::string(rejected.empty() ? "" : ", ") + p.deviceName + " (" + missing + ")";
            continue;
        }
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
                  : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 2 : 1;
        if (wanted && std::string_view(p.deviceName).find(wanted) != std::string_view::npos) { score += 100; }
        if (score > bestScore) {
            bestScore = score, m_physical = d, m_queueFamily = family, m_props = p, m_deviceName = p.deviceName;
            m_timestamps = queues[family].timestampValidBits > 0 && p.limits.timestampPeriod > 0.0f;
        }
    }
    const char* debug = std::getenv("MACRO_RENDER_DEBUG");
    const bool onCpu = m_physical && m_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    if (rejectedGpu || onCpu || (debug && std::atoi(debug) > 0)) {
        LogPrintf(LogLevel::Warning, "[vulkan] devices (MACRO_VK_DEVICE=<part of a name> picks one):\n");
        for (const Seen& d : seen) { LogPrintf(LogLevel::Warning, "[vulkan]   %s\n", d.line.c_str()); }
        if (m_physical) { LogPrintf(LogLevel::Warning, "[vulkan] using %s\n", m_deviceName.c_str()); }
        if (onCpu) { // a GPU driver that fails to start never appears in the list at all (the loader drops it)
            LogPrintf(LogLevel::Warning, "[vulkan] warning: running on a CPU emulation. If this machine has a GPU, its Vulkan driver failed to start:\n"
                                 "[vulkan]   run `vulkaninfo --summary` and look for errors above the device list (Linux: render-node\n"
                                 "[vulkan]   permissions, or ROCm's older libdrm_amdgpu shadowing the system one - see docs/design/GpuInterface.md).\n");
        }
    }
    if (!m_physical) { error = devices.empty() ? "no Vulkan devices" : "no suitable Vulkan device: " + rejected; return false; }
    m_api.vkGetPhysicalDeviceMemoryProperties(m_physical, &m_memory);
    return true;
}

bool VulkanBackend::CreateDevice(std::string& error) {
    std::uint32_t count = 0;
    m_api.vkEnumerateDeviceExtensionProperties(m_physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    m_api.vkEnumerateDeviceExtensionProperties(m_physical, nullptr, &count, available.data());
    for (const auto& e : available) { m_deviceExtensions.emplace_back(e.extensionName); } // (Capabilities)
    std::vector<const char*> extensions;
    for (const auto& e : available) { // MoltenVK: must be enabled when present
        if (std::strcmp(e.extensionName, "VK_KHR_portability_subset") == 0) { extensions.push_back("VK_KHR_portability_subset"); }
        if (m_surfaceExtensions && std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
            extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME), m_swapchainExtension = true;
        }
        if (m_surfaceExtensions && std::strcmp(e.extensionName, "VK_EXT_hdr_metadata") == 0) { extensions.push_back("VK_EXT_hdr_metadata"), m_hdrMetadata = true; }
    }
    for (const std::string& e : GetVulkanDeviceRequest().deviceExtensions) { // VR's needs
        if (std::none_of(available.begin(), available.end(), [&](const VkExtensionProperties& a) { return e == a.extensionName; })) {
            error = "Vulkan device extension " + e + " (needed by VR) is not available";
            return false;
        }
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* x) { return e == x; })) { extensions.push_back(e.c_str()); }
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = m_queueFamily;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &f13;
    { // native textures (TextureMode::Filtered) need an array of sampled images indexed per draw
        VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        m_api.vkGetPhysicalDeviceFeatures2(m_physical, &have);
        const VkPhysicalDeviceLimits& l = m_props.limits;
        const char* off = std::getenv("MACRO_GFX_NATIVE_TEXTURES"); // "0": Exact everywhere (A/B comparisons)
        m_nativeSupported = have.features.shaderSampledImageArrayDynamicIndexing && l.maxPerStageDescriptorSampledImages >= kNativeTextureSlots &&
                            l.maxDescriptorSetSampledImages >= kNativeTextureSlots && !(off && off[0] == '0');
        features.features.shaderSampledImageArrayDynamicIndexing = m_nativeSupported ? VK_TRUE : VK_FALSE;
        features.features.fragmentStoresAndAtomics = have.features.fragmentStoresAndAtomics; // (per-pixel lists: GpuCapabilities::fragmentStores)
        const char* noBc = std::getenv("MACRO_GFX_NO_BC7");
        m_bc7 = m_nativeSupported && have.features.textureCompressionBC && !(noBc && noBc[0] == '1'); // (BC7 textures: native only)
        features.features.textureCompressionBC = m_bc7 ? VK_TRUE : VK_FALSE;
        m_heapState.nativeTextures = m_nativeSupported;
    }
    // Matrix units (KernelContext::MatMulAcc with half inputs): VK_KHR_cooperative_matrix with a 16x16x16
    // f16*f16+f32->f32 subgroup shape (RDNA3, NVIDIA) and shaderFloat16 (SpirvEmitter.cpp: SetCooperativeMatrixF16).
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coop{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    bool matrix = false;
    if (std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& a) { return std::strcmp(a.extensionName, "VK_KHR_cooperative_matrix") == 0; }) &&
        m_api.vkGetInstanceProcAddr && m_props.apiVersion >= VK_API_VERSION_1_2) {
        const char* off = std::getenv("MACRO_GFX_MATRIX_UNITS"); // "0": the portable form (A/B comparisons)
        const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR>(
            m_api.vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR"));
        VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceCooperativeMatrixFeaturesKHR haveCoop{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
        have12.pNext = &haveCoop;
        VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        have.pNext = &have12;
        m_api.vkGetPhysicalDeviceFeatures2(m_physical, &have);
        std::uint32_t n = 0;
        if (get && !(off && off[0] == '0') && have12.shaderFloat16 && have12.vulkanMemoryModel && haveCoop.cooperativeMatrix && get(m_physical, &n, nullptr) == VK_SUCCESS && n > 0) {
            std::vector<VkCooperativeMatrixPropertiesKHR> props(n, {VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR});
            get(m_physical, &n, props.data());
            for (const auto& p : props) {
                matrix |= p.MSize == 16 && p.NSize == 16 && p.KSize == 16 && p.AType == VK_COMPONENT_TYPE_FLOAT16_KHR && p.BType == VK_COMPONENT_TYPE_FLOAT16_KHR &&
                          p.CType == VK_COMPONENT_TYPE_FLOAT32_KHR && p.ResultType == VK_COMPONENT_TYPE_FLOAT32_KHR && p.scope == VK_SCOPE_SUBGROUP_KHR;
            }
        }
    }
    void** tail = &f12.pNext;
    f13.pNext = &f12;
    if (matrix) {
        extensions.push_back("VK_KHR_cooperative_matrix");
        f12.shaderFloat16 = VK_TRUE;
        f12.vulkanMemoryModel = VK_TRUE; // the matrix-unit SPIR-V declares the Vulkan memory model
        coop.cooperativeMatrix = VK_TRUE;
        *tail = &coop, tail = &coop.pNext;
    }
    // Hardware ray tracing (Op::RayQuery): VK_KHR_ray_query + VK_KHR_acceleration_structure, kernels reach the
    // structure through its device address (OpConvertUToAccelerationStructureKHR: no descriptors to manage).
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    {
        auto has = [&](const char* name) { return std::any_of(available.begin(), available.end(), [&](const VkExtensionProperties& a) { return std::strcmp(a.extensionName, name) == 0; }); };
        const char* off = std::getenv("MACRO_GFX_RAY_QUERY"); // "0": the BVH walk in compute (A/B comparisons)
        if (has("VK_KHR_ray_query") && has("VK_KHR_acceleration_structure") && has("VK_KHR_deferred_host_operations") &&
            m_props.apiVersion >= VK_API_VERSION_1_2 && !(off && off[0] == '0')) {
            VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceAccelerationStructureFeaturesKHR haveAccel{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
            VkPhysicalDeviceRayQueryFeaturesKHR haveRay{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
            have12.pNext = &haveAccel, haveAccel.pNext = &haveRay;
            VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            have.pNext = &have12;
            m_api.vkGetPhysicalDeviceFeatures2(m_physical, &have);
            m_rayQuery = have12.bufferDeviceAddress && haveAccel.accelerationStructure && haveRay.rayQuery;
        }
        if (m_rayQuery) {
            extensions.push_back("VK_KHR_ray_query"), extensions.push_back("VK_KHR_acceleration_structure");
            extensions.push_back("VK_KHR_deferred_host_operations");
            f12.bufferDeviceAddress = VK_TRUE;
            accel.accelerationStructure = VK_TRUE, rayQuery.rayQuery = VK_TRUE;
            *tail = &accel, accel.pNext = &rayQuery, tail = &rayQuery.pNext;
        }
    }
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    if (features.features.fragmentStoresAndAtomics && std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& a) { return std::strcmp(a.extensionName, "VK_EXT_fragment_shader_interlock") == 0; })) {
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &have;
        m_api.vkGetPhysicalDeviceFeatures2(m_physical, &query);
        if (have.fragmentShaderPixelInterlock) { // KernelContext::Interlock (order-independent transparency keeps the nearest layers)
            extensions.push_back("VK_EXT_fragment_shader_interlock"), m_interlock = true;
            interlock.fragmentShaderPixelInterlock = VK_TRUE;
            *tail = &interlock, tail = &interlock.pNext;
        }
    }
    SetFragmentInterlock(m_interlock);
    VkPhysicalDeviceMemoryPriorityFeaturesEXT memoryPriority{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    { // GPU memory budget / priority / pageable (all optional; MACRO_GFX_MEMORY_EXT=0 leaves them off)
        auto has = [&](const char* name) { return std::any_of(available.begin(), available.end(), [&](const VkExtensionProperties& a) { return std::strcmp(a.extensionName, name) == 0; }); };
        const char* off = std::getenv("MACRO_GFX_MEMORY_EXT");
        const bool allowed = !(off && off[0] == '0') && m_api.vkGetInstanceProcAddr;
        if (allowed && has("VK_EXT_memory_budget")) {
            m_getMemoryProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(m_api.vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceMemoryProperties2"));
            if (m_getMemoryProperties2) { extensions.push_back("VK_EXT_memory_budget"), m_memoryBudget = true; }
        }
        if (allowed && has("VK_EXT_memory_priority")) {
            VkPhysicalDeviceMemoryPriorityFeaturesEXT havePriority{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
            VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT havePageable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
            const bool pageableListed = has("VK_EXT_pageable_device_local_memory");
            if (pageableListed) { havePriority.pNext = &havePageable; }
            VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            have.pNext = &havePriority;
            m_api.vkGetPhysicalDeviceFeatures2(m_physical, &have);
            if (havePriority.memoryPriority) {
                extensions.push_back("VK_EXT_memory_priority"), m_memoryPriority = true;
                memoryPriority.memoryPriority = VK_TRUE;
                *tail = &memoryPriority, tail = &memoryPriority.pNext;
                if (pageableListed && havePageable.pageableDeviceLocalMemory) {
                    extensions.push_back("VK_EXT_pageable_device_local_memory");
                    pageable.pageableDeviceLocalMemory = VK_TRUE;
                    *tail = &pageable, tail = &pageable.pNext;
                }
            }
        }
    }
    { const char* force = std::getenv("MACRO_GFX_MATRIX_UNITS"); SetCooperativeMatrixF16(matrix || (force && force[0] == 'f')); } // ("force": emit them anyway, to validate the SPIR-V)
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &features;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = std::uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (m_api.vkCreateDevice(m_physical, &info, nullptr, &m_device) != VK_SUCCESS) { error = "vkCreateDevice failed"; return false; }
    if (!m_api.LoadDevice(m_device)) { error = "missing Vulkan device functions"; return false; }
    if (m_rayQuery && (!m_api.vkGetBufferDeviceAddress || !m_api.vkCreateAccelerationStructureKHR || !m_api.vkCmdBuildAccelerationStructuresKHR ||
                       !m_api.vkGetAccelerationStructureBuildSizesKHR || !m_api.vkGetAccelerationStructureDeviceAddressKHR || !m_api.vkDestroyAccelerationStructureKHR)) {
        LogPrintf(LogLevel::Warning, "[vulkan] ray query functions missing: ray tracing walks a BVH in compute instead\n");
        m_rayQuery = false;
    }
    m_api.vkGetDeviceQueue(m_device, m_queueFamily, 0, &m_queue);
    return true;
}

bool VulkanBackend::CreateShared(std::string& error) {
    // One descriptor (the heap) and a 4-byte push constant (the root offset) for every pipeline.
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kAllStages, nullptr};
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    if (m_api.vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_setLayout) != VK_SUCCESS) { error = "descriptor set layout failed"; return false; }
    if (m_nativeSupported) { // set 1: the native textures and their sampler (trilinear, clamped: as SampleUV clamps)
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = VK_LOD_CLAMP_NONE;
        if (m_api.vkCreateSampler(m_device, &si, nullptr, &m_sampler) != VK_SUCCESS) { error = "sampler failed"; return false; }
        const VkDescriptorSetLayoutBinding tb[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kNativeTextureSlots, kAllStages, nullptr},
                                                    {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, kAllStages, &m_sampler}};
        VkDescriptorSetLayoutCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ti.bindingCount = 2;
        ti.pBindings = tb;
        if (m_api.vkCreateDescriptorSetLayout(m_device, &ti, nullptr, &m_textureSetLayout) != VK_SUCCESS) { error = "texture set layout failed"; return false; }
    }
    const VkDescriptorSetLayout setLayouts[2] = {m_setLayout, m_textureSetLayout};
    VkPushConstantRange root{kAllStages, 0, 4};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = m_nativeSupported ? 2 : 1;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &root;
    if (m_api.vkCreatePipelineLayout(m_device, &layoutInfo, nullptr, &m_layout) != VK_SUCCESS) { error = "pipeline layout failed"; return false; }
    const VkDescriptorPoolSize poolSizes[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kNativeTextureSlots},
                                               {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = m_nativeSupported ? 2 : 1;
    poolInfo.poolSizeCount = m_nativeSupported ? 3 : 1;
    poolInfo.pPoolSizes = poolSizes;
    if (m_api.vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_pool) != VK_SUCCESS) { error = "descriptor pool failed"; return false; }
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = m_pool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &m_setLayout;
    if (m_api.vkAllocateDescriptorSets(m_device, &alloc, &m_set) != VK_SUCCESS) { error = "descriptor set allocation failed"; return false; }
    if (m_nativeSupported) {
        alloc.pSetLayouts = &m_textureSetLayout;
        if (m_api.vkAllocateDescriptorSets(m_device, &alloc, &m_textureSet) != VK_SUCCESS) { error = "texture set allocation failed"; return false; }
        VkImageCreateInfo di{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; // every slot starts as a 1x1 image (all must be valid)
        di.imageType = VK_IMAGE_TYPE_2D, di.format = VK_FORMAT_R8G8B8A8_UNORM, di.extent = {1, 1, 1}, di.mipLevels = 1, di.arrayLayers = 1;
        di.samples = VK_SAMPLE_COUNT_1_BIT, di.tiling = VK_IMAGE_TILING_OPTIMAL, di.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!CreateTarget(di, VK_IMAGE_ASPECT_COLOR_BIT, m_nativeDummy.t)) { error = "texture placeholder failed"; return false; }
        for (std::uint32_t i = 0; i < kNativeTextureSlots; ++i) { WriteNativeDescriptor(i, m_nativeDummy.t.view); }
    }

    for (FrameSlot& slot : m_slots) {
        VkCommandPoolCreateInfo poolCreate{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolCreate.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolCreate.queueFamilyIndex = m_queueFamily;
        if (m_api.vkCreateCommandPool(m_device, &poolCreate, nullptr, &slot.pool) != VK_SUCCESS) { error = "command pool failed"; return false; }
        VkCommandBufferAllocateInfo cmdAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cmdAlloc.commandPool = slot.pool;
        cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmdAlloc.commandBufferCount = 1;
        if (m_api.vkAllocateCommandBuffers(m_device, &cmdAlloc, &slot.cmd) != VK_SUCCESS) { error = "command buffer allocation failed"; return false; }
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (m_api.vkCreateFence(m_device, &fenceInfo, nullptr, &slot.fence) != VK_SUCCESS ||
            m_api.vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, &slot.acquired) != VK_SUCCESS) { error = "fence / semaphore creation failed"; return false; }
    }

    auto module = [&](const std::uint32_t* words, std::size_t bytes) {
        DumpSpirv(words, bytes, "builtin");
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = bytes;
        info.pCode = words;
        VkShaderModule m = VK_NULL_HANDLE;
        m_api.vkCreateShaderModule(m_device, &info, nullptr, &m);
        return m;
    };
    VkPipelineCacheCreateInfo cacheInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    m_api.vkCreatePipelineCache(m_device, &cacheInfo, nullptr, &m_pipelineCache);
    m_rasterVs = module(kRasterVertexSpirv, sizeof(kRasterVertexSpirv));
    m_rasterFs = module(kRasterFragmentSpirv, sizeof(kRasterFragmentSpirv));
    if (!m_rasterVs || !m_rasterFs) { error = "raster shader modules failed"; return false; }
    return true;
}

void VulkanBackend::Destroy() {
    if (m_device) {
        FinishAll(); // pending ReadbackLater callbacks still get their pixels
        m_api.vkDeviceWaitIdle(m_device);
        for (auto& [k, p] : m_kernels) { m_api.vkDestroyPipeline(m_device, p.pipeline, nullptr); }
        for (auto& [k, p] : m_rasterPipelines) { m_api.vkDestroyPipeline(m_device, p, nullptr); }
        for (auto& [k, p] : m_programs) { m_api.vkDestroyPipeline(m_device, p, nullptr); }
        for (auto* targets : {&m_targets}) {
            for (auto& [k, t] : *targets) {
                m_api.vkDestroyImageView(m_device, t.view, nullptr);
                m_api.vkDestroyImage(m_device, t.image, nullptr);
                m_api.vkFreeMemory(m_device, t.memory, nullptr);
            }
        }
        for (auto& [k, t] : m_depthTargets) {
            m_api.vkDestroyImageView(m_device, t.view, nullptr);
            m_api.vkDestroyImage(m_device, t.image, nullptr);
            m_api.vkFreeMemory(m_device, t.memory, nullptr);
        }
        DetachWindow();
        for (const StagingImage& st : m_exportStagings) {
            m_api.vkDestroyImage(m_device, st.image, nullptr);
            m_api.vkFreeMemory(m_device, st.memory, nullptr);
        }
        for (auto& [k, r] : m_rayScenes) { DestroyRayScene(r); }
        m_rayScenes.clear();
        DestroyBuffer(m_heap);
        for (FrameSlot& slot : m_slots) {
            for (GpuBuffer& b : slot.retired) { DestroyBuffer(b); }
            for (VkAccelerationStructureKHR a : slot.retiredAccel) { m_api.vkDestroyAccelerationStructureKHR(m_device, a, nullptr); }
            DestroyBuffer(slot.upload), DestroyBuffer(slot.readback), DestroyBuffer(slot.indirect);
            if (slot.queries) { m_api.vkDestroyQueryPool(m_device, slot.queries, nullptr); }
            m_api.vkDestroySemaphore(m_device, slot.acquired, nullptr);
            m_api.vkDestroyFence(m_device, slot.fence, nullptr);
            m_api.vkDestroyCommandPool(m_device, slot.pool, nullptr);
        }
        if (m_pipelineCache) { m_api.vkDestroyPipelineCache(m_device, m_pipelineCache, nullptr); }
        m_api.vkDestroyShaderModule(m_device, m_rasterVs, nullptr);
        m_api.vkDestroyShaderModule(m_device, m_rasterFs, nullptr);
        auto destroyNative = [&](NativeTexture& n) {
            if (n.t.image) { m_api.vkDestroyImageView(m_device, n.t.view, nullptr), m_api.vkDestroyImage(m_device, n.t.image, nullptr), m_api.vkFreeMemory(m_device, n.t.memory, nullptr); }
        };
        destroyNative(m_nativeDummy);
        for (NativeTexture& n : m_native) { destroyNative(n); }
        if (m_sampler) { m_api.vkDestroySampler(m_device, m_sampler, nullptr); }
        if (m_textureSetLayout) { m_api.vkDestroyDescriptorSetLayout(m_device, m_textureSetLayout, nullptr); }
        m_api.vkDestroyDescriptorPool(m_device, m_pool, nullptr);
        m_api.vkDestroyPipelineLayout(m_device, m_layout, nullptr);
        m_api.vkDestroyDescriptorSetLayout(m_device, m_setLayout, nullptr);
        m_api.vkDestroyDevice(m_device, nullptr);
        m_device = VK_NULL_HANDLE;
    }
    if (m_instance) {
        if (m_messenger) { m_api.vkDestroyDebugUtilsMessengerEXT(m_instance, m_messenger, nullptr); }
        m_api.vkDestroyInstance(m_instance, nullptr);
        m_instance = VK_NULL_HANDLE;
    }
    m_api.Unload();
}

// ---------------------------------------------------------------------------------------------- resources

std::uint32_t VulkanBackend::MemoryType(std::uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const {
    std::uint32_t fallback = ~0u;
    for (std::uint32_t i = 0; i < m_memory.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags f = m_memory.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || (f & required) != required) { continue; }
        if ((f & preferred) == preferred) { return i; }
        if (fallback == ~0u) { fallback = i; }
    }
    return fallback;
}

bool VulkanBackend::CreateBuffer(GpuBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, bool deviceAddress) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    if (m_api.vkCreateBuffer(m_device, &info, nullptr, &b.buffer) != VK_SUCCESS) { return false; }
    VkMemoryRequirements req{};
    m_api.vkGetBufferMemoryRequirements(m_device, b.buffer, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = hostVisible ? MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                                     usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0)
                                        : MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT; // (buffers whose address kernels or ray tracing builds use)
    if (deviceAddress) { alloc.pNext = &flags; }
    VkMemoryPriorityAllocateInfoEXT priority{VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT};
    priority.priority = hostVisible ? 0.5f : 1.0f; // device-local (the heap): evicted last
    if (m_memoryPriority) { priority.pNext = alloc.pNext, alloc.pNext = &priority; }
    // Every failure releases what was made (audit F-002 / F-009): the caller sees an empty buffer and false.
    if (alloc.memoryTypeIndex == ~0u || m_api.vkAllocateMemory(m_device, &alloc, nullptr, &b.memory) != VK_SUCCESS ||
        m_api.vkBindBufferMemory(m_device, b.buffer, b.memory, 0) != VK_SUCCESS ||
        (hostVisible && (m_api.vkMapMemory(m_device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped) != VK_SUCCESS || !b.mapped))) {
        DestroyBuffer(b);
        return false;
    }
    b.size = size;
    return true;
}

void VulkanBackend::DestroyBuffer(GpuBuffer& b) {
    if (!m_device) { b = {}; return; } // (after Destroy: the device and everything on it are gone)
    if (b.buffer) { m_api.vkDestroyBuffer(m_device, b.buffer, nullptr); }
    if (b.memory) { m_api.vkFreeMemory(m_device, b.memory, nullptr); } // unmapped implicitly
    b = {};
}

bool VulkanBackend::CreateTarget(VkImageCreateInfo info, VkImageAspectFlags aspect, Target& t) {
    if (m_api.vkCreateImage(m_device, &info, nullptr, &t.image) != VK_SUCCESS) { t = {}; return false; }
    VkMemoryRequirements req{};
    m_api.vkGetImageMemoryRequirements(m_device, t.image, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryPriorityAllocateInfoEXT priority{VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT};
    priority.priority = 1.0f; // render targets: evicted last
    if (m_memoryPriority) { alloc.pNext = &priority; }
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    bool ok = alloc.memoryTypeIndex != ~0u && m_api.vkAllocateMemory(m_device, &alloc, nullptr, &t.memory) == VK_SUCCESS &&
              m_api.vkBindImageMemory(m_device, t.image, t.memory, 0) == VK_SUCCESS;
    view.image = t.image;
    ok = ok && m_api.vkCreateImageView(m_device, &view, nullptr, &t.view) == VK_SUCCESS;
    if (!ok) { // release whatever was made (audit F-004)
        if (t.view) { m_api.vkDestroyImageView(m_device, t.view, nullptr); }
        if (t.image) { m_api.vkDestroyImage(m_device, t.image, nullptr); }
        if (t.memory) { m_api.vkFreeMemory(m_device, t.memory, nullptr); }
        t = {};
    }
    return ok;
}

bool VulkanBackend::CreateNative(std::uint32_t index, const ImageDesc& desc) {
    if (m_native.size() <= index) { m_native.resize(index + 1); }
    NativeTexture& n = m_native[index];
    if (n.t.image) { // resized or re-formatted (rare): the caller waited for the frames in flight
        m_api.vkDestroyImageView(m_device, n.t.view, nullptr), m_api.vkDestroyImage(m_device, n.t.image, nullptr), m_api.vkFreeMemory(m_device, n.t.memory, nullptr);
        n.t = {};
    }
    n.desc = desc;
    n.levels = std::uint32_t(std::bit_width(std::max(desc.width, desc.height)));
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = desc.format == Format::SRGBA8 ? VK_FORMAT_R8G8B8A8_SRGB : desc.format == Format::BC7 ? VK_FORMAT_BC7_UNORM_BLOCK
                : desc.format == Format::BC7SRGB ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_UNORM; // sRGB: decoded by the sampler
    info.extent = {desc.width, desc.height, 1};
    info.mipLevels = n.levels, info.arrayLayers = 1, info.samples = VK_SAMPLE_COUNT_1_BIT, info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!CreateTarget(info, VK_IMAGE_ASPECT_COLOR_BIT, n.t)) { return false; }
    m_api.vkDestroyImageView(m_device, n.t.view, nullptr); // (CreateTarget's view has one level: remade for all of them)
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = n.t.image, view.viewType = VK_IMAGE_VIEW_TYPE_2D, view.format = info.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, n.levels, 0, 1};
    if (m_api.vkCreateImageView(m_device, &view, nullptr, &n.t.view) != VK_SUCCESS) {
        n.t.view = VK_NULL_HANDLE;
        m_api.vkDestroyImage(m_device, n.t.image, nullptr), m_api.vkFreeMemory(m_device, n.t.memory, nullptr);
        n.t = {};
        return false;
    }
    return true;
}

void VulkanBackend::WriteNativeDescriptor(std::uint32_t index, VkImageView view) {
    VkDescriptorImageInfo image{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = m_textureSet, write.dstBinding = 0, write.dstArrayElement = index;
    write.descriptorCount = 1, write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, write.pImageInfo = &image;
    m_api.vkUpdateDescriptorSets(m_device, 1, &write, 0, nullptr);
}

void VulkanBackend::LevelBarrier(VkImage image, std::uint32_t level, std::uint32_t count, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                                 VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage, b.srcAccessMask = srcAccess, b.dstStageMask = dstStage, b.dstAccessMask = dstAccess;
    b.oldLayout = from, b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    m_api.vkCmdPipelineBarrier2(m_cmd, &dep);
}

/// Level 0 from the upload buffer, then each level a linear 2x2 blit of the one above (sRGB images: in linear light).
void VulkanBackend::RecordNativeUpload(VkBuffer upload, VkDeviceSize offset, const NativeTexture& n) {
    constexpr auto kAll = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    constexpr auto kTransfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    LevelBarrier(n.t.image, 0, n.levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kAll, 0, kTransfer, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (IsCompressed(n.desc.format)) { // every level given, as blocks one after another (CompressedWords): copied, not blitted
        std::vector<VkBufferImageCopy> regions;
        VkDeviceSize at = offset;
        std::uint32_t w = n.desc.width, h = n.desc.height;
        for (std::uint32_t l = 0; l < n.levels; ++l, w = std::max(w / 2, 1u), h = std::max(h / 2, 1u)) {
            VkBufferImageCopy r{};
            r.bufferOffset = at, r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1}, r.imageExtent = {w, h, 1};
            regions.push_back(r);
            at += VkDeviceSize((w + 3) / 4) * ((h + 3) / 4) * 16;
        }
        m_api.vkCmdCopyBufferToImage(m_cmd, upload, n.t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, std::uint32_t(regions.size()), regions.data());
        LevelBarrier(n.t.image, 0, n.levels, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT, kAll, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        return;
    }
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {n.desc.width, n.desc.height, 1};
    m_api.vkCmdCopyBufferToImage(m_cmd, upload, n.t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    std::int32_t w = std::int32_t(n.desc.width), h = std::int32_t(n.desc.height);
    for (std::uint32_t l = 1; l < n.levels; ++l) {
        LevelBarrier(n.t.image, l - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kTransfer, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     kTransfer, VK_ACCESS_2_TRANSFER_READ_BIT);
        const std::int32_t nw = std::max(w / 2, 1), nh = std::max(h / 2, 1);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1};
        blit.srcOffsets[1] = {w, h, 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        blit.dstOffsets[1] = {nw, nh, 1};
        m_api.vkCmdBlitImage(m_cmd, n.t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, n.t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        w = nw, h = nh;
    }
    if (n.levels > 1) {
        LevelBarrier(n.t.image, 0, n.levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer,
                     VK_ACCESS_2_TRANSFER_READ_BIT, kAll, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    LevelBarrier(n.t.image, n.levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, kAll, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

Target& VulkanBackend::RasterTarget(const ImageDesc& d) {
    const std::uint64_t key = (std::uint64_t(d.width) << 32) | (std::uint64_t(d.height) << 8) | std::uint64_t(d.format);
    auto it = m_targets.find(key);
    if (it != m_targets.end()) { return it->second; }
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = ToVk(d.format);
    info.extent = {d.width, d.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Target t;
    if (!CreateTarget(info, VK_IMAGE_ASPECT_COLOR_BIT, t)) { static Target none; none = {}; return none; } // not cached: retried
    return m_targets.emplace(key, t).first->second;
}

Target& VulkanBackend::DepthTarget(const std::string& name, std::uint32_t width, std::uint32_t height) {
    const std::uint64_t size = (std::uint64_t(width) << 32) | height;
    // Looked up every mesh pass: by (name view, size), no string made unless the target is new.
    auto it = m_depthTargets.lower_bound(std::pair<std::string_view, std::uint64_t>(name, size));
    if (it != m_depthTargets.end() && it->first.first == name && it->first.second == size) { return it->second; }
    const auto key = std::make_pair(name, size);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_D32_SFLOAT; // required by Vulkan for depth attachments
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    Target t;
    if (!CreateTarget(info, VK_IMAGE_ASPECT_DEPTH_BIT, t)) { static Target none; none = {}; return none; }
    return m_depthTargets.emplace(key, t).first->second;
}

const ComputePipeline& VulkanBackend::Kernel(const Step& s, const Plan& plan, std::uint32_t native) {
    std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(s.desc.format) * 0x9e3779b97f4a7c15ull) ^ (std::uint64_t(s.storage) << 56) ^
                        (s.kind == StepKind::Compute ? 0x8000000000000000ull : 0u) ^ (StorageBoundsChecks() ? 0u : 0x5bd1e995ull << 20);
    for (std::uint32_t in : s.inputs) { key = key * 31 + std::uint64_t(plan.buffers[in].format) + 1; }
    key = key * 31 + native;
    auto it = m_kernels.find(key);
    if (it != m_kernels.end()) { it->second.lastUsed = m_frameNumber; return it->second; } // (the common case: no allocation)
    std::vector<Format> inputs;
    for (std::uint32_t in : s.inputs) { inputs.push_back(plan.buffers[in].format); }
    const KernelSpirv spirv = EmitKernelSpirv(s.kernel, inputs, s.desc.format, s.storage, s.kind == StepKind::Compute, native); // microseconds: no stutter
    if (const char* dir = std::getenv("MACRO_GFX_DUMP_SPIRV")) { // (debugging: spirv-val / spirv-dis the kernels)
        static int counter = 0;
        const std::string path = std::string(dir) + "/kernel" + std::to_string(counter++) + ".spv";
        if (std::FILE* file = macro::OpenFileUtf8(path, "wb")) { std::fwrite(spirv.words.data(), 4, spirv.words.size(), file), std::fclose(file); }
    }
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = spirv.words.size() * 4;
    moduleInfo.pCode = spirv.words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    m_api.vkCreateShaderModule(m_device, &moduleInfo, nullptr, &module);
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    info.layout = m_layout;
    ComputePipeline p;
    p.uniforms = spirv.uniforms;
    p.spirv = spirv.words, p.lastUsed = m_frameNumber;
    m_api.vkCreateComputePipelines(m_device, m_pipelineCache, 1, &info, nullptr, &p.pipeline);
    ++m_programsCompiled;
    m_api.vkDestroyShaderModule(m_device, module, nullptr);
    return m_kernels.emplace(key, std::move(p)).first->second;
}

VkPipeline VulkanBackend::RasterPipeline(Blend blend, Format format) {
    const auto key = std::make_pair(int(blend), int(format));
    if (auto it = m_rasterPipelines.find(key); it != m_rasterPipelines.end()) { return it->second; }
    return m_rasterPipelines[key] = GraphicsPipeline(m_rasterVs, m_rasterFs, blend, format);
}

VkPipeline VulkanBackend::ProgramPipeline(const Step& s, const Plan& plan, const FrameNode& node, std::uint32_t native) {
    std::uint64_t key = s.kernel.Hash() ^ (std::uint64_t(s.desc.format) * 0x9e3779b97f4a7c15ull) ^ (std::uint64_t(node.blend) << 40) ^
                        (std::uint64_t(node.varyings) << 48);
    if (node.instanced || node.mesh) { key ^= node.vertexProgram.Hash() * 0xff51afd7ed558ccdull; } // the vertex stage is part of the pipeline
    if (node.mesh) { key ^= (0x5bd1e995ull << 20) ^ (std::uint64_t(node.cull) << 4) ^ (std::uint64_t(node.depthTest) << 6) ^ (std::uint64_t(node.depthWrite) << 7) ^ (std::uint64_t(node.topology) << 9); }
    const std::size_t inputs = s.inputs.size() - (node.hasBase ? 1 : 0);
    for (std::size_t i = 0; i < inputs; ++i) { key = key * 31 + std::uint64_t(plan.buffers[s.inputs[i]].format) + 1; }
    key = (key * 31 + native) * 31 + s.storage;
    if (auto it = m_programs.find(key); it != m_programs.end()) { return it->second; } // (the common case: no allocation)
    std::vector<Format> textures;
    for (std::size_t i = 0; i < inputs; ++i) { textures.push_back(plan.buffers[s.inputs[i]].format); }
    const RasterSpirv spirv = EmitRasterSpirv(s.kernel, textures, node.varyings, node.instanced || node.mesh ? &node.vertexProgram : nullptr, node.mesh, native,
                                              s.storage, node.mesh && node.topology == Topology::Points);
    auto module = [&](const std::vector<std::uint32_t>& words) {
        DumpSpirv(words.data(), words.size() * 4, "draw");
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = words.size() * 4;
        info.pCode = words.data();
        VkShaderModule m = VK_NULL_HANDLE;
        m_api.vkCreateShaderModule(m_device, &info, nullptr, &m);
        return m;
    };
    const VkShaderModule vs = module(spirv.vertex), fs = module(spirv.fragment);
    const VkPipeline pipeline = GraphicsPipeline(vs, fs, node.blend, s.desc.format, node.mesh ? &node : nullptr);
    m_api.vkDestroyShaderModule(m_device, vs, nullptr);
    m_api.vkDestroyShaderModule(m_device, fs, nullptr);
    return m_programs[key] = pipeline;
}

VkPipeline VulkanBackend::GraphicsPipeline(VkShaderModule vs, VkShaderModule fs, Blend blend, Format format, const FrameNode* mesh) {
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr}};
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; // pulled from the heap
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = !mesh || mesh->topology == Topology::Triangles ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                        : mesh->topology == Topology::Lines        ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                                                   : VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = !mesh || mesh->cull == Cull::None || mesh->topology != Topology::Triangles ? VK_CULL_MODE_NONE : mesh->cull == Cull::Back ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_BIT;
    // Front = counter-clockwise in gfx's y-up pixels. Image row 0 is gfx's bottom row but Vulkan's top one, so the
    // framebuffer sees the triangle mirrored: clockwise (TestMeshPass checks culling against the software backend).
    raster.frontFace = mesh ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (mesh) {
        depth.depthTestEnable = mesh->depthTest ? VK_TRUE : VK_FALSE;
        depth.depthWriteEnable = mesh->depthWrite ? VK_TRUE : VK_FALSE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // as the software backend
    }
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (blend != Blend::Opaque) { // same equations as the software backend, alpha channel included
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = blend == Blend::Additive ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        if (blend == Blend::Multiply) { attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR; } // (dst * src + dst * (1 - a), src premultiplied)
        attachment.colorBlendOp = attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo blendState{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blendState.attachmentCount = 1;
    blendState.pAttachments = &attachment;
    const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamics;
    const VkFormat colorFormat = ToVk(format);
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &colorFormat;
    if (mesh) { rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT; }
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blendState;
    if (mesh) { info.pDepthStencilState = &depth; }
    info.pDynamicState = &dynamic;
    info.layout = m_layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    m_api.vkCreateGraphicsPipelines(m_device, m_pipelineCache, 1, &info, nullptr, &pipeline);
    ++m_programsCompiled;
    return pipeline;
}

// ---------------------------------------------------------------------------------------------- recording

void VulkanBackend::Barrier() {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    m_api.vkCmdPipelineBarrier2(m_cmd, &dep);
}

void VulkanBackend::ImageBarrier(VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                                 VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage, b.srcAccessMask = srcAccess, b.dstStageMask = dstStage, b.dstAccessMask = dstAccess;
    b.oldLayout = from, b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    m_api.vkCmdPipelineBarrier2(m_cmd, &dep);
}

void VulkanBackend::Copy(VkBuffer src, VkDeviceSize srcOffset, VkBuffer dst, VkDeviceSize dstOffset, VkDeviceSize bytes) {
    if (bytes == 0) { return; }
    const VkBufferCopy region{srcOffset, dstOffset, bytes};
    m_api.vkCmdCopyBuffer(m_cmd, src, dst, 1, &region);
}

// ---------------------------------------------------------------------------------------------- execution


// ---------------------------------------------------------------------------------------------- hardware ray tracing

VkDeviceAddress VulkanBackend::DeviceAddress(const GpuBuffer& b) {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = b.buffer;
    return m_api.vkGetBufferDeviceAddress(m_device, &info);
}

void VulkanBackend::DestroyRayScene(RayScene& r) {
    if (r.tlas) { m_api.vkDestroyAccelerationStructureKHR(m_device, r.tlas, nullptr); }
    if (r.blas) { m_api.vkDestroyAccelerationStructureKHR(m_device, r.blas, nullptr); }
    for (GpuBuffer* b : {&r.vertices, &r.instance, &r.blasMemory, &r.tlasMemory, &r.scratch}) { DestroyBuffer(*b); }
    r = {};
}

bool VulkanBackend::PrepareRayScene(const std::string& key, const FrameNode& node) {
    RayScene& r = m_rayScenes[key];
    const auto writeHandle = [&] {
        (*node.accelHandle)[0] = std::uint32_t(r.tlasAddress), (*node.accelHandle)[1] = std::uint32_t(r.tlasAddress >> 32);
        (*node.accelHandle)[2] = r.triangles, (*node.accelHandle)[3] = 0;
    };
    if (r.tlas && r.version == node.version) { writeHandle(); return true; }
    if (r.tlas) { // a new version: the old structures may still be read by frames in flight - they retire with this frame's
        // slot (freed once it finishes: on one in-order queue every earlier frame is done by then), no device-wide wait
        FrameSlot& slot = m_slots[(m_frameNumber + kFramesInFlight - 1) % kFramesInFlight]; // (the frame being recorded)
        slot.retiredAccel.push_back(r.tlas), slot.retiredAccel.push_back(r.blas);
        for (GpuBuffer* b : {&r.vertices, &r.instance, &r.blasMemory, &r.tlasMemory, &r.scratch}) {
            if (b->buffer) { slot.retired.push_back(*b); }
        }
        r = {};
    }
    const std::uint32_t triangles = std::uint32_t(node.accelVertices.size() / 9);
    if (triangles == 0) { return false; }
    const VkBufferUsageFlags input = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!CreateBuffer(r.vertices, VkDeviceSize(triangles) * 36, input, true, true)) { DestroyRayScene(r); return false; }
    std::memcpy(r.vertices.mapped, node.accelVertices.data(), std::size_t(triangles) * 36);
    r.triangles = triangles;

    // bottom level: the triangles (opaque, both faces: the Opaque ray flag and no culling)
    VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    geometry.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geometry.geometry.triangles.vertexData.deviceAddress = DeviceAddress(r.vertices);
    geometry.geometry.triangles.vertexStride = 12;
    geometry.geometry.triangles.maxVertex = triangles * 3 - 1;
    geometry.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1, build.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR blasSizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    m_api.vkGetAccelerationStructureBuildSizesKHR(m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &triangles, &blasSizes);
    auto make = [&](GpuBuffer& memory, VkDeviceSize size, VkAccelerationStructureTypeKHR type, VkAccelerationStructureKHR& out) {
        if (!CreateBuffer(memory, size, storage, false, true)) { return false; }
        VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        info.buffer = memory.buffer, info.size = size, info.type = type;
        return m_api.vkCreateAccelerationStructureKHR(m_device, &info, nullptr, &out) == VK_SUCCESS;
    };
    if (!make(r.blasMemory, blasSizes.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, r.blas)) { DestroyRayScene(r); return false; }
    VkAccelerationStructureDeviceAddressInfoKHR addressInfo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    addressInfo.accelerationStructure = r.blas;
    const VkDeviceAddress blasAddress = m_api.vkGetAccelerationStructureDeviceAddressKHR(m_device, &addressInfo);

    // top level: one instance of it, identity transform
    VkAccelerationStructureInstanceKHR instance{};
    instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1.0f;
    instance.mask = 0xFF;
    instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    instance.accelerationStructureReference = blasAddress;
    if (!CreateBuffer(r.instance, sizeof(instance), input, true, true)) { DestroyRayScene(r); return false; }
    std::memcpy(r.instance.mapped, &instance, sizeof(instance));
    VkAccelerationStructureGeometryKHR instances{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    instances.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instances.geometry.instances.data.deviceAddress = DeviceAddress(r.instance);
    VkAccelerationStructureBuildGeometryInfoKHR top = build;
    top.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, top.pGeometries = &instances;
    const std::uint32_t one = 1;
    VkAccelerationStructureBuildSizesInfoKHR tlasSizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    m_api.vkGetAccelerationStructureBuildSizesKHR(m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &top, &one, &tlasSizes);
    if (!make(r.tlasMemory, tlasSizes.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, r.tlas)) { DestroyRayScene(r); return false; }
    addressInfo.accelerationStructure = r.tlas;
    r.tlasAddress = m_api.vkGetAccelerationStructureDeviceAddressKHR(m_device, &addressInfo);
    // one scratch buffer for both builds (they run one after the other), padded to align its address
    const VkDeviceSize scratch = std::max(blasSizes.buildScratchSize, tlasSizes.buildScratchSize) + 256;
    if (!CreateBuffer(r.scratch, scratch, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, true)) { DestroyRayScene(r); return false; }
    r.version = node.version, r.needsBuild = true;
    writeHandle();
    return true;
}

void VulkanBackend::RecordRayBuilds() {
    for (auto& [key, r] : m_rayScenes) {
        if (!r.needsBuild) { continue; }
        const VkDeviceAddress scratch = (DeviceAddress(r.scratch) + 255) & ~VkDeviceAddress(255);
        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometry.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        geometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        geometry.geometry.triangles.vertexData.deviceAddress = DeviceAddress(r.vertices);
        geometry.geometry.triangles.vertexStride = 12;
        geometry.geometry.triangles.maxVertex = r.triangles * 3 - 1;
        geometry.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.dstAccelerationStructure = r.blas;
        build.geometryCount = 1, build.pGeometries = &geometry;
        build.scratchData.deviceAddress = scratch;
        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = r.triangles;
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        m_api.vkCmdBuildAccelerationStructuresKHR(m_cmd, 1, &build, &ranges);
        Barrier(); // the bottom level is done (and the scratch free) before the top level reads it
        VkAccelerationStructureGeometryKHR instances{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        instances.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        instances.geometry.instances.data.deviceAddress = DeviceAddress(r.instance);
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, build.dstAccelerationStructure = r.tlas, build.pGeometries = &instances;
        range.primitiveCount = 1;
        m_api.vkCmdBuildAccelerationStructuresKHR(m_cmd, 1, &build, &ranges);
        Barrier(); // ...and the top level before any kernel traces it
        r.needsBuild = false;
    }
}

void VulkanBackend::Execute(const Plan& plan, const FrameBuilder& frame, FrameOutput& out) {
    if (m_deviceLost) { return; }
    const auto tStart = std::chrono::steady_clock::now(); // CPU-side costs are reported next to the GPU timestamps
    FrameSlot& slot = m_slots[m_frameNumber++ % kFramesInFlight];
    Finish(slot); // the frame that used this slot two frames ago
    m_cmd = slot.cmd;
    slot.indirectUsed = 0;
    const auto tSlot = std::chrono::steady_clock::now();
    const auto& nodes = frame.Nodes();
    auto heapAt = [](std::uint32_t words) { return VkDeviceSize(words) * 4; };

    // 0. Acceleration structures (FrameBuilder::AccelerationStructure): made before the layout stages their
    //    4-word handles, which then hold the structures' addresses; the builds are recorded with the frame below.
    for (const Step& s : plan.steps) {
        if (s.kind != StepKind::Storage || !nodes[s.node].accelHandle) { continue; }
        if (!m_rayQuery || !PrepareRayScene(s.history, nodes[s.node])) {
            LogPrintf(LogLevel::Warning, "[vulkan] cannot build the acceleration structure '%s': frame skipped\n", s.history.c_str());
            return;
        }
    }

    // 1. Heap layout (HeapLayout.cpp, shared with the other GPU backends).
    const bool toWindow = m_surface != VK_NULL_HANDLE; // Present goes to the window, not back to the CPU
    const HeapFrame layout = LayoutHeapFrame(plan, frame, m_heapState, !toWindow);
    out.texturesUploaded = layout.texturesUploaded;
    QueryBudget();
    out.gpuMemoryUsedMB = std::uint32_t(m_usedBytes >> 20), out.gpuMemoryBudgetMB = std::uint32_t(m_budgetBytes >> 20);
    const auto& slotOffset = layout.slotOffset;
    const auto& pendingOffset = layout.pendingOffset;
    const auto& stepData = layout.stepData;
    const auto& staged = layout.staged;
    const auto& readOffset = layout.readOffset;
    const std::uint32_t frameBase = layout.frameBase;
    const std::uint64_t heapBytes = layout.heapBytes;
    const VkDeviceSize readBytes = layout.readBytes;
    auto& histories = m_heapState.histories;
    std::vector<std::string> newlyValid; // histories this frame makes valid (undone if its submit fails)

    // 2. Buffers: grow the heap (keeping history images), this slot's upload and readback buffers.
    GpuBuffer oldHeap{};
    VkDeviceSize keepBytes = 0;
    if (m_heap.size < heapBytes) {
        if (heapBytes > m_props.limits.maxStorageBufferRange) {
            LogPrintf(LogLevel::Warning, "[vulkan] frame needs %llu bytes of heap, the device allows %u\n", (unsigned long long)heapBytes, m_props.limits.maxStorageBufferRange);
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        FinishAll(); // the descriptor set is rewritten below: no frame may still be using it
        oldHeap = m_heap;
        keepBytes = std::min<VkDeviceSize>(oldHeap.size, VkDeviceSize(m_heapState.persistentEnd) * 4);
        m_heap = {};
        VkDeviceSize size = std::min<VkDeviceSize>(m_props.limits.maxStorageBufferRange, std::max<VkDeviceSize>(heapBytes + heapBytes / 2, 1u << 20));
        m_budgetFrame = ~0ull, QueryBudget();
        if (m_budgetBytes > 0) { // the 50% headroom only as far as the budget goes (past it the system evicts or fails)
            const std::uint64_t room = m_budgetBytes > m_usedBytes ? m_budgetBytes - m_usedBytes + oldHeap.size : oldHeap.size;
            if (size > room) { size = std::max<VkDeviceSize>(heapBytes, room); }
            if (heapBytes > room) {
                LogPrintf(LogLevel::Warning, "[vulkan] the heap (%llu MB) goes past the GPU memory budget (%llu of %llu MB used)\n", (unsigned long long)(heapBytes >> 20),
                          (unsigned long long)(m_usedBytes >> 20), (unsigned long long)(m_budgetBytes >> 20));
            }
        }
        if (!CreateBuffer(m_heap, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, false)) {
            LogPrintf(LogLevel::Warning, "[vulkan] out of GPU memory for a %llu-byte heap: frame skipped\n", (unsigned long long)size); // audit F-003
            m_heap = oldHeap;
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        VkDescriptorBufferInfo bufferInfo{m_heap.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_set;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfo;
        m_api.vkUpdateDescriptorSets(m_device, 1, &write, 0, nullptr);
    }
    const VkDeviceSize uploadBytes = std::max<VkDeviceSize>(UploadWords(layout) * 4, 16);
    // Grown with room to spare; a big one-off upload (a scene's textures) is not kept: shrunk when 4x too big.
    const bool shrink = slot.upload.size > (VkDeviceSize(16) << 20) && slot.upload.size > uploadBytes * 4;
    if (slot.upload.size < uploadBytes || shrink) { // the slot's previous frame has finished: its buffers are free
        DestroyBuffer(slot.upload);
        const VkDeviceSize spare = uploadBytes > (VkDeviceSize(64) << 20) ? 0 : uploadBytes / 2; // (big: exact)
        if (!CreateBuffer(slot.upload, uploadBytes + spare, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) {
            LogPrintf(LogLevel::Warning, "[vulkan] cannot allocate the upload buffer: frame skipped\n");
            if (oldHeap.buffer) { DestroyBuffer(oldHeap); }
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
    }
    std::vector<HeapCopy> uploadCopies, textureCopies;
    WriteUploads(layout, static_cast<std::uint32_t*>(slot.upload.mapped), uploadCopies, &textureCopies);
    for (const HeapBulk& b : layout.bulk) { // native textures new or resized: images and descriptors before recording
        if (b.texture == ~0u) { continue; }
        if (b.texture < m_native.size() && m_native[b.texture].t.image && m_native[b.texture].desc == b.desc) { continue; }
        FinishAll(); // no frame in flight may use the descriptor set while it is written
        if (!CreateNative(b.texture, b.desc)) {
            LogPrintf(LogLevel::Warning, "[vulkan] cannot allocate a %ux%u texture: frame skipped\n", b.desc.width, b.desc.height);
            if (oldHeap.buffer) { DestroyBuffer(oldHeap); }
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
        WriteNativeDescriptor(b.texture, m_native[b.texture].t.view);
    }
    if (slot.readback.size < std::max<VkDeviceSize>(readBytes, 16)) {
        DestroyBuffer(slot.readback);
        if (!CreateBuffer(slot.readback, std::max<VkDeviceSize>(readBytes, 16), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) {
            LogPrintf(LogLevel::Warning, "[vulkan] cannot allocate the readback buffer: frame skipped\n");
            if (oldHeap.buffer) { DestroyBuffer(oldHeap); }
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
    }
    // Every render target this frame draws into, made now: a failed allocation skips the frame before any command
    // uses a null image (audit F-004); failed targets are not cached, so a later frame tries again.
    for (const Step& s : plan.steps) {
        if (s.kind != StepKind::Raster) { continue; }
        const FrameNode& node = frame.Nodes()[s.node];
        if (!RasterTarget(s.desc).view || (node.mesh && !DepthTarget(node.depthName, s.desc.width, s.desc.height).view)) {
            LogPrintf(LogLevel::Warning, "[vulkan] cannot allocate a %ux%u render target: frame skipped\n", s.desc.width, s.desc.height);
            if (oldHeap.buffer) { DestroyBuffer(oldHeap); }
            AbandonHeapFrame(m_heapState, layout);
            return;
        }
    }
    const std::uint32_t timedSteps = std::uint32_t(std::count_if(plan.steps.begin(), plan.steps.end(), [](const Step& s) {
        return s.kind == StepKind::Kernel || s.kind == StepKind::Raster || s.kind == StepKind::Compute;
    }));
    if (m_timestamps && slot.queryCount < 2 * timedSteps) {
        if (slot.queries) { m_api.vkDestroyQueryPool(m_device, slot.queries, nullptr); }
        slot.queries = VK_NULL_HANDLE, slot.queryCount = 0; // (no destroyed handle left behind if creation fails)
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP;
        q.queryCount = std::max(64u, 2 * timedSteps);
        if (m_api.vkCreateQueryPool(m_device, &q, nullptr, &slot.queries) == VK_SUCCESS) { slot.queryCount = q.queryCount; }
        else { slot.queries = VK_NULL_HANDLE; } // this frame goes untimed
    }
    // The swapchain image comes last: acquiring can wait for the display (VSync), so everything above runs first.
    const bool presents = std::any_of(plan.steps.begin(), plan.steps.end(), [](const Step& s) { return s.kind == StepKind::Present; });
    const auto tAcquire = std::chrono::steady_clock::now();
    const std::uint32_t imageIndex = toWindow && presents ? AcquireImage(slot) : ~0u;
    const auto tAcquired = std::chrono::steady_clock::now();

    // 3. Record. The first barrier orders this frame after the previous submission (they share the heap).
    m_api.vkResetCommandPool(m_device, slot.pool, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    m_api.vkBeginCommandBuffer(m_cmd, &begin);
    Barrier();
    if (m_timestamps && slot.queries) { m_api.vkCmdResetQueryPool(m_cmd, slot.queries, 0, slot.queryCount); }
    if (oldHeap.buffer) {
        Copy(oldHeap.buffer, 0, m_heap.buffer, 0, keepBytes); // history images survive a heap resize
        slot.retired.push_back(oldHeap);
        Barrier(); // the uploads below write into the copied range (meshes, textures): they must land after it, not race it
    }
    for (const HeapCopy& c : uploadCopies) { Copy(slot.upload.buffer, heapAt(c.from), m_heap.buffer, heapAt(c.to), heapAt(c.words)); } // frame data, textures, meshes
    if (m_nativeSupported && !m_nativeDummyReady) {
        LevelBarrier(m_nativeDummy.t.image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        m_nativeDummyReady = true;
    }
    for (const HeapCopy& c : textureCopies) { RecordNativeUpload(slot.upload.buffer, heapAt(c.from), m_native[c.to]); } // native textures + mipmaps
    Barrier();
    RecordRayBuilds(); // acceleration structures made this frame (each ends with a barrier)
    const VkDescriptorSet sets[2] = {m_set, m_textureSet};
    m_api.vkCmdBindDescriptorSets(m_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, m_nativeSupported ? 2 : 1, sets, 0, nullptr);
    m_api.vkCmdBindDescriptorSets(m_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, m_nativeSupported ? 2 : 1, sets, 0, nullptr);
    std::vector<std::string> timedNames;
    std::uint32_t query = 0;
    std::vector<std::pair<std::size_t, std::uint32_t>> commits; // (step, pending offset): copied into histories at the end
    std::vector<std::size_t> reads;                             // readback / present steps, unpacked after the wait
    bool blitted = false;
    VkImage presentFrom = VK_NULL_HANDLE; // the render target the window is blitted from (skips the copy into the heap)
    for (const HeapCopy& c : layout.uploads) { Copy(m_heap.buffer, heapAt(c.from), m_heap.buffer, heapAt(c.to), heapAt(c.words)); } // kept meshes
    // Dependency-based barriers: a dispatch (kernel / compute step, or an upload) after other dispatches needs no barrier when it
    // touches none of the heap ranges they wrote, and writes none they read (each step's ranges: its slots, storage
    // buffers whole). Anything else (raster, copies, history) still gets one before it, as all steps used to.
    out.barriers = out.barriersSkipped = 0;
    // Dependency-based barriers (Barriers.hpp): a kernel, compute step or upload after other such steps skips the
    // barrier when their heap ranges do not meet. Raster, copies and history steps keep a barrier before them.
    BarrierTracker barriers;
    bool pending = false, pendingOther = false, chainedFromLast = false;
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const Step& s = plan.steps[i];
        const FrameNode& node = nodes[s.node];
        const bool dispatch = barriers.Describe(plan, s, slotOffset, true);
        if (pending && !chainedFromLast) {
            if (!dispatch || pendingOther || barriers.Hazard()) {
                Barrier();
                ++out.barriers;
                barriers.Reset(), pendingOther = false;
            } else {
                ++out.barriersSkipped;
            }
        }
        chainedFromLast = false;
        const bool timed = m_timestamps && slot.queries && (s.kind == StepKind::Kernel || s.kind == StepKind::Raster || s.kind == StepKind::Compute);
        if (timed) {
            m_api.vkCmdWriteTimestamp2(m_cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.queries, query++);
            timedNames.push_back(s.name);
        }
        switch (s.kind) {
            case StepKind::Upload:
                Copy(m_heap.buffer, heapAt(frameBase + stepData[i]), m_heap.buffer, heapAt(slotOffset[s.output]), heapAt(ImageWords(s.desc)));
                break;
            case StepKind::Texture:
                if (stepData[i] != ~0u) { Copy(m_heap.buffer, heapAt(frameBase + stepData[i]), m_heap.buffer, heapAt(slotOffset[s.output]), heapAt(ImageWords(s.desc))); }
                break;
            case StepKind::HistoryLoad: {
                const HeapHistory& h = histories[s.history];
                if (h.valid && s.output < plan.historyOf.size() && !plan.historyOf[s.output].empty()) { break; } // read in place: nothing to copy
                if (h.valid) {
                    Copy(m_heap.buffer, heapAt(h.offset), m_heap.buffer, heapAt(slotOffset[s.output]), heapAt(ImageWords(s.desc)));
                } else {
                    m_api.vkCmdFillBuffer(m_cmd, m_heap.buffer, heapAt(slotOffset[s.output]), heapAt(Align4(ImageWords(s.desc))), 0u);
                }
                break;
            }
            case StepKind::HistoryStore: {
                const VkDeviceSize bytes = heapAt(ImageWords(plan.buffers[s.inputs[0]]));
                if (pendingOffset[i] != ~0u) {
                    Copy(m_heap.buffer, heapAt(slotOffset[s.inputs[0]]), m_heap.buffer, heapAt(pendingOffset[i]), bytes);
                    commits.emplace_back(i, pendingOffset[i]);
                } else {
                    Copy(m_heap.buffer, heapAt(slotOffset[s.inputs[0]]), m_heap.buffer, heapAt(histories[s.history].offset), bytes);
                }
                if (!histories[s.history].valid) { newlyValid.push_back(s.history); }
                histories[s.history].valid = true;
                break;
            }
            case StepKind::Storage: break; // its data went with the frame's uploads
            case StepKind::Kernel: case StepKind::Compute: {
                if (node.copyWords && s.storage == 2) { // CopyStorage: the driver's buffer copy
                    Copy(m_heap.buffer, heapAt(slotOffset[s.inputs[s.inputs.size() - 2]]), m_heap.buffer, heapAt(slotOffset[s.inputs.back()]), heapAt(node.copyWords));
                    break;
                }
                const std::uint32_t nativeMask = NativeInputMask(layout, s, s.inputs.size() - s.storage);
                const ComputePipeline& k = Kernel(s, plan, nativeMask);
                const std::uint32_t root = frameBase + stepData[i];
                m_api.vkCmdBindPipeline(m_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.pipeline);
                m_api.vkCmdPushConstants(m_cmd, m_layout, kAllStages, 0, 4, &root);
                if (LinearGroups(s.kernel.sharedWords, s.kind == StepKind::Compute, nativeMask)) { // (groups of 64 along x; the emitter's local size matches)
                    m_api.vkCmdDispatch(m_cmd, (s.desc.width + 63) / 64, s.desc.height, 1);
                } else {
                    m_api.vkCmdDispatch(m_cmd, (s.desc.width + kKernelGroupSize - 1) / kKernelGroupSize, (s.desc.height + kKernelGroupSize - 1) / kKernelGroupSize, 1);
                }
                break;
            }
            case StepKind::Raster: {
                Target& t = RasterTarget(s.desc);
                const bool onBase = node.program && node.hasBase;
                const bool continues = i > 0 && RasterChainsToNext(plan, frame, i - 1, true); // the target already holds the base
                const bool chainsOn = RasterChainsToNext(plan, frame, i, true);               // the next draw continues on it
                if (continues) {
                    // still COLOR_ATTACHMENT_OPTIMAL; the global barrier after the previous step ordered the writes
                } else if (onBase) { // start from the base image: heap -> render target, then draw on top (LOAD)
                    ImageBarrier(t.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    VkBufferImageCopy in{};
                    in.bufferOffset = heapAt(slotOffset[s.inputs.back()]);
                    in.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    in.imageExtent = {s.desc.width, s.desc.height, 1};
                    m_api.vkCmdCopyBufferToImage(m_cmd, m_heap.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &in);
                    ImageBarrier(t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
                } else {
                    ImageBarrier(t.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
                }
                // Layered draws share ONE rendering instance: the target is loaded/stored once for the whole chain,
                // not once per draw (tile-based GPUs keep it on chip; desktop GPUs save the bandwidth too).
                VkRenderingAttachmentInfo colour{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                colour.imageView = t.view;
                colour.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                colour.loadOp = onBase ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
                colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                std::memcpy(colour.clearValue.color.float32, node.clear.data(), 16);
                VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
                rendering.renderArea = {{0, 0}, {s.desc.width, s.desc.height}};
                rendering.layerCount = 1;
                rendering.colorAttachmentCount = 1;
                rendering.pColorAttachments = &colour;
                VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                if (node.mesh && !continues) { // the pass's depth buffer: cleared, or kept from the view's earlier pass (a chain keeps it attached)
                    Target& d = DepthTarget(node.depthName, s.desc.width, s.desc.height);
                    const bool load = !node.clearDepth && d.initialised && !node.depthName.empty();
                    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                    b.srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                    b.srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                    b.dstStageMask = b.srcStageMask;
                    b.dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                    b.oldLayout = load ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
                    b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b.image = d.image;
                    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
                    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                    dep.imageMemoryBarrierCount = 1;
                    dep.pImageMemoryBarriers = &b;
                    m_api.vkCmdPipelineBarrier2(m_cmd, &dep);
                    d.initialised = true;
                    depthAttachment.imageView = d.view;
                    depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    depthAttachment.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
                    depthAttachment.storeOp = node.depthName.empty() ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
                    depthAttachment.clearValue.depthStencil = {1.0f, 0};
                    rendering.pDepthAttachment = &depthAttachment;
                }
                // GPU-counted mesh pass (MeshPass::countBuffer): draw indirectly, each draw's instance count copied from
                // the count buffer into its arguments - copies are not allowed inside rendering, so a pass that continues
                // an open one keeps the plain draw (the vertex program collapses the copies past the count either way).
                std::vector<VkDeviceSize> indirectAt;
                if (node.mesh && node.countBuffer >= 0 && !continues && s.storage > std::uint32_t(node.countBuffer)) {
                    const std::uint32_t countSlot = s.inputs[s.inputs.size() - (node.hasBase ? 1 : 0) - s.storage + std::uint32_t(node.countBuffer)];
                    const VkDeviceSize need = slot.indirectUsed + VkDeviceSize(node.draws.size()) * 20;
                    bool ok = true;
                    if (slot.indirect.size < need) { // grown mid-frame: the old buffer stays alive until the frame is done
                        if (slot.indirect.buffer) { slot.retired.push_back(slot.indirect), slot.indirect = {}; }
                        ok = CreateBuffer(slot.indirect, std::max<VkDeviceSize>(need * 2, 4096), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
                        slot.indirectUsed = 0;
                    }
                    if (ok) {
                        std::vector<VkBufferCopy> copies;
                        indirectAt.assign(node.draws.size(), ~VkDeviceSize(0));
                        for (std::uint32_t d = 0; d < node.draws.size(); ++d) {
                            const MeshDraw& md = node.draws[d];
                            if (md.vertexCount == 0 || md.instances == 0) { continue; }
                            const VkDeviceSize at = slot.indirectUsed;
                            auto* w = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(slot.indirect.mapped) + at);
                            if (layout.meshIndex[i][d] != ~0u) { // VkDrawIndexedIndirectCommand
                                w[0] = md.vertexCount, w[1] = 0, w[2] = 0, w[3] = layout.meshFirst[i][d], w[4] = d << 16;
                                slot.indirectUsed += 20;
                            } else { // VkDrawIndirectCommand
                                w[0] = md.vertexCount, w[1] = 0, w[2] = layout.meshFirst[i][d], w[3] = d << 16;
                                slot.indirectUsed += 16;
                            }
                            indirectAt[d] = at;
                            copies.push_back({heapAt(slotOffset[countSlot] + md.countWord), at + 4, 4});
                        }
                        if (!copies.empty()) {
                            m_api.vkCmdCopyBuffer(m_cmd, m_heap.buffer, slot.indirect.buffer, std::uint32_t(copies.size()), copies.data());
                            Barrier(); // (the copies before the indirect reads)
                        }
                    }
                }
                if (!continues) { m_api.vkCmdBeginRendering(m_cmd, &rendering); }
                const std::uint32_t vertexCount = node.RasterVertexCount();
                if (vertexCount >= (node.mesh ? 1u : 3u)) { // (mesh passes: lines and points too)
                    const VkViewport vp{0.0f, 0.0f, float(s.desc.width), float(s.desc.height), 0.0f, 1.0f};
                    VkRect2D scissor{{0, 0}, {s.desc.width, s.desc.height}};
                    if (node.Scissored()) { // pixel y = framebuffer row here (the vertex stage maps row 0 to the top)
                        const int x0 = std::clamp(node.scissor[0], 0, int(s.desc.width)), y0 = std::clamp(node.scissor[1], 0, int(s.desc.height));
                        const int x1 = std::clamp(node.scissor[2], x0, int(s.desc.width)), y1 = std::clamp(node.scissor[3], y0, int(s.desc.height));
                        scissor = {{x0, y0}, {std::uint32_t(x1 - x0), std::uint32_t(y1 - y0)}};
                    }
                    m_api.vkCmdSetViewport(m_cmd, 0, 1, &vp);
                    m_api.vkCmdSetScissor(m_cmd, 0, 1, &scissor);
                    m_api.vkCmdBindPipeline(m_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            node.program ? ProgramPipeline(s, plan, node, NativeInputMask(layout, s, s.inputs.size() - (node.hasBase ? 1 : 0))) : RasterPipeline(node.blend, s.desc.format));
                    const std::uint32_t root = frameBase + stepData[i];
                    m_api.vkCmdPushConstants(m_cmd, m_layout, kAllStages, 0, 4, &root);
                    if (node.mesh) { // one draw per mesh: its vertices from firstVertex, its record from the instance index
                        for (std::uint32_t d = 0; d < node.draws.size(); ++d) {
                            if (node.draws[d].vertexCount == 0 || node.draws[d].instances == 0) { continue; }
                            const bool indirect = d < indirectAt.size() && indirectAt[d] != ~VkDeviceSize(0);
                            if (layout.meshIndex[i][d] != ~0u) { // indexed: the heap is the index buffer, base vertex = the mesh's first vertex
                                m_api.vkCmdBindIndexBuffer(m_cmd, m_heap.buffer, heapAt(layout.meshIndex[i][d]), VK_INDEX_TYPE_UINT32);
                                if (indirect) { m_api.vkCmdDrawIndexedIndirect(m_cmd, slot.indirect.buffer, indirectAt[d], 1, 20); continue; }
                                m_api.vkCmdDrawIndexed(m_cmd, node.draws[d].vertexCount, node.draws[d].instances, 0, std::int32_t(layout.meshFirst[i][d]), d << 16);
                            } else {
                                if (indirect) { m_api.vkCmdDrawIndirect(m_cmd, slot.indirect.buffer, indirectAt[d], 1, 16); continue; }
                                m_api.vkCmdDraw(m_cmd, node.draws[d].vertexCount, node.draws[d].instances, layout.meshFirst[i][d], d << 16); // (instance = draw << 16 | copy)
                            }
                        }
                    } else {
                        m_api.vkCmdDraw(m_cmd, vertexCount, 1, 0, 0);
                    }
                }
                if (chainsOn) { break; } // still rendering: the next draw continues in the same rendering instance
                m_api.vkCmdEndRendering(m_cmd);
                if (toWindow && imageIndex != ~0u && RasterOnlyPresented(plan, i)) { // presented straight from the target
                    ImageBarrier(t.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT,
                                 VK_ACCESS_2_TRANSFER_READ_BIT);
                    presentFrom = t.image;
                    break;
                }
                ImageBarrier(t.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                VkBufferImageCopy region{};
                region.bufferOffset = heapAt(slotOffset[s.output]);
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {s.desc.width, s.desc.height, 1};
                m_api.vkCmdCopyImageToBuffer(m_cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_heap.buffer, 1, &region);
                break;
            }
            case StepKind::Present:
                if (toWindow) {
                    if (imageIndex != ~0u && !blitted) { RecordBlitToWindow(plan.buffers[s.inputs[0]], slotOffset[s.inputs[0]], imageIndex, presentFrom), blitted = true; }
                    break;
                }
                [[fallthrough]];
            case StepKind::Readback:
                if (s.kind == StepKind::Readback && node.external.image) { // Export: into the caller's image, no readback
                    RecordExport(plan.buffers[s.inputs[0]], slotOffset[s.inputs[0]], node.external);
                    break;
                }
                Copy(m_heap.buffer, heapAt(slotOffset[s.inputs[0]]), slot.readback.buffer, readOffset[i], heapAt(ImageWords(plan.buffers[s.inputs[0]])));
                if (s.kind == StepKind::Readback && s.readback == kNone) {
                    slot.later.push_back({node.done, readOffset[i], plan.buffers[s.inputs[0]]}); // no wait: Finish delivers it
                } else {
                    reads.push_back(i);
                }
                break;
        }
        if (timed) { m_api.vkCmdWriteTimestamp2(m_cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.queries, query++); }
        // A barrier before the next step when it needs one (above) - never inside a chain of layered draws, which are
        // one rendering instance (draws there are ordered by the rasteriser, blending in submission order).
        if (s.kind == StepKind::Raster && RasterChainsToNext(plan, frame, i, true)) {
            chainedFromLast = true;
        } else {
            pending = true;
            if (dispatch) { barriers.Add(); } else { pendingOther = true; }
        }
    }
    if (pending) { Barrier(), ++out.barriers; } // (history commits, readbacks and the next frame after all of it)
    for (const auto& [step, pending] : commits) {
        const Step& s = plan.steps[step];
        Copy(m_heap.buffer, heapAt(pending), m_heap.buffer, heapAt(histories[s.history].offset), heapAt(ImageWords(plan.buffers[s.inputs[0]])));
    }
    if (imageIndex != ~0u && !blitted) { // acquired but nothing reached the window: hand the image back untouched
        ImageBarrier(m_swapImages[imageIndex], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0,
                     VK_PIPELINE_STAGE_2_NONE, 0);
    }
    m_api.vkEndCommandBuffer(m_cmd);

    // 4. Submit, present; wait only if the CPU needs results from this frame.
    const auto t0 = std::chrono::steady_clock::now();
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT; // the swapchain image is first touched by a clear
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &m_cmd;
    if (imageIndex != ~0u) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &slot.acquired;
        submit.pWaitDstStageMask = &waitStage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &m_rendered[imageIndex];
    }
    if (const VkResult r = m_api.vkQueueSubmit(m_queue, 1, &submit, slot.fence); r != VK_SUCCESS) { // audit F-008
        // Nothing will signal the fence: don't wait for it. A lost device stays lost (no more frames, no hang).
        LogPrintf(LogLevel::Warning, "[vulkan] submit failed (%d)%s\n", int(r), r == VK_ERROR_DEVICE_LOST ? ": the GPU was lost, rendering stops" : "");
        if (r == VK_ERROR_DEVICE_LOST) { m_deviceLost = true; }
        AbandonSubmit(slot, imageIndex != ~0u);
        AbandonHeapFrame(m_heapState, layout, newlyValid);
        return;
    }
    slot.inFlight = true, slot.submitted = t0, slot.queriesUsed = query, slot.timedNames = std::move(timedNames);
    if (imageIndex != ~0u) {
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &m_rendered[imageIndex];
        present.swapchainCount = 1;
        present.pSwapchains = &m_swapchain;
        present.pImageIndices = &imageIndex;
        const VkResult r = m_api.vkQueuePresentKHR(m_queue, &present);
        if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) {
            m_swapchainDirty = true;
        } else if (r != VK_SUCCESS) {
            LogPrintf(LogLevel::Warning, "[vulkan] present failed (%d): window detached\n", int(r));
            DetachWindow();
        }
    }
    const auto tSubmitted = std::chrono::steady_clock::now();
    if (!reads.empty()) { Finish(slot); }
    const auto tWaited = std::chrono::steady_clock::now();

    out.steps = m_gpuSteps; // with frames in flight: the newest frame the GPU has finished
    out.readbacks.assign(plan.readbacks, {});
    for (std::size_t i : reads) {
        const Step& s = plan.steps[i];
        const ImageDesc& d = plan.buffers[s.inputs[0]];
        ImageData img{d, std::vector<float>(std::size_t(d.width) * d.height * 4)};
        UnpackPixels(d.format, reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(slot.readback.mapped) + readOffset[i]),
               std::size_t(d.width) * d.height, img.rgba.data());
        if (s.kind == StepKind::Present) {
            out.presented = std::move(img), out.havePresented = true;
        } else {
            out.readbacks[s.readback] = std::move(img);
        }
    }
    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    out.steps.push_back({"[cpu] wait for a free frame slot", ms(tStart, tSlot)});
    out.steps.push_back({"[cpu] layout, pack, record", ms(tSlot, t0) - ms(tAcquire, tAcquired)});
    if (imageIndex != ~0u) { out.steps.push_back({"[wait] acquire swapchain image (VSync)", ms(tAcquire, tAcquired)}); }
    out.steps.push_back({toWindow ? "[cpu] submit + present" : "[cpu] submit", ms(t0, tSubmitted)});
    if (!reads.empty()) {
        out.steps.push_back({"[cpu] wait for the GPU (readback)", ms(tSubmitted, tWaited)});
        out.steps.push_back({"[cpu] readback: unpack to float", ms(tWaited, std::chrono::steady_clock::now())});
    }
}

// ---------------------------------------------------------------------------------------------- program cache
// File: our 24-byte header (magic, version, size, FNV-1a hash: catches a truncated or damaged file) + the driver's
// VkPipelineCache data. The driver's own header (vendor, device, cache UUID) is checked too before handing it over:
// a cache from another GPU or driver version is ignored, never passed to the driver.

namespace {
constexpr char kCacheMagic[4] = {'M', 'X', 'P', 'C'};
constexpr std::uint32_t kCacheVersion = 2; // 2: + the warm-up list (compute pipelines made again at load)
constexpr std::size_t kWarmUpMax = 768;     // (most recently used first; ~8 MB of SPIR-V at most in practice)
std::uint64_t Fnv1a(const std::byte* p, std::size_t n) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (std::size_t i = 0; i < n; ++i) { h = (h ^ std::uint64_t(p[i])) * 0x100000001b3ull; }
    return h;
}
} // namespace

/// Device-local heaps' budget and our use of them (VK_EXT_memory_budget), every 30 frames.
void VulkanBackend::QueryBudget() {
    if (!m_memoryBudget || (m_budgetFrame != ~0ull && m_frameNumber - m_budgetFrame < 30)) { return; }
    m_budgetFrame = m_frameNumber;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    props.pNext = &budget;
    m_getMemoryProperties2(m_physical, &props);
    std::uint64_t total = 0, used = 0;
    for (std::uint32_t h = 0; h < props.memoryProperties.memoryHeapCount; ++h) {
        if (props.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { total += budget.heapBudget[h], used += budget.heapUsage[h]; }
    }
    m_budgetBytes = total, m_usedBytes = used;
}

std::string VulkanBackend::ProgramCacheKey() const {
    char key[64];
    std::snprintf(key, sizeof(key), "vulkan-%04x-%04x", m_props.vendorID, m_props.deviceID);
    return key;
}

bool VulkanBackend::LoadProgramCache(const ByteBuffer& bytes) {
    constexpr std::size_t kOurs = 24;
    if (bytes.size() < kOurs + sizeof(VkPipelineCacheHeaderVersionOne) || std::memcmp(bytes.data(), kCacheMagic, 4) != 0) { return false; }
    std::uint32_t version = 0;
    std::uint64_t size = 0, hash = 0;
    std::memcpy(&version, bytes.data() + 4, 4), std::memcpy(&size, bytes.data() + 8, 8), std::memcpy(&hash, bytes.data() + 16, 8);
    if (version != kCacheVersion || size > bytes.size() - kOurs || hash != Fnv1a(bytes.data() + kOurs, bytes.size() - kOurs)) { return false; }
    VkPipelineCacheHeaderVersionOne header{};
    std::memcpy(&header, bytes.data() + kOurs, sizeof(header));
    if (header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || header.vendorID != m_props.vendorID || header.deviceID != m_props.deviceID ||
        std::memcmp(header.pipelineCacheUUID, m_props.pipelineCacheUUID, VK_UUID_SIZE) != 0) {
        return false; // another GPU, or the driver was updated: its compiles will be redone and saved again
    }
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = std::size_t(size);
    info.pInitialData = bytes.data() + kOurs;
    VkPipelineCache loaded = VK_NULL_HANDLE;
    if (m_api.vkCreatePipelineCache(m_device, &info, nullptr, &loaded) != VK_SUCCESS) { return false; }
    m_api.vkMergePipelineCaches(m_device, m_pipelineCache, 1, &loaded); // works even if pipelines were made already
    m_api.vkDestroyPipelineCache(m_device, loaded, nullptr);
    WarmUp(bytes, kOurs + std::size_t(size));
    return true;
}

/// The warm-up list after the driver's cache data: the compute pipelines the last runs used, made again now - at
/// load, in one batch the driver may spread over its threads - instead of at their first use mid-frame (the
/// 663-705 ms first-use hitches measured on xtx-win). MACRO_GFX_NO_WARMUP=1 skips it.
void VulkanBackend::WarmUp(const ByteBuffer& bytes, std::size_t at) {
    if (std::getenv("MACRO_GFX_NO_WARMUP")) { return; }
    auto u32 = [&](std::uint32_t& v) { if (at + 4 > bytes.size()) { return false; } std::memcpy(&v, bytes.data() + at, 4), at += 4; return true; };
    std::uint32_t count = 0;
    if (!u32(count)) { return; }
    struct Entry { std::uint64_t key; std::vector<std::uint32_t> uniforms, spirv; VkShaderModule module = VK_NULL_HANDLE; };
    std::vector<Entry> entries;
    for (std::uint32_t i = 0; i < count && i < kWarmUpMax; ++i) {
        Entry e;
        std::uint32_t lo = 0, hi = 0, n = 0, words = 0;
        if (!u32(lo) || !u32(hi) || !u32(n) || at + std::size_t(n) * 4 > bytes.size()) { break; }
        e.key = (std::uint64_t(hi) << 32) | lo;
        e.uniforms.resize(n), std::memcpy(e.uniforms.data(), bytes.data() + at, std::size_t(n) * 4), at += std::size_t(n) * 4;
        if (!u32(words) || words == 0 || at + std::size_t(words) * 4 > bytes.size()) { break; }
        e.spirv.resize(words), std::memcpy(e.spirv.data(), bytes.data() + at, std::size_t(words) * 4), at += std::size_t(words) * 4;
        if (!m_kernels.contains(e.key)) { entries.push_back(std::move(e)); }
    }
    if (entries.empty()) { return; }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<VkComputePipelineCreateInfo> infos;
    infos.reserve(entries.size());
    for (Entry& e : entries) {
        VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        moduleInfo.codeSize = e.spirv.size() * 4, moduleInfo.pCode = e.spirv.data();
        m_api.vkCreateShaderModule(m_device, &moduleInfo, nullptr, &e.module);
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, e.module, "main", nullptr};
        info.layout = m_layout;
        infos.push_back(info);
    }
    std::vector<VkPipeline> pipelines(infos.size(), VK_NULL_HANDLE);
    m_api.vkCreateComputePipelines(m_device, m_pipelineCache, std::uint32_t(infos.size()), infos.data(), nullptr, pipelines.data());
    std::size_t made = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        m_api.vkDestroyShaderModule(m_device, entries[i].module, nullptr);
        if (!pipelines[i]) { continue; } // (a failed one is simply made at first use, as before)
        ComputePipeline p;
        p.pipeline = pipelines[i], p.uniforms = std::move(entries[i].uniforms), p.spirv = std::move(entries[i].spirv);
        m_kernels.emplace(entries[i].key, std::move(p));
        ++made;
    }
    m_warmedUp = made;
    LogPrintf(LogLevel::Info, "[vulkan] warm-up: %zu compute pipelines made at load in %.1f ms\n", made,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

ByteBuffer VulkanBackend::SaveProgramCache() {
    std::size_t size = 0;
    if (!m_pipelineCache || m_api.vkGetPipelineCacheData(m_device, m_pipelineCache, &size, nullptr) != VK_SUCCESS || size == 0) { return {}; }
    ByteBuffer bytes(24 + size);
    if (m_api.vkGetPipelineCacheData(m_device, m_pipelineCache, &size, bytes.data() + 24) != VK_SUCCESS) { return {}; }
    bytes.resize(24 + size);
    // the warm-up list: the most recently used compute pipelines' SPIR-V (WarmUp)
    std::vector<const std::pair<const std::uint64_t, ComputePipeline>*> recent;
    for (const auto& kv : m_kernels) { if (!kv.second.spirv.empty()) { recent.push_back(&kv); } }
    std::sort(recent.begin(), recent.end(), [](auto* a, auto* b) { return a->second.lastUsed > b->second.lastUsed; });
    if (recent.size() > kWarmUpMax) { recent.resize(kWarmUpMax); }
    auto put = [&](const void* data, std::size_t n) { const std::size_t at = bytes.size(); bytes.resize(at + n), std::memcpy(bytes.data() + at, data, n); };
    const std::uint32_t count = std::uint32_t(recent.size());
    put(&count, 4);
    for (const auto* kv : recent) {
        const std::uint32_t lo = std::uint32_t(kv->first), hi = std::uint32_t(kv->first >> 32), n = std::uint32_t(kv->second.uniforms.size()), words = std::uint32_t(kv->second.spirv.size());
        put(&lo, 4), put(&hi, 4), put(&n, 4), put(kv->second.uniforms.data(), std::size_t(n) * 4), put(&words, 4), put(kv->second.spirv.data(), std::size_t(words) * 4);
    }
    const std::uint64_t size64 = size, hash = Fnv1a(bytes.data() + 24, bytes.size() - 24);
    std::memcpy(bytes.data(), kCacheMagic, 4), std::memcpy(bytes.data() + 4, &kCacheVersion, 4);
    std::memcpy(bytes.data() + 8, &size64, 8), std::memcpy(bytes.data() + 16, &hash, 8);
    return bytes;
}

// ---------------------------------------------------------------------------------------------- frames in flight

void VulkanBackend::Finish(FrameSlot& slot) {
    if (!slot.inFlight) { return; }
    // A finite wait: a hung or lost GPU must not freeze the process forever (audit F-008). 5 s covers any real frame.
    if (const VkResult r = m_api.vkWaitForFences(m_device, 1, &slot.fence, VK_TRUE, 5'000'000'000ull); r != VK_SUCCESS) {
        LogPrintf(LogLevel::Warning, "[vulkan] the GPU did not finish a frame (%d): treating the device as lost\n", int(r));
        m_deviceLost = true, slot.inFlight = false;
        return;
    }
    m_api.vkResetFences(m_device, 1, &slot.fence);
    slot.inFlight = false;
    m_gpuSteps.clear();
    if (slot.queriesUsed > 0) {
        std::vector<std::uint64_t> ticks(slot.queriesUsed);
        m_api.vkGetQueryPoolResults(m_device, slot.queries, 0, slot.queriesUsed, ticks.size() * 8, ticks.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        for (std::uint32_t q = 0; q + 1 < slot.queriesUsed; q += 2) {
            m_gpuSteps.push_back({slot.timedNames[q / 2], double(ticks[q + 1] - ticks[q]) * double(m_props.limits.timestampPeriod) * 1e-6});
        }
    } else if (!m_timestamps) {
        m_gpuSteps.push_back({"gpu frame (submit to done)", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - slot.submitted).count()});
    }
    for (GpuBuffer& b : slot.retired) { DestroyBuffer(b); }
    slot.retired.clear();
    for (VkAccelerationStructureKHR a : slot.retiredAccel) { m_api.vkDestroyAccelerationStructureKHR(m_device, a, nullptr); }
    slot.retiredAccel.clear();
    std::vector<FrameSlot::Later> later = std::move(slot.later); // callbacks may record nothing here, but stay safe
    slot.later.clear();
    for (FrameSlot::Later& l : later) {
        ImageData img{l.desc, std::vector<float>(std::size_t(l.desc.width) * l.desc.height * 4)};
        UnpackPixels(l.desc.format, reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(slot.readback.mapped) + l.offset),
               std::size_t(l.desc.width) * l.desc.height, img.rgba.data());
        l.done(std::move(img));
    }
}

/// A frame whose submit failed: nothing will signal its fence or wait its acquire semaphore. Keep the slot reusable -
/// pending ReadbackLater callbacks get zero images (callers always hear back), retired buffers are freed once older
/// frames are done, a signalled-but-unwaited acquire semaphore is replaced, and the swapchain (which still holds the
/// acquired image) is rebuilt before the next present.
void VulkanBackend::AbandonSubmit(FrameSlot& slot, bool acquired) {
    FinishAll();
    for (GpuBuffer& b : slot.retired) { DestroyBuffer(b); }
    slot.retired.clear();
    for (VkAccelerationStructureKHR a : slot.retiredAccel) { m_api.vkDestroyAccelerationStructureKHR(m_device, a, nullptr); }
    slot.retiredAccel.clear();
    slot.queriesUsed = 0, slot.timedNames.clear();
    std::vector<FrameSlot::Later> later = std::move(slot.later);
    slot.later.clear();
    for (FrameSlot::Later& l : later) { l.done(ImageData{l.desc, std::vector<float>(std::size_t(l.desc.width) * l.desc.height * 4)}); }
    if (acquired && !m_deviceLost) {
        m_api.vkDestroySemaphore(m_device, slot.acquired, nullptr);
        slot.acquired = VK_NULL_HANDLE;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (m_api.vkCreateSemaphore(m_device, &si, nullptr, &slot.acquired) != VK_SUCCESS) { m_deviceLost = true; }
        m_swapchainDirty = true;
    }
}

void VulkanBackend::FinishAll() {
    // Oldest first, so m_gpuSteps ends up holding the newest frame's timings.
    for (std::uint32_t k = 0; k < kFramesInFlight; ++k) { Finish(m_slots[(m_frameNumber + k) % kFramesInFlight]); }
}

// ---------------------------------------------------------------------------------------------- window

bool VulkanBackend::AttachWindow(const NativeWindow& window, PresentMode mode, std::string& error) {
    DetachWindow();
    if (!m_surfaceExtensions || !m_api.vkGetPhysicalDeviceSurfaceSupportKHR) { error = "this Vulkan driver has no window-surface extensions"; return false; }
    if (!m_swapchainExtension || !m_api.vkCreateSwapchainKHR) { error = "the Vulkan device has no VK_KHR_swapchain"; return false; }
    VkResult r = VK_ERROR_EXTENSION_NOT_PRESENT;
    switch (window.system) {
        case NativeWindow::System::X11:
            if (m_api.vkCreateXlibSurfaceKHR) {
                const XlibSurfaceInfo info{VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR, nullptr, 0, window.display,
                                           static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(window.window))};
                r = reinterpret_cast<PfnCreateSurface>(m_api.vkCreateXlibSurfaceKHR)(m_instance, &info, nullptr, &m_surface);
            }
            break;
        case NativeWindow::System::Wayland:
            if (m_api.vkCreateWaylandSurfaceKHR) {
                const TwoHandleSurfaceInfo info{kWaylandSurfaceInfo, nullptr, 0, window.display, window.window};
                r = reinterpret_cast<PfnCreateSurface>(m_api.vkCreateWaylandSurfaceKHR)(m_instance, &info, nullptr, &m_surface);
            }
            break;
        case NativeWindow::System::Win32:
            if (m_api.vkCreateWin32SurfaceKHR) {
                const TwoHandleSurfaceInfo info{kWin32SurfaceInfo, nullptr, 0, window.display, window.window};
                r = reinterpret_cast<PfnCreateSurface>(m_api.vkCreateWin32SurfaceKHR)(m_instance, &info, nullptr, &m_surface);
            }
            break;
        case NativeWindow::System::Cocoa: // needs a CAMetalLayer on the NSView (VK_EXT_metal_surface): not done yet
            error = "presenting to a macOS window is not implemented yet (needs a CAMetalLayer)";
            return false;
        case NativeWindow::System::None: error = "no native window handles"; return false;
    }
    if (r != VK_SUCCESS) {
        m_surface = VK_NULL_HANDLE;
        error = "could not create a Vulkan surface for this window (error " + std::to_string(int(r)) + ")";
        return false;
    }
    VkBool32 supported = VK_FALSE;
    m_api.vkGetPhysicalDeviceSurfaceSupportKHR(m_physical, m_queueFamily, m_surface, &supported);
    if (!supported) {
        DetachWindow();
        error = m_deviceName + " cannot present to this window from its graphics queue";
        return false;
    }
    m_presentMode = mode, m_windowWidth = window.width, m_windowHeight = window.height;
    if (!RecreateSwapchain() && m_swapExtent.width != 0) {
        DetachWindow();
        error = "could not create a swapchain for this window";
        return false;
    }
    return true;
}

void VulkanBackend::DetachWindow() {
    if (!m_device || (!m_surface && !m_swapchain)) { return; } // (the window closing after the renderer shut down)
    m_api.vkDeviceWaitIdle(m_device); // presents hold semaphores the fences do not cover
    FinishAll();
    for (VkSemaphore sem : m_rendered) { m_api.vkDestroySemaphore(m_device, sem, nullptr); }
    m_rendered.clear(), m_swapImages.clear();
    if (m_swapchain) { m_api.vkDestroySwapchainKHR(m_device, m_swapchain, nullptr), m_swapchain = VK_NULL_HANDLE; }
    if (m_surface) { m_api.vkDestroySurfaceKHR(m_instance, m_surface, nullptr), m_surface = VK_NULL_HANDLE; }
    if (m_staging.image) {
        m_api.vkDestroyImage(m_device, m_staging.image, nullptr);
        m_api.vkFreeMemory(m_device, m_staging.memory, nullptr);
        m_staging = {};
    }
}

bool VulkanBackend::RecreateSwapchain() {
    if (!m_device) { return false; }
    m_api.vkDeviceWaitIdle(m_device);
    FinishAll();
    m_swapchainDirty = false;
    VkSurfaceCapabilitiesKHR caps{};
    if (m_api.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical, m_surface, &caps) != VK_SUCCESS) { return false; }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) { // the window system lets the swapchain pick (Wayland): use the window's size
        extent.width = std::clamp(m_windowWidth, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(m_windowHeight, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    m_swapExtent = extent;
    if (extent.width == 0 || extent.height == 0) { return false; } // minimised: try again on the next resize
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        LogPrintf(LogLevel::Warning, "[vulkan] the swapchain images cannot be blitted into (no TRANSFER_DST usage)\n");
        return false;
    }

    // Format: an sRGB one, so the blit encodes our linear values (as the PNG writer does).
    std::uint32_t count = 0;
    m_api.vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    m_api.vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &count, formats.data());
    if (formats.empty()) { return false; }
    auto blitDst = [&](VkFormat f) {
        VkFormatProperties props{};
        m_api.vkGetPhysicalDeviceFormatProperties(m_physical, f, &props);
        return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
    };
    VkSurfaceFormatKHR chosen = formats[0];
    bool srgb = false;
    m_display = {};
    if (m_wantHdr && m_colorSpaces) { // HDR: scRGB (fp16, linear, 1.0 = 80 nits) first, else HDR10 (10-bit PQ, Rec.2020)
        auto find = [&](VkFormat format, VkColorSpaceKHR space) {
            return std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& f) { return f.format == format && f.colorSpace == space && blitDst(format); });
        };
        const float headroom = std::max(1.0f, m_peakNits / std::max(m_paperWhiteNits, 1.0f));
        if (auto it = find(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT); it != formats.end()) {
            chosen = *it, srgb = true, m_display = {DisplayEncoding::ExtendedLinear, m_paperWhiteNits / 80.0f, m_paperWhiteNits, headroom};
        } else if (auto it10 = find(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT); it10 != formats.end()) {
            chosen = *it10, srgb = true, m_display = {DisplayEncoding::Hdr10, 1.0f, m_paperWhiteNits, headroom};
        } else {
            LogPrintf(LogLevel::Info, "[vulkan] HDR asked for, but the display offers no scRGB / HDR10 swapchain: SDR\n");
        }
    } else if (m_wantHdr) {
        LogPrintf(LogLevel::Info, "[vulkan] HDR asked for, but the loader has no VK_EXT_swapchain_colorspace: SDR\n");
    }
    for (const VkSurfaceFormatKHR& f : formats) {
        if (srgb) { break; }
        if ((f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && blitDst(f.format)) {
            chosen = f, srgb = true;
            break;
        }
    }
    if (!srgb) {
        LogPrintf(LogLevel::Warning, "[vulkan] warning: no sRGB swapchain format; colours will look too dark\n");
        for (const VkSurfaceFormatKHR& f : formats) {
            if (blitDst(f.format)) { chosen = f; break; }
        }
    }

    count = 0;
    m_api.vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    m_api.vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &count, modes.data());
    auto hasMode = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR; // always available
    if (m_presentMode == PresentMode::LowLatency && hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) { presentMode = VK_PRESENT_MODE_MAILBOX_KHR; }
    if (m_presentMode == PresentMode::Immediate) {
        presentMode = hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : hasMode(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : presentMode;
    }

    std::uint32_t images = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount > 0) { images = std::min(images, caps.maxImageCount); }
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                          VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        if (caps.supportedCompositeAlpha & a) { alpha = a; break; }
    }
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = m_surface;
    info.minImageCount = images;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = alpha;
    info.presentMode = presentMode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = m_swapchain;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    const VkResult r = m_api.vkCreateSwapchainKHR(m_device, &info, nullptr, &swapchain);
    if (m_swapchain) { m_api.vkDestroySwapchainKHR(m_device, m_swapchain, nullptr); }
    m_swapchain = swapchain;
    for (VkSemaphore sem : m_rendered) { m_api.vkDestroySemaphore(m_device, sem, nullptr); }
    m_rendered.clear(), m_swapImages.clear();
    if (r != VK_SUCCESS) { m_swapchain = VK_NULL_HANDLE; return false; }
    m_swapFormat = chosen.format;
    if (m_display.encoding != DisplayEncoding::Sdr && m_hdrMetadata) { // tell the display what to expect (it may tone map less)
        if (const auto setHdr = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(m_api.vkGetDeviceProcAddr(m_device, "vkSetHdrMetadataEXT"))) {
            VkHdrMetadataEXT md{VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
            md.displayPrimaryRed = {0.708f, 0.292f}, md.displayPrimaryGreen = {0.170f, 0.797f}, md.displayPrimaryBlue = {0.131f, 0.046f}; // Rec.2020
            md.whitePoint = {0.3127f, 0.3290f};
            md.maxLuminance = m_peakNits, md.minLuminance = 0.001f;
            md.maxContentLightLevel = m_peakNits, md.maxFrameAverageLightLevel = m_paperWhiteNits;
            setHdr(m_device, 1, &m_swapchain, &md);
        }
    }
    count = 0;
    m_api.vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, nullptr);
    m_swapImages.resize(count);
    m_api.vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, m_swapImages.data());
    m_rendered.resize(count);
    for (VkSemaphore& sem : m_rendered) {
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        m_api.vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, &sem);
    }
    const char* modeName = presentMode == VK_PRESENT_MODE_FIFO_KHR ? "fifo (vsync)" : presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate";
    if (const char* debug = std::getenv("MACRO_RENDER_DEBUG"); debug && std::atoi(debug) > 0) {
        LogPrintf(LogLevel::Warning, "[vulkan] swapchain %ux%u, %u images, format %d, %s\n", extent.width, extent.height, count, int(chosen.format), modeName);
    }
    return true;
}

std::uint32_t VulkanBackend::AcquireImage(FrameSlot& slot) {
    if (!m_surface) { return ~0u; }
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!m_swapchain || m_swapchainDirty) {
            if (!RecreateSwapchain()) { return ~0u; }
        }
        std::uint32_t index = ~0u;
        const VkResult r = m_api.vkAcquireNextImageKHR(m_device, m_swapchain, ~0ull, slot.acquired, VK_NULL_HANDLE, &index);
        if (r == VK_SUCCESS) { return index; }
        if (r == VK_SUBOPTIMAL_KHR) { m_swapchainDirty = true; return index; } // usable; recreated after this frame
        if (r != VK_ERROR_OUT_OF_DATE_KHR) {
            LogPrintf(LogLevel::Warning, "[vulkan] acquiring a swapchain image failed (%d)\n", int(r));
            return ~0u;
        }
        m_swapchainDirty = true;
    }
    return ~0u;
}

/// A staging image of `d`'s size and format (device local, transfer source and destination). Every call is checked:
/// on any failure nothing is kept (out stays empty) and false comes back, so callers skip instead of recording
/// commands on a null image and a later frame retries.
bool VulkanBackend::CreateStaging(const ImageDesc& d, StagingImage& out) {
    out = {};
    if (d.width == 0 || d.height == 0) { return false; }
    StagingImage st;
    st.desc = d;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D, info.format = ToVk(d.format), info.extent = {d.width, d.height, 1};
    info.mipLevels = 1, info.arrayLayers = 1, info.samples = VK_SAMPLE_COUNT_1_BIT, info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (m_api.vkCreateImage(m_device, &info, nullptr, &st.image) != VK_SUCCESS) { return false; }
    VkMemoryRequirements req{};
    m_api.vkGetImageMemoryRequirements(m_device, st.image, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size, alloc.memoryTypeIndex = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (alloc.memoryTypeIndex == ~0u || m_api.vkAllocateMemory(m_device, &alloc, nullptr, &st.memory) != VK_SUCCESS) {
        m_api.vkDestroyImage(m_device, st.image, nullptr);
        return false;
    }
    if (m_api.vkBindImageMemory(m_device, st.image, st.memory, 0) != VK_SUCCESS) {
        m_api.vkDestroyImage(m_device, st.image, nullptr), m_api.vkFreeMemory(m_device, st.memory, nullptr);
        return false;
    }
    VkFormatProperties props{};
    m_api.vkGetPhysicalDeviceFormatProperties(m_physical, info.format, &props);
    st.filter = (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    out = st;
    return true;
}

void VulkanBackend::RecordBlitToWindow(const ImageDesc& d, std::uint32_t heapOffsetWords, std::uint32_t imageIndex, VkImage fromTarget) {
    // Heap image -> staging image (its own format) -> blit into the swapchain image. The blit converts the format,
    // scales to fit (keeping the aspect ratio, black bars around), flips row 0 to the top and encodes sRGB.
    // fromTarget: the render target the last draw left (already TRANSFER_SRC), blitted directly - no heap round trip.
    if (!fromTarget && m_staging.desc != d) {
        if (m_staging.image) {
            FinishAll(); // not yet recorded into this frame; earlier frames may still read it
            m_api.vkDestroyImage(m_device, m_staging.image, nullptr);
            m_api.vkFreeMemory(m_device, m_staging.memory, nullptr);
        }
        m_staging = {};
        if (!CreateStaging(d, m_staging)) { // no image: the window shows black this frame and the next frame retries
            LogPrintf(LogLevel::Warning, "[vulkan] could not allocate the %ux%u present staging image\n", d.width, d.height);
        }
    }
    const VkImage swap = m_swapImages[imageIndex];
    const bool haveSource = fromTarget || m_staging.image;
    if (!fromTarget && m_staging.image) {
    ImageBarrier(m_staging.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.bufferOffset = VkDeviceSize(heapOffsetWords) * 4;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {d.width, d.height, 1};
    m_api.vkCmdCopyBufferToImage(m_cmd, m_heap.buffer, m_staging.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ImageBarrier(m_staging.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    }
    VkFilter filter = m_staging.filter;
    if (fromTarget) { // linear filtering only where the format supports it
        VkFormatProperties props{};
        m_api.vkGetPhysicalDeviceFormatProperties(m_physical, ToVk(d.format), &props);
        filter = (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    }
    // The swapchain image: its acquire semaphore is waited at the transfer stage, so the first barrier starts there.
    ImageBarrier(swap, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0,
                 VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkClearColorValue black{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    m_api.vkCmdClearColorImage(m_cmd, swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
    ImageBarrier(swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (!haveSource || d.width == 0 || d.height == 0) { // nothing to show: black, still handed to the presentation engine
        ImageBarrier(swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_NONE, 0);
        return;
    }
    const double scale = std::min(double(m_swapExtent.width) / d.width, double(m_swapExtent.height) / d.height);
    const std::int32_t w = std::max(1, std::int32_t(d.width * scale + 0.5)), h = std::max(1, std::int32_t(d.height * scale + 0.5));
    const std::int32_t x0 = (std::int32_t(m_swapExtent.width) - w) / 2, y0 = (std::int32_t(m_swapExtent.height) - h) / 2;
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {std::int32_t(d.width), std::int32_t(d.height), 1};
    blit.dstOffsets[0] = {x0, y0 + h, 0}; // our row 0 is the bottom, the swapchain's is the top
    blit.dstOffsets[1] = {x0 + w, y0, 1};
    m_api.vkCmdBlitImage(m_cmd, fromTarget ? fromTarget : m_staging.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                         &blit, std::int32_t(w) == std::int32_t(d.width) && h == std::int32_t(d.height) ? VK_FILTER_NEAREST : filter);
    ImageBarrier(swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_NONE, 0);
}

/// Export (FrameBuilder::Export): heap image -> the staging image -> blit into the caller's image (an OpenXR
/// swapchain image), which takes its whole extent; the blit converts the format and sRGB-encodes for sRGB targets.
void VulkanBackend::RecordExport(const ImageDesc& d, std::uint32_t heapOffsetWords, const NativeImageTarget& target) {
    // One staging image per size, kept: the eyes and the foveated insets differ in size within one frame, and an image
    // replaced here would be freed while this frame's command buffer still copies through it (a lost device on AMD).
    auto found = std::find_if(m_exportStagings.begin(), m_exportStagings.end(), [&](const StagingImage& x) { return x.desc == d; });
    if (found == m_exportStagings.end()) {
        StagingImage made;
        if (!CreateStaging(d, made)) { // skipped this frame (the target keeps its last image); a later frame retries
            LogPrintf(LogLevel::Warning, "[vulkan] could not allocate a %ux%u export staging image\n", d.width, d.height);
            return;
        }
        m_exportStagings.push_back(made);
        found = m_exportStagings.end() - 1;
    }
    StagingImage& m_exportStaging = *found;
    ImageBarrier(m_exportStaging.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.bufferOffset = VkDeviceSize(heapOffsetWords) * 4;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {d.width, d.height, 1};
    m_api.vkCmdCopyBufferToImage(m_cmd, m_heap.buffer, m_exportStaging.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ImageBarrier(m_exportStaging.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkImage dst = reinterpret_cast<VkImage>(static_cast<std::uintptr_t>(target.image));
    ImageBarrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                 VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const std::int32_t w = std::int32_t(target.width ? target.width : d.width), h = std::int32_t(target.height ? target.height : d.height);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {std::int32_t(d.width), std::int32_t(d.height), 1};
    blit.dstOffsets[0] = {0, target.flipY ? h : 0, 0};
    blit.dstOffsets[1] = {w, target.flipY ? 0 : h, 1};
    m_api.vkCmdBlitImage(m_cmd, m_exportStaging.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                         w == std::int32_t(d.width) && h == std::int32_t(d.height) ? VK_FILTER_NEAREST : m_exportStaging.filter);
    ImageBarrier(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VkImageLayout(target.layoutAfter), VK_PIPELINE_STAGE_2_BLIT_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
}

} // namespace

std::unique_ptr<IBackend> CreateVulkanBackend(std::string& error) {
    auto backend = std::make_unique<VulkanBackend>();
    if (!backend->Init(error)) { return nullptr; }
    return backend;
}

} // namespace macro::gfx
