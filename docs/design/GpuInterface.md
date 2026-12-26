# MacroEngine GPU interface: layer 3, the backend runtime (draft)

*5 December 2026. This is the bottom layer of the renderer described in `Renderer.md` (draft 2); games normally use
layer 1 (the frame description), and the frame compiler (layer 2) drives this interface. Research:
`docs/research/RenderingFoundations.md`.*

## Goals

- **Small.** The whole interface should fit on a couple of screens, like Aaltonen's proposal. Everything else
  (sprites, meshes, post-processing, the CRT pipeline) is built on top in the high-level renderer.
- **Data, not state.** Shaders read memory through offsets and indices. The API never learns struct layouts.
- **Runs on the baseline.** Vulkan 1.3 level (GTX 1060 with its final driver), Metal argument buffers tier 2,
  WebGPU core. Anything newer is an internal backend optimisation, not an interface change.
- **Explicit cost.** Nothing allocates, compiles or synchronises behind the caller's back. Pipelines are created at
  load time from shaders compiled at build time, so there is no stutter from first-use compilation.
- **Threads.** Command lists are recorded on any thread (the job system) and submitted in order.

## Layering

```
game / high-level renderer (2D batcher, 3D scene renderer, post chain, CRT, UI)
        │ uses
        ▼
IGpuDevice  ── this document ──  backends: VulkanDevice, MetalDevice, WebGpuDevice
        ▲
        │ (no)  OpenGL / WebGL2 implement only the *high-level* renderer interface (legacy backend)
```

A game declares at build time whether it uses the low level (`-Dgpu_low_level=true`, or a call that only exists in
the low-level headers). Building such a game for an OpenGL target is a **compile-time error with a message**, unless
`-Dgl_translation=true` adds the translation layer (low-level calls emulated on GL, with a performance warning in
the build log and at start-up).

## Core types

```cpp
namespace macro::gpu {

// ---- capabilities -------------------------------------------------------------------------------
enum class Tier : uint8_t {
    Full,    // bindless table ≥ 65,536 textures, 64-bit atomics optional, indirect count draws
    Limited, // mobile Vulkan / Metal tier 1: bindless table ≤ 4,096, per-class texture arrays
    Web,     // WebGPU core: no bindless; texture arrays per size/format class, atlases
};
struct Caps {
    Tier tier;
    uint32_t maxTextures, maxSamplers;
    bool indirectCount, timestamp, hardwareRayTracing, float16, subgroupOps;
    uint64_t deviceLocalBytes, uploadBytesPerFrame;
};

// ---- memory: a few big heaps; a "buffer" is a range ----------------------------------------------
enum class HeapKind : uint8_t { Upload /*CPU-written, per frame*/, Device /*GPU-only*/, Readback };
struct GpuRange { uint32_t heap; uint32_t offset; uint32_t size; };   // offset = what shaders call GpuPtr<T>
struct UploadSlice { GpuRange range; void* cpu; };                    // mapped CPU pointer to the same bytes

// ---- textures and samplers: 32-bit indices into the bindless table -------------------------------
enum class Format : uint16_t { RGBA8, RGBA8_sRGB, RGBA16F, RG16F, R32F, D32F, BC7, ASTC4x4, /*...*/ };
enum TextureUsage : uint8_t { Sampled = 1, Storage = 2, RenderTarget = 4, Depth = 8 };
struct TextureDesc { uint32_t width, height, depthOrLayers = 1, mips = 1; Format format; uint8_t usage; uint8_t samples = 1; };
struct TextureId { uint32_t index; };   // index in the bindless table; the same number the shader uses
struct SamplerId { uint32_t index; };

// ---- pipelines: compiled Slang + the little fixed state left ------------------------------------
struct ShaderBlob { const void* data; size_t size; };   // per-backend output of the build-time slangc step
enum class Blend : uint8_t { Opaque, Alpha, Premultiplied, Additive };
struct GraphicsPipelineDesc {
    ShaderBlob vertex, fragment;
    Format colorFormats[4]; uint8_t colorCount; Format depthFormat;   // dynamic rendering: formats only
    Blend blend[4]; bool depthTest, depthWrite; uint8_t cull;         // the rest (viewport, scissor) is dynamic
    const char* debugName;
};
struct ComputePipelineDesc { ShaderBlob compute; const char* debugName; };
struct PipelineId { uint32_t index; };

// ---- passes and commands ------------------------------------------------------------------------
enum class Load : uint8_t { Clear, Keep, Discard };
enum class Store : uint8_t { Keep, Discard };   // Discard = tile memory never leaves the chip on mobile
struct Attachment { TextureId texture; Load load; Store store; float clear[4]; };
struct PassDesc { Attachment color[4]; uint8_t colorCount; Attachment depth; bool hasDepth; const char* name; };

enum Stage : uint32_t { Transfer = 1, Compute = 2, Vertex = 4, Fragment = 8, Attachments = 16, Indirect = 32, Host = 64 };

class ICommandList {
public:
    virtual ~ICommandList() = default;
    virtual void BeginPass(const PassDesc&) = 0;
    virtual void EndPass() = 0;
    virtual void SetPipeline(PipelineId) = 0;
    virtual void SetViewport(float x, float y, float w, float h) = 0;
    virtual void SetScissor(int32_t x, int32_t y, uint32_t w, uint32_t h) = 0;
    /// `root` is the heap offset of this draw's root struct; it arrives in the shader as a 4-byte push constant.
    virtual void Draw(uint32_t root, uint32_t vertexCount, uint32_t instanceCount) = 0;
    virtual void DrawIndexed(uint32_t root, GpuRange indices, uint32_t indexCount, uint32_t instanceCount) = 0;
    virtual void DrawIndexedIndirect(uint32_t root, GpuRange indices, GpuRange args, GpuRange count, uint32_t maxDraws) = 0;
    virtual void Dispatch(uint32_t root, uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchIndirect(uint32_t root, GpuRange args) = 0;
    /// One global memory barrier: everything `before` wrote is visible to `after`. No per-resource states.
    virtual void Barrier(uint32_t beforeStages, uint32_t afterStages) = 0;
    virtual void Copy(GpuRange src, GpuRange dst) = 0;
    virtual void CopyToTexture(GpuRange src, TextureId dst, uint32_t mip, uint32_t layer) = 0;
    virtual void Timestamp(uint32_t slot) = 0;   // profiler
    virtual void DebugLabel(const char* text) = 0;
};

class IGpuDevice {
public:
    virtual ~IGpuDevice() = default;
    virtual const Caps& Capabilities() const = 0;

    // Frame: per-frame upload memory is a ring; Allocate is a pointer bump (thread-safe, lock-free).
    virtual void BeginFrame() = 0;
    virtual UploadSlice AllocateUpload(uint32_t size, uint32_t alignment = 16) = 0;
    virtual GpuRange AllocateDevice(uint32_t size, uint32_t alignment = 16) = 0;   // persistent, freed explicitly
    virtual void Free(GpuRange) = 0;                                                // deferred until the GPU is done

    virtual TextureId CreateTexture(const TextureDesc&, const char* debugName) = 0;
    virtual SamplerId CreateSampler(/* filter, wrap, anisotropy */) = 0;
    virtual PipelineId CreatePipeline(const GraphicsPipelineDesc&) = 0;            // load time, cached on disk
    virtual PipelineId CreatePipeline(const ComputePipelineDesc&) = 0;
    virtual void Destroy(TextureId) = 0;                                            // deferred, slot reused later
    virtual void Destroy(PipelineId) = 0;

    virtual ICommandList* BeginCommands(uint32_t threadIndex) = 0;   // one recorder per job-system worker
    /// Submits command lists in the given order; returns a timeline value to wait on (readback, streaming).
    virtual uint64_t Submit(std::span<ICommandList* const> lists) = 0;
    virtual void Present(TextureId image) = 0;   // copies/blits into the swapchain; handles frames in flight
    virtual bool IsComplete(uint64_t timelineValue) const = 0;
    virtual std::span<const uint64_t> ReadTimestamps() = 0;   // nanoseconds, from the frame that just completed
};

} // namespace macro::gpu
```

## Shader side (Slang, shared by every backend)

```slang
ByteAddressBuffer heap;                       // all GpuRange data (one or a few heaps)
struct Bindless { Texture2D textures[MAX_TEXTURES]; SamplerState samplers[MAX_SAMPLERS]; };
ParameterBlock<Bindless> gBindless;           // Metal: argument buffer; Vulkan/D3D12: descriptor-indexed table
[[vk::push_constant]] ConstantBuffer<RootIndex> rootIndex;   // 4 bytes: offset of this draw's root struct

struct GpuPtr<T> { uint offset; T load(uint i) { return heap.Load<T>(offset + i * sizeof(T)); } };
```
On the `Web` and `Limited` tiers, `gBindless.textures` becomes texture arrays per size/format class plus atlases.
The high-level renderer chooses the class when it creates a texture, so game code and most shaders do not change.

## How today's renderer maps onto it

| Today (`GLRenderDevice`) | Low-level interface |
|---|---|
| `RenderFrame.instances` uploaded with `BufferSubData` | `AllocateUpload` once per frame; instances written straight into mapped memory by the recorder |
| `DrawCommand` (shader, textures, instance range) | `SetPipeline` + `Draw(root, 4, count)`, with textures read by index from the instance |
| Materials (user GLSL `Material()`) | Slang materials compiled at build time, one pipeline each |
| Render thread executes `RenderFrame` | Unchanged: the recorder fills command lists on the render thread or on job-system workers |

## Small pass graph (for multi-pass effects: bloom, CRT, ray tracing, post-processing)

Passes declare which textures they read and write. The graph orders them, inserts the (global) barriers, picks
`Load`/`Store` operations, and reuses the memory of transient textures whose lifetimes do not overlap. It is built
every frame from plain data (no virtual calls per pass), small enough to show in the profiler overlay.

## Open questions

1. **Heap size and number:** one large heap per kind (simplest, offsets are 32-bit, so ≤ 4 GB each) or several?
2. **Real pointers on Vulkan later?** Buffer device address could replace offsets on desktop without changing shader
   code (`GpuPtr<T>` changes inside). Measure first: offset loads are usually just as fast.
3. **Texture streaming:** sparse/partially resident textures are not on the baseline; plan explicit mip streaming.
4. **Swapchain HDR output:** optional `Caps` flag; the CRT emulation and screenshots work in HDR internally anyway.
5. **D3D12:** not planned (Vulkan covers Windows), but nothing here prevents it.
6. **OpenGL translation layer scope:** which low-level features are emulated (indirect draws: yes via
   `glMultiDrawElementsIndirect` on GL 4.3; bindless: texture arrays) and which are a hard build error.

## As built: the Vulkan backend (5 Dec 2026)

`modules/gfx/src/vulkan/` - the first GPU backend, tested on Mesa lavapipe (software Vulkan 1.4) against the software
backend. It follows this document's model in its simplest form:

| Piece | How |
|---|---|
| Loader | `VulkanApi.{hpp,cpp}`: the system loader opened at run time (no link dependency); every Vulkan function used is listed in one macro table (~60 functions). |
| Feature level | Vulkan 1.3: dynamic rendering + synchronization2 only. No extensions required (portability enumeration/subset used when present, for MoltenVK). |
| Memory | One heap = one storage buffer: `[history images | plan buffers | pending history stores | frame data]`, offsets in 32-bit words. Images are packed at their format (RGBA8 = 1 word/pixel, RGBA16F = 2, RGBA32F = 4). |
| Binding | One descriptor (the heap) + a 4-byte push constant (the root offset of the dispatch's parameter block) for every pipeline. |
| Kernels | `SpirvEmitter.cpp` writes SPIR-V 1.3 straight from the fused graph (decided 5 Dec: own emitters, no 41 MB Slang runtime, no compile stutter); pipelines cached by graph hash + formats. |
| Raster | `shaders/Raster.slang` compiled ahead of time (`tools/gfx/build_shaders.py` -> committed `RasterShaders.inl`); vertex pulling from the heap; dynamic rendering into a colour image, then copied into the heap. Same blend equations and sampling rules as the software backend. |
| Sync | One global memory barrier between steps + image layout transitions for raster targets. |
| Frames | Two frames in flight: each slot owns a command buffer, fence, upload/readback buffers and query pool. The CPU waits only for the slot from two frames ago, for a frame with a Readback (or a Present with no window), or before the heap grows. The heap is shared: one queue runs submissions in order and each command buffer opens with a global barrier. GPU timings are those of the newest finished frame. `ReadbackLater` copies into the slot's readback buffer and delivers through its callback when the slot finishes (no wait). |
| Textures | `FrameBuilder::Texture(name, desc, pixels, version)`: kept in the heap's persistent area next to histories; packed and copied only when the version changes; kernels/rasters read the persistent offset directly (the plan slot maps to it). |
| Raster programs | `EmitRasterSpirv`: a vertex stage pulling `x, y, varyings` from the heap and a fragment stage from the op graph (FragCoord = the image pixel, `OpFwidth`, heap `NonWritable`). Drawing onto a base image copies it into the render target and LOADs; consecutive layered draws keep the target (no copies). |
| Program cache | `Renderer::UseProgramCache(files)`: VkPipelineCache merged from / saved to `cache://gpu/vulkan-<vendor>-<device>.bin` (our header: magic, size, FNV-1a; the driver's header checked against vendor/device/UUID before use). Saved after 60 frames without new pipelines and at shutdown. |
| Window | `Renderer::AttachWindow(NativeWindow, PresentMode)`: surface from plain OS handles (X11/Wayland/Win32; macOS needs a CAMetalLayer, not done), swapchain in an sRGB format, FIFO / mailbox / immediate. Present = copy heap image -> staging image (its own format) -> `vkCmdBlitImage` to the swapchain image: scales to fit with black bars, flips to top-down, encodes sRGB. Per-image "rendered" semaphores, per-slot "acquired" ones; OUT_OF_DATE/SUBOPTIMAL and `ResizeWindow` recreate the swapchain. With a window, `Presented()` stays empty (use Readback for screenshots). |
| Profiling | Timestamp queries per kernel/raster step -> `FrameStats::steps` (lavapipe's values are not meaningful). |
| Debugging | `--set dev.gfx.vulkanValidation=on` (Khronos validation layer; errors counted, tests require zero; gfx_tests: `--vk-validation`), `--set dev.gfx.vulkanDevice=<name>`, `--renderer gfx`. All gfx knobs: `gfx/Switches.hpp`. |

Verified: every gfx test passes on Vulkan; cross-backend test (`TestBackendsAgree`): kernels 1.2e-7, CRT 4.9e-4
(half-float rounding), beam simulator 3e-8, rasters within edge / texel-boundary differences; the CRT demo at
960x720 matches the software images within 1/255 everywhere. Every emitted kernel passes `spirv-val`.
`TestFramesInFlight`: 8 unwaited frames (histories only) then a present match the software backend (3e-8). Window
mode (`zig build gfx-demo -- window [seconds] [vsync|lowlatency|immediate]`) runs validation-clean on lavapipe under
Xvfb, including a resize to 1200x500 (pillarboxed).

## As built: the WebGPU backend (5 Dec 2026)

`modules/gfx/src/webgpu/WebGpuBackend.cpp` (C++, Web build only) + `apps/web/macro_webgpu.js` (the JavaScript half).
Same heap model as Vulkan; the shared part lives in `HeapLayout.{hpp,cpp}` (heap layout, parameter blocks, pixel
packing, uniform slot order), so each GPU backend is only "turn the layout into API calls".

| Piece | How |
|---|---|
| Kernels | `WgslEmitter.cpp`: WGSL text from the fused graph (one `let` per live node; readable with `--set dev.gfx.debug=2`). Fixed shaders (raster, pack, heap copy, present) are WGSL strings in the same file. |
| Root offset | No push constants in WebGPU: a uniform `vec4<u32>` with a dynamic offset, one 256-byte entry per dispatch/draw, written once per frame. |
| Crossing into JS | One `wgpu.frame(...)` call per frame: staged frame data + roots + a u32 command list (DISPATCH, FILL, RASTER, READ, PRESENT). Pipelines are created once (`wgpu.pipeline`). |
| Copies | Heap -> heap copies are a compute shader (copyBufferToBuffer cannot copy a buffer onto itself). |
| Raster | Render pass into an rgba8/16f/32f texture (32f with blending needs `float32-blendable`, else drawn in 16f), then a pack compute shader writes it into the heap at its format. Clip-space y flipped vs Vulkan. |
| Readback | The page must never block: `ReadbackLater` maps a staging buffer and the bytes land in wasm memory; delivered at a later EndFrame. `Present` without a canvas fills `Presented()` the same way; a plain `Readback` warns once. |
| Present | `AttachWindow(NativeWindow{System::Web})` uses the canvas given to `MacroWebGpu.init`; letterboxed, bilinear, sRGB-encoded in the shader. `MacroWebGpu.capture()` copies the next presented frame out (tests, web screenshots). |
| Tests | `zig build -Dtarget=wasm32-wasi -Doptimize=fast` then `python3 tools/web/run_gfx_web_tests.py zig-out/web --screenshot shot.png`: headless Chrome, WebGPU on SwiftShader; every scene vs the software backend in the same wasm; zero WebGPU errors required. |

Found on the way (fixed for every backend): the frame compiler aliased buffers of different formats into one slot
and widened its format, so GPU readers decoded a narrower image with the wider format. Slots are now shared only
by images of the same size *and* format.

### Troubleshooting: "only llvmpipe" on Linux with an AMD GPU (seen on the user's RX 7900 XTX, 5 Dec 2026)
RADV prints `amdgpu_query_sw_info(amdgpu_sw_info_address_prt_wa_control_bit) failed` and `failed to query GPU info`,
then the loader drops the device. Cause (Fedora discussion "Vulkan AMD llama", Oct 2026): an older `libdrm_amdgpu`
bundled with ROCm (2.4.127) is loaded instead of the system one; the query was added in libdrm 2.4.132 and Mesa 26.2
treats its failure as fatal. Check: `ldconfig -p | grep libdrm_amdgpu`, `ldd .../libvulkan_radeon.so | grep drm`.
Test: `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libdrm_amdgpu.so.1 vulkaninfo --summary`. Fix: make the system libdrm win
(remove the ROCm path from /etc/ld.so.conf.d or LD_LIBRARY_PATH for graphics apps, then `sudo ldconfig`), or update
ROCm's bundled libdrm to >= 2.4.132. Not an SSH problem: offscreen Vulkan needs only /dev/dri/renderD*.
