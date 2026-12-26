#pragma once
// Layer 1 (frame description) and the entry point that runs layers 2-3 (Renderer).
//
// A frame is recorded lazily: every call adds a node and returns a handle; nothing runs until EndFrame().
// The frame compiler (layer 2) then removes dead work, fuses kernels, plans memory and caches the compiled
// plan by the frame's *shape*, so the next frame with the same shape only replays it with new data.
//
//   auto& f = renderer.BeginFrame();
//   Image src  = f.Upload("source", desc, pixels);
//   Image soft = f.Kernel("soften", {src}, desc, [](KernelContext& k) { return (k.Sample(0, -1, 0) + k.Sample(0, 1, 0)) * 0.5f; });
//   f.Present(soft);
//   FrameStats s = renderer.EndFrame();
#include "macro/core/NativeWindow.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/FileSystem.hpp"
#include "macro/core/gfx/Image.hpp"
#include "macro/core/gfx/Kernel.hpp"
#include "macro/core/render/NativeGraphics.hpp"

namespace macro {
class IJobSystem;
}

namespace macro::gfx {

/// Storage format. The software backend computes in fp32 and rounds stores to the format's precision, so it
/// shows the same banding a GPU would.

/// Handle to an image produced by a frame node (valid for the frame it was recorded in).
struct Image {
    std::uint32_t node = kNone;
    ImageDesc desc{};
    bool IsValid() const noexcept { return node != kNone; }
};

/// A vertex for Raster: position in target pixels (0,0 = bottom-left), texture uv, colour.
struct Vertex {
    float x, y, u, v;
    float r, g, b, a;
};

enum class Blend : std::uint8_t { Opaque, Alpha, Additive, Multiply }; ///< Multiply: rgb = src * dst + dst * (1 - src.a) with src rgb PREMULTIPLIED by its alpha (= CSS multiply over), alpha as Alpha

/// Texture filtering for Raster. Like OpenGL's min/mag filters (and raylib's rlsw), the choice is made once per
/// triangle from its UV derivatives: magnified (a texel covers more than a pixel) uses `mag`, minified uses `min`.
/// The default keeps pixel art crisp up close and avoids sparkling when sprites are drawn small.
enum class Filter : std::uint8_t { Nearest, Linear };
struct Sampler {
    Filter mag = Filter::Nearest;
    Filter min = Filter::Linear;
};

/// How programs read a Texture.
///   Exact: from the heap, filtered in the program - the same numbers on every backend (tests, data, effects).
///   Filtered: a native GPU texture where the backend has them (Vulkan, Metal): mipmaps, hardware sRGB decode and
///     trilinear filtering (SampleUV; in kernels and vertex programs from the full-size level). Fewer memory reads
///     and no shimmer when minified, as in GL; results differ from Exact by filtering rounding. Only programs may
///     read it (it has no heap copy). Other backends read it as Exact.
enum class TextureMode : std::uint8_t { Exact, Filtered };

using KernelFn = std::function<Expr(KernelContext&)>;

/// What a vertex program returns for one corner: its position in target pixels (.xy) and the varyings the
/// fragment program reads with k.Varying(i).
struct VertexOutput {
    Expr position;
    std::vector<Expr> varyings;
};
using VertexFn = std::function<VertexOutput(KernelContext&)>;

/// Builds a program once, for the Raster overloads that take ready graphs.
KernelGraph BuildProgram(const KernelFn& program, std::uint8_t textures);
KernelGraph BuildVertexProgram(const VertexFn& vertex, std::uint32_t varyings);
struct ReadbackId {
    std::uint32_t value = kNone;
};

enum class NodeKind : std::uint8_t { Upload, Texture, Kernel, Raster, HistoryLoad, HistoryStore, Readback, Present, Storage, Compute };

/// A storage buffer (FrameBuilder::Storage): 32-bit words on the GPU, kept between frames, read and written in place
/// by kernels and compute steps (KernelContext::Load / Store / Atomic).
/// A storage buffer's words as CPU code sees them (FrameBuilder::HostCompute).
struct HostBuffer {
    std::uint32_t* words = nullptr;
    std::uint32_t count = 0;
    float* Floats() const noexcept { return reinterpret_cast<float*>(words); } // (the words are fp32 bit patterns)
};

struct StorageBuffer {
    std::uint32_t node = kNone;
    std::uint32_t words = 0;
    bool IsValid() const noexcept { return node != kNone; }
};

/// Which triangles a mesh pass skips: Back = clockwise on screen (counter-clockwise faces are the front).
enum class Cull : std::uint8_t { None, Back, Front };
/// What a mesh pass's vertices (or indices) make: triangles (3 each), lines (2 each, 1 pixel wide) or points (1
/// pixel each). Lines and points are never culled.
enum class Topology : std::uint8_t { Triangles, Lines, Points };

/// One mesh draw in a mesh pass: vertices from a mesh the caller keeps (persistent: a GPU backend uploads it once per
/// `key` and `version`, the software backend reads it in place - keep it valid until EndFrame), and the draw's own
/// record (model matrix, material values...) that the vertex program reads with k.Instance(i).
struct MeshDraw {
    std::uint64_t key = 0;               ///< identifies the mesh across frames (any unique number, e.g. a mesh id)
    std::uint64_t version = 0;           ///< bump when its vertices change
    std::span<const float> vertices;     ///< the whole mesh: vertexFloats floats per vertex, triangle list (or indexed, below)
    std::uint32_t firstVertex = 0, vertexCount = 0; ///< the range drawn (0 count = all)
    std::span<const float> record;       ///< instanceFloats floats
    /// Optional triangle list of indices into `vertices` (each vertex stored once: up to 3x less vertex work and
    /// memory). With indices, firstVertex / vertexCount select a range of indices.
    std::span<const std::uint32_t> indices;
    /// Copies of the draw (instancing): the vertex program tells them apart with k.InstanceIndex() - usually to
    /// read each one's data from MeshPass::buffers. At most 65535 per draw (split bigger crowds over draws).
    std::uint32_t instances = 1;
    /// GPU-driven count (with MeshPass::countBuffer): copies drawn = min(instances, word countWord of that buffer),
    /// e.g. what a culling compute step appended this frame. `instances` is then the most there can be.
    std::uint32_t countWord = 0;
};

/// What the window's swapchain expects (Renderer::Display; FrameBuilder::EncodeForDisplay converts to it).
///   Sdr: linear values 0..1 (the swapchain's sRGB encoding is applied by the backend), as always.
///   ExtendedLinear: linear Rec.709, values above 1 brighter than SDR white: Windows scRGB (1.0 = 80 nits), Apple EDR
///   and WebGPU "extended" canvases (1.0 = SDR white).
///   Hdr10: Rec.2020 primaries, SMPTE ST 2084 (PQ) encoded, 0..1 = 0..10000 nits (Vulkan HDR10 swapchains).
enum class DisplayEncoding : std::uint8_t { Sdr, ExtendedLinear, Hdr10 };
struct DisplayOutput {
    DisplayEncoding encoding = DisplayEncoding::Sdr;
    /// Output value of SDR white ("paper white"): scRGB paper white / 80 nits; 1 on EDR; ignored for Hdr10.
    float whiteScale = 1.0f;
    float paperWhiteNits = 200.0f; ///< Hdr10: SDR white in nits (Windows' "SDR content brightness"; 200 is common)
    /// Brightest value the display shows, in units of SDR white (the tone map's peak; 1 on SDR displays).
    float headroom = 1.0f;
};

/// A depth-tested pass of meshes (3D): see FrameBuilder::RasterMeshes.
struct MeshPass {
    std::uint32_t vertexFloats = 0;      ///< floats per vertex in the mesh buffers (Attribute(0..vertexFloats-1))
    std::uint32_t instanceFloats = 0;    ///< floats per draw record (Instance(0..instanceFloats-1))
    const KernelGraph* vertex = nullptr; ///< outputs: clip-space position (depth 0..1, y up), then `varyings` values
    std::uint32_t varyings = 0;
    const KernelGraph* fragment = nullptr; ///< reads k.Varying(i) (perspective-correct) and the textures
    KernelFn fragmentFn;                 ///< used when `fragment` is null: built this frame, so it may use k.Uniform
    /// Uniform values for a prebuilt `fragment` (materials built once, lights and camera changing every frame): build
    /// the graph with a KernelContext over a vector of your own, then pass this frame's values in the same order -
    /// the graph's Uniform(i) reads uniforms[i]. The graph (and so the compiled plan) stays the same every frame.
    std::span<const std::array<float, 4>> uniforms;
    std::span<const Image> textures;
    /// Storage buffers the vertex and fragment programs read (k.Load / k.LoadWord, buffer i = buffers[i]): data a
    /// compute step made on the GPU this frame or kept from earlier ones (agents, particles, bones). Fragment programs
    /// may also write them (k.Store / k.Atomic) where FrameBuilder::FragmentStores(): depth is then tested first.
    std::span<const StorageBuffer> buffers;
    std::span<const MeshDraw> draws;
    /// GPU-driven instance counts: buffers[countBuffer] holds each draw's count at MeshDraw::countWord; -1 = none.
    int countBuffer = -1;
    Blend blend = Blend::Opaque;
    Image base{};                        ///< drawn onto this image (earlier passes of the same view); invalid = clear
    std::array<float, 4> clear{0, 0, 0, 1};
    /// Depth buffer, shared by name between the passes of one view (the size of the target); "" = a private one.
    std::string_view depth;
    bool clearDepth = true, depthTest = true, depthWrite = true;
    Cull cull = Cull::Back;
    Topology topology = Topology::Triangles;
};


/// One recorded operation (public so the compiler, backends and tests can inspect frames).
struct FrameNode {
    NodeKind kind = NodeKind::Kernel;
    std::string name;
    ImageDesc desc{};                    ///< the image this node produces (none for sinks)
    std::vector<std::uint32_t> inputs;   ///< producing nodes of the images it reads
    KernelGraph kernel;                  ///< Kernel
    std::vector<float> pixels;           ///< Upload: RGBA fp32, width*height*4
    std::span<const float> texture;      ///< Texture: the caller's pixels (not copied; read only if `version` is new)
    std::span<const std::uint32_t> texturePacked; ///< Texture alternative for RGBA8 / SRGBA8: one word per pixel (r in the low byte)
    std::uint64_t version = 0;           ///< Texture: content version
    TextureMode textureMode = TextureMode::Exact; ///< Texture: how programs read it
    std::vector<Vertex> vertices;        ///< Raster: triangle list
    // Raster with a fragment program (`program` true): `kernel` is the program, `vertexData` the triangle list
    // (per vertex: x, y, then `varyings` float4s), inputs = the program's textures, then `base` if any.
    bool program = false;
    bool hasBase = false;                ///< drawn onto inputs.back() instead of a cleared image
    std::uint32_t varyings = 0;
    std::vector<float> vertexData;
    // Instanced raster (`instanced` true): `vertexData` holds `instanceFloats` floats per quad and `vertexProgram`
    // places each of its 6 corners (two triangles) on the GPU - the CPU never writes vertices.
    bool instanced = false;
    std::uint32_t instanceFloats = 0;
    std::uint32_t copyWords = 0;         ///< Compute from CopyStorage: a plain copy of this many words (storage 0 -> 1) the backend may do natively
    KernelGraph vertexProgram;
    /// Vertices drawn: 6 per instance, or the triangle list's vertex count.
    std::uint32_t RasterVertexCount() const noexcept {
        if (mesh) {
            std::uint32_t n = 0;
            for (const MeshDraw& d : draws) { n += d.vertexCount; }
            return n;
        }
        if (instanced) { return instanceFloats ? std::uint32_t(vertexData.size() / instanceFloats) * 6u : 0u; }
        return program ? std::uint32_t(vertexData.size() / (2 + 4 * std::size_t(varyings))) : std::uint32_t(vertices.size() / 3 * 3);
    }
    // Mesh pass (`mesh` true; FrameBuilder::RasterMeshes): `draws` say which mesh vertices to draw, `vertexData` holds
    // their records (instanceFloats each), `vertexProgram` gives clip-space positions.
    bool mesh = false;
    std::vector<MeshDraw> draws;          ///< records point into vertexData once pushed
    std::uint32_t vertexFloats = 0;
    int countBuffer = -1;                 ///< MeshPass::countBuffer (the vertex program already culls copies past it)
    std::string depthName;
    bool clearDepth = true, depthTest = true, depthWrite = true;
    Cull cull = Cull::Back;
    Topology topology = Topology::Triangles; ///< mesh passes
    std::array<float, 4> clear{0, 0, 0, 0};
    /// Raster: only pixels with x0 <= x < x1, y0 <= y < y1 (target pixels, like the vertex positions) are drawn;
    /// x1 <= x0 = no limit. Set with FrameBuilder::SetScissor.
    std::array<int, 4> scissor{0, 0, 0, 0};
    bool Scissored() const noexcept { return scissor[2] > scissor[0]; }
    Blend blend = Blend::Alpha;
    Sampler sampler{};
    std::string history;                 ///< HistoryLoad / HistoryStore / Texture / Storage: name of the persistent image / buffer
    std::vector<std::uint32_t> storage;  ///< Kernel / Compute: the Storage nodes of its buffers (KernelContext buffer i)
    /// Compute made by HostCompute (software backend only): plain CPU code over the buffers, instead of the kernel.
    std::function<void(std::span<const struct HostBuffer>, IJobSystem*)> host;
    std::uint32_t words = 0;             ///< Storage: size in words
    std::uint32_t uniformBase = 0;       ///< the graph's Uniform(i) reads the frame's uniform uniformBase + i (MeshPass::uniforms)
    std::span<const std::uint32_t> storageData; ///< Storage: contents sent when `version` changes (empty: zeros)
    /// Storage made by AccelerationStructure: the triangles (9 floats each: 3 vertices) the backend builds a hardware
    /// acceleration structure from, and the 4 words it writes the structure's address into before the frame's uploads
    /// (`storageData` views them). Rebuilt when `version` changes.
    std::span<const float> accelVertices;
    std::shared_ptr<std::array<std::uint32_t, 4>> accelHandle;
    std::function<void(ImageData&&)> done; ///< Readback (ReadbackLater): receives the pixels when the GPU is done
    NativeImageTarget external;           ///< Readback made by Export: copy into this image instead (Vulkan)
};

class FrameBuilder {
public:
    /// Pixels from the CPU, copied to the GPU every frame (for images that change every frame: video, a CPU
    /// simulation). For anything that stays the same between frames use Texture.
    Image Upload(std::string_view name, ImageDesc desc, std::span<const float> rgba);
    /// A texture kept on the GPU between frames (sprite atlases, fonts, level art): its pixels cross to the GPU only
    /// the first time and whenever `version` changes - bump it after editing them. `rgba` is not copied: keep it
    /// valid until EndFrame. Kernels and rasters read it in place (no per-frame copy).
    Image Texture(std::string_view name, ImageDesc desc, std::span<const float> rgba, std::uint64_t version = 0, TextureMode mode = TextureMode::Exact);
    /// The same for 8-bit textures (desc.format RGBA8 or SRGBA8) given as they are stored: one word per pixel, red in
    /// the low byte (SRGBA8: sRGB-encoded colour). GPU backends copy the words as they are - no float copy, no
    /// re-encoding: a quarter of the memory of `rgba` while it is uploaded.
    Image Texture(std::string_view name, ImageDesc desc, std::span<const std::uint32_t> packed, std::uint64_t version = 0, TextureMode mode = TextureMode::Exact);
    Image Kernel(std::string_view name, std::initializer_list<Image> inputs, ImageDesc out, const KernelFn& fn) {
        return Kernel(name, std::span<const Image>(inputs.begin(), inputs.size()), out, fn);
    }
    /// Same, for input lists built at run time (effects with optional stages).
    Image Kernel(std::string_view name, std::span<const Image> inputs, ImageDesc out, const KernelFn& fn);
    /// A kernel that also reads (or writes) storage buffers: k.Load(i, ...) etc. use buffers[i].
    Image Kernel(std::string_view name, std::span<const Image> inputs, std::span<const StorageBuffer> buffers, ImageDesc out, const KernelFn& fn);
    /// A storage buffer of `words` 32-bit words, kept on the GPU under `name` between frames and changed in place
    /// by compute steps (simulations, particle and crowd state, GPU-built lists, counters). `data` (not copied;
    /// valid until EndFrame) is sent the first time and whenever `version` changes; without data the buffer keeps
    /// what the GPU left in it (zeros when new or resized). Sizes are limited by the device's heap, not by image limits.
    StorageBuffer Storage(std::string_view name, std::uint32_t words, std::span<const std::uint32_t> data = {}, std::uint64_t version = 0);
    /// A hardware ray-tracing acceleration structure over `vertices` (9 floats per triangle; not copied, read only when
    /// `version` is new), for backends with GpuCapabilities::rayQuery. Kernels read its address from the returned
    /// 4-word buffer (KernelContext::RayQueryHit(Load(buffer, 0), ...)); lib/RayTracing.hpp wraps all of this.
    StorageBuffer AccelerationStructure(std::string_view name, std::span<const float> vertices, std::uint64_t version);
    /// Plain CPU code as a compute step, for backends that run on the CPU (HostComputeAvailable(): the software
    /// backend): `fn` gets the buffers' words and the renderer's job system when the step runs, in frame order. The
    /// kernel library uses it to hand the software backend's work to native SIMD code (lib::MatMul -> core Sgemm)
    /// instead of interpreting a kernel. Elsewhere it records nothing; callers check HostComputeAvailable() first.
    void HostCompute(std::string_view name, std::span<const StorageBuffer> buffers, std::function<void(std::span<const HostBuffer>, IJobSystem*)> fn);
    bool HostComputeAvailable() const noexcept { return m_hostCompute; }
    void SetHostComputeAvailable(bool on) noexcept { m_hostCompute = on; }
    /// Whether this frame's backend runs ray queries (set by the Renderer from its capabilities).
    bool HardwareRayQuery() const noexcept { return m_rayQuery; }
    /// Raster fragment programs may write storage (GpuCapabilities::fragmentStores): per-pixel lists.
    bool FragmentStores() const noexcept { return m_fragmentStores; }
    void SetFragmentStores(bool on) noexcept { m_fragmentStores = on; }
    /// KernelContext::Interlock works in raster fragment programs (GpuCapabilities::fragmentInterlock).
    bool FragmentInterlock() const noexcept { return m_fragmentInterlock; }
    void SetFragmentInterlock(bool on) noexcept { m_fragmentInterlock = on; }
    void SetHardwareRayQuery(bool on) noexcept { m_rayQuery = on; }
    /// A compute step: `fn` runs once per invocation of a threadsX x threadsY grid (k.ThreadId(), k.ThreadIndex()),
    /// reading `images` like a kernel and reading / writing / atomically updating `buffers`. It produces no image;
    /// its effects are what later steps of this frame and later frames see. Always runs (never removed as dead).
    void Compute(std::string_view name, std::uint32_t threadsX, std::uint32_t threadsY, std::span<const Image> images,
                 std::span<const StorageBuffer> buffers, const KernelFn& fn);
    /// Copies `words` words from the start of `src` to the start of `dst` (different buffers). Vulkan and Metal use
    /// the driver's copy (vkCmdCopyBuffer / a blit), the software backend memcpy; WebGPU, or with `driverCopy` false, a compute step with
    /// 8 float4 per thread.
    void CopyStorage(std::string_view name, StorageBuffer src, StorageBuffer dst, std::uint32_t words, bool driverCopy = true);
    /// Triangles (3 vertices each) into a new image. Edges follow the top-left rule (a pixel on an edge shared by
    /// two triangles is drawn exactly once, so blended meshes have no seams); vertex colour multiplies the texture
    /// (optional), filtered as `sampler` says. Cleared to `clear` first.
    Image Raster(std::string_view name, ImageDesc target, std::span<const Vertex> triangles, Image texture = {},
                 Blend blend = Blend::Alpha, std::array<float, 4> clear = {0, 0, 0, 0}, Sampler sampler = {});
    /// Triangles drawn with a fragment program written in kernel ops - the general form of Raster.
    ///   vertices: per vertex x, y (target pixels, 0,0 = bottom-left), then `varyings` float4s, which the program
    ///             reads interpolated with k.Varying(i);
    ///   textures: the program's inputs (k.SampleUV(i, uv) bilinear, k.SampleNearest(i, uv), k.Sample(i));
    ///   base:     the image to draw onto (layering several draws); invalid = start from `clear`.
    /// The program returns the colour; `blend` combines it with what is there (Alpha uses its .w). Fwidth works
    /// as on a GPU (2x2 pixel quads), for edges that stay one pixel soft at any scale.
    Image Raster(std::string_view name, ImageDesc target, std::span<const float> vertices, std::uint32_t varyings,
                 std::span<const Image> textures, const KernelFn& program, Blend blend = Blend::Alpha, Image base = {},
                 std::array<float, 4> clear = {0, 0, 0, 0});
    /// Quads placed on the GPU: `instances` holds `floatsPerInstance` floats per quad (positions, sizes, colours -
    /// whatever the vertex program needs), and `vertex` runs once per corner (6 per quad), reading them with
    /// k.Instance(i) and the corner with k.Corner(), and returns the corner's position in target pixels plus
    /// `varyings` values for `program`. The CPU sends a few floats per quad instead of six full vertices.
    Image Raster(std::string_view name, ImageDesc target, std::span<const float> instances, std::uint32_t floatsPerInstance,
                 const VertexFn& vertex, std::uint32_t varyings, std::span<const Image> textures, const KernelFn& program,
                 Blend blend = Blend::Alpha, Image base = {}, std::array<float, 4> clear = {0, 0, 0, 0});
    /// Same, with both programs built once and reused every frame (no graph building per draw). The graphs must not
    /// use k.Uniform (uniform slots belong to one frame); `vertex.outputs` = position, then the varyings.
    Image Raster(std::string_view name, ImageDesc target, std::span<const float> instances, std::uint32_t floatsPerInstance,
                 const KernelGraph& vertex, std::uint32_t varyings, std::span<const Image> textures, const KernelGraph& program,
                 Blend blend = Blend::Alpha, Image base = {}, std::array<float, 4> clear = {0, 0, 0, 0});
    /// Meshes in 3D: for every draw, the vertex program runs per vertex (Attribute = the vertex's floats, Instance =
    /// the draw's record) and returns a clip-space position; triangles are clipped, culled and depth-tested against
    /// the pass's depth buffer, and the fragment program colours what is visible. Several passes into one view share
    /// a depth buffer by name and chain with `base` (opaque pass, then blended pass; or one pass per set of textures).
    /// Shadow maps: a pass into an RGBA32F image whose fragment program returns the depth.
    Image RasterMeshes(std::string_view name, ImageDesc target, const MeshPass& pass);
    /// The persistent image `name` as the previous frame left it (zeros the first time).
    Image History(std::string_view name, ImageDesc desc);
    /// Keeps `image` as the persistent image `name` for the next frame.
    void StoreHistory(std::string_view name, Image image);
    /// The image's pixels on the CPU right after EndFrame (Renderer::Read). The CPU waits for the GPU to finish this
    /// frame: fine for tests and tools, a stall in a game loop - prefer ReadbackLater there.
    ReadbackId Readback(Image image);
    /// The image's pixels without waiting: `done` is called from a later EndFrame (usually two frames on, when the
    /// GPU has finished this one - at once on the software backend), or when the renderer is destroyed. For
    /// screenshots, photo mode and GPU -> CPU data that can wait (picking, simulation results).
    void ReadbackLater(Image image, std::function<void(ImageData&&)> done);
    /// ReadbackLater callbacks recorded (in any frame) and not yet called: the renderer does not skip unchanged frames
    /// while one is due (backends deliver them while executing later frames - a static screen left a screenshot waiting).
    int PendingLaterReadbacks() const noexcept { return m_pendingLater->load(std::memory_order_acquire); }
    void Present(Image image);
    /// Converts a linear image (SDR white = 1, brighter above) into what `display` expects: unchanged for Sdr,
    /// scaled for ExtendedLinear, Rec.2020 + PQ for Hdr10. Present the result.
    Image EncodeForDisplay(Image linear, const DisplayOutput& display);
    /// Copies `image` into an image owned by someone else (an OpenXR swapchain image) at the end of the frame's GPU
    /// work, converting the format (and encoding sRGB when the target is sRGB). Vulkan only; other backends drop it.
    void Export(Image image, const NativeImageTarget& target);

    const std::vector<FrameNode>& Nodes() const noexcept { return m_nodes; }
    const std::vector<std::array<float, 4>>& Uniforms() const noexcept { return m_uniforms; }
    void Reset();

    /// Clip rectangle for the Raster calls that follow (target pixels: x0, y0 inclusive, x1, y1 exclusive); UI lists,
    /// scrolling panels. ClearScissor (or an empty rectangle) draws everywhere again.
    void SetScissor(int x0, int y0, int x1, int y1) noexcept { m_scissor = {x0, y0, x1, y1}; }
    void ClearScissor() noexcept { m_scissor = {0, 0, 0, 0}; }

private:
    std::array<int, 4> m_scissor{0, 0, 0, 0};
    bool m_rayQuery = false;
    bool m_fragmentStores = false, m_fragmentInterlock = false;
    bool m_hostCompute = false;
    std::shared_ptr<std::atomic<int>> m_pendingLater = std::make_shared<std::atomic<int>>(0);
    std::uint32_t Push(FrameNode node);
    std::vector<FrameNode> m_nodes;
    std::vector<std::array<float, 4>> m_uniforms;
};

struct CompileOptions {
    bool fusion = true;
    bool aliasing = true;
    bool replay = true;               ///< reuse the compiled plan when the frame's shape repeats
    bool skipUnchanged = true;        ///< skip the whole frame when nothing changed (no history reads)
    std::uint32_t fusionBudget = 96;  ///< max recomputed nodes accepted when inlining a producer
    int debug = -1;                   ///< -1: Switches::debug; 0 quiet; 1 plan; 2 plan + generated Slang
};

/// Bench hook (report A: what do storage bounds checks cost?): false drops the checks from emitted Vulkan kernels.
/// Unsafe - an out-of-range index then touches other buffers. Only the bounds-check benchmark in gfx_tests uses it.
void SetStorageBoundsChecksForBench(bool on) noexcept;
bool StorageBoundsChecks() noexcept;

/// What this GPU can do, probed once at start (like the CPU's SIMD level): ops are lowered per capability, with a
/// plain-maths fallback (ray tracing: hardware queries or a BVH walk in compute; matrix units or loops; ...).
struct GpuCapabilities {
    std::string device;                  ///< name
    bool cpu = false;                    ///< a software device (llvmpipe, the software backend)
    std::uint32_t subgroupSize = 0;      ///< 0: no subgroup ops
    bool float16 = false, int8Dot = false, int64 = false, atomics64 = false;
    bool matrixUnits = false;            ///< cooperative matrix / simdgroup_matrix (ML ops: denoise, upscale)
    bool tensorOps = false;              ///< Metal 4 tensor ops (KernelContext::TensorMatMul: the M5's neural accelerators); probed by compiling one
    std::string matrixShapes;            ///< Vulkan: the cooperative-matrix shapes ("16x16x16 f16*f16+f32 sg", ...)
    bool rayQuery = false;               ///< hardware ray tracing from any shader
    bool meshShaders = false;
    bool bindless = false;               ///< large descriptor arrays (native textures: TextureMode::Filtered)
    bool videoDecode = false, videoEncode = false; ///< hardware video (Vulkan Video, VideoToolbox, ...)
    std::uint64_t maxBufferBytes = 0;    ///< largest storage buffer range (the heap's ceiling)
    std::uint32_t maxTextureSize = 0;
    /// Raster fragment programs may write storage buffers (k.Store / k.Atomic): per-pixel lists (order-independent
    /// transparency). Vulkan: fragmentStoresAndAtomics; Metal and the software backend: always; WebGPU, GL: no.
    bool fragmentStores = false;
    /// KernelContext::Interlock runs (fragments of one pixel one at a time, in draw order): Vulkan
    /// VK_EXT_fragment_shader_interlock, Metal raster order groups, the software rasteriser (ordered by design).
    bool fragmentInterlock = false;
    /// BC7 textures sample natively (Format::BC7 / BC7SRGB): Vulkan textureCompressionBC.
    bool textureBC7 = false;
    /// One line for the log: "AMD Radeon RX 7900 XTX: subgroup 64, f16, i8dot, matrix, rayquery, mesh, ..."
    std::string Summary() const;
};

struct FrameStats {
    bool compiled = false;   ///< false: the plan was replayed from the cache
    bool skipped = false;    ///< nothing changed: the previous output was kept
    std::uint32_t recordedNodes = 0, executedKernels = 0, fusedAway = 0, deadRemoved = 0;
    std::uint32_t provenAccesses = 0; ///< storage loads / stores the range analysis proved in range (no bounds check)
    std::uint32_t transientImages = 0, transientBuffers = 0; ///< images vs. memory buffers after aliasing
    std::uint32_t texturesUploaded = 0; ///< Texture pixels sent to the GPU this frame (0 in a steady state)
    double compileMs = 0.0, executeMs = 0.0;
    struct StepTime { std::string name; double ms = 0.0; };
    std::vector<StepTime> steps; ///< wall time per executed step (raster, kernels, ...) - the profiler's raw data
    /// The memory checker (MemoryCheck.cpp), when the plan was compiled: accesses not proven free of races between
    /// threads of one step (listed in the plan text), and of those the errors (workgroup memory in a LoopWhile).
    std::uint32_t memoryFindings = 0, memoryErrors = 0;
    /// Barriers between steps this frame, and those left out because the steps around them touch no common memory
    /// (dependency-based barriers: Vulkan; MACRO_GFX_FULL_BARRIERS=1 puts one between every two steps again).
    std::uint32_t barriers = 0, barriersSkipped = 0;
    /// GPU memory (MB, device-local heaps) this process uses and may use before the system starts evicting
    /// (VK_EXT_memory_budget; 0 where unknown). Refreshed every 30 frames.
    std::uint32_t gpuMemoryUsedMB = 0, gpuMemoryBudgetMB = 0;
};

/// VSync: wait for the display (no tearing, least power). LowLatency: newest frame wins (mailbox; falls back to
/// VSync). Immediate: no waiting, may tear (benchmarks).
enum class PresentMode : std::uint8_t { VSync, LowLatency, Immediate };


/// Which layer-3 backend runs the compiled frames. Default = Switches::defaultBackend ("vulkan", "metal", else software),
/// else Software natively; WebGPU in the Web build. A requested backend that is unavailable falls back to Software
/// (BackendError() says why).
enum class Backend : std::uint8_t { Default, Software, Vulkan, WebGpu, Metal };

class Renderer {
public:
    explicit Renderer(IJobSystem* jobs = nullptr, CompileOptions options = {}, Backend backend = Backend::Default);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    FrameBuilder& BeginFrame();
    FrameStats EndFrame();
    const ImageData& Presented() const;
    const ImageData* Read(ReadbackId id) const;
    CompileOptions& Options() noexcept;
    /// Text of the last compiled plan (what MACRO_RENDER_DEBUG prints).
    const std::string& LastPlanText() const;
    /// Slang source generated for the kernels of the last compiled plan.
    const std::vector<std::string>& LastSlang() const;
    /// Present into a window from now on: the frame's Present step goes to the screen instead of Presented() (which
    /// then stays empty; use Readback for screenshots). False if this backend cannot present there (the software
    /// backend cannot yet; frames then stay offscreen) - WindowError() says why.
    bool AttachWindow(const NativeWindow& window, PresentMode mode = PresentMode::VSync);
    /// Call when the window's size in pixels changes (the image is scaled to fit, keeping its aspect ratio).
    void ResizeWindow(std::uint32_t width, std::uint32_t height);
    const std::string& WindowError() const;
    /// Ask for HDR output (Vulkan: an scRGB or HDR10 swapchain where the display has one; Metal: EDR; WebGPU: an
    /// extended canvas). Takes effect with the next swapchain; Display() says what the window got (Sdr otherwise).
    /// `paperWhiteNits` / `peakNits`: the user's display settings (Windows reports neither through Vulkan).
    void RequestHdr(bool on, float paperWhiteNits = 200.0f, float peakNits = 1000.0f);
    DisplayOutput Display() const;
    /// Keep the GPU driver's compiled programs between runs, in `folder` (one file per GPU model): after the first
    /// run, the first frame skips the driver's shader compiles (RX 7900 XTX: 93 ms -> a few ms). Call before the
    /// first frame; `files` must outlive the renderer. Saved when no new programs were compiled for 60 frames, and
    /// when the renderer is destroyed. False if this backend has nothing to keep (software).
    bool UseProgramCache(VirtualFileSystem& files, const Uri& folder = Uri("cache://gpu/"));
    /// Writes the program cache now (normally automatic). False if nothing was written.
    bool SaveProgramCache();
    /// "software", or "vulkan: <device name>".
    std::string BackendName() const;
    /// The device's capabilities (probed when the backend started).
    const GpuCapabilities& Capabilities() const;
    /// True once texture `name` at `version` is held by the backend: later frames may pass it with no pixels (same
    /// name, desc and version), so the caller can free its copy - as with GL, the GPU keeps the only one.
    bool TextureResident(std::string_view name, std::uint64_t version) const;
    /// The texture `name` / the kept mesh `key` (MeshDraw::key) will not be drawn again: its GPU memory is freed (and
    /// reused). Call between frames; using it again later uploads it again.
    void ReleaseTexture(std::string_view name);
    void ReleaseMesh(std::uint64_t key);
    /// The API handles underneath (Vulkan: instance, device, queue) - for OpenXR's session binding.
    NativeGraphics Native() const;
    const std::string& BackendError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

struct PngOptions {
    bool sixteenBit = false; ///< 16 bits per channel (lossless screenshots of RGBA16F/32F images, no banding)
    int effort = 1;          ///< 0 = stored (fastest, largest), 1 = filtered + deflate, 2 = slower, smaller
};

/// Encodes an image (linear RGBA, row 0 at the bottom) as an sRGB PNG in memory. Lossless at the chosen depth.
ByteBuffer EncodePng(const ImageData& image, PngOptions options = {});

/// Saves an image through the virtual file system - never a raw OS path:
///   SaveImage(files, Uri("screenshots://crt_0001.png"), image, {.sixteenBit = true});
/// Public schemes (screenshots://, exports://) land in the user's Pictures/Documents folder, or become a browser
/// download on the Web; internal ones (cache://, save://) stay in the app's hidden folders.
bool SaveImage(VirtualFileSystem& files, const Uri& uri, const ImageData& image, PngOptions options = {});

} // namespace macro::gfx
