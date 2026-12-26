#pragma once
// Low-level, API-neutral GPU device. Only renderers (BatchRenderer2D) talk to it; games never do.
// Backends: GLRenderDevice (OpenGL 3.3 / GLES 3 / WebGL2), NullRenderDevice.
//
// The contract is deliberately small, in the spirit of "no graphics API" designs:
//  - resources are plain handles. Create*/Destroy* return or take a handle immediately on any thread;
//    the GPU work behind them is queued and performed at the start of the next Execute();
//  - a frame is *data* (RenderFrame): linear arrays of instances / mesh data plus a sorted list of draw
//    commands that reference ranges of them. Execute() uploads each array once and issues the commands.
// Because recording never touches the GPU, a frame can be recorded on the simulation thread while the
// previous one is executed on a render thread that owns the graphics context.
#include <span>
#include <vector>
#include <utility>
#include <memory>
#include <string>
#include "macro/core/NonCopyable.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/render/NativeGraphics.hpp"
#include "macro/core/render/RenderTypes.hpp"
#include "macro/core/render/Splats.hpp"

namespace macro {

class IJobSystem;
class VirtualFileSystem;

class IRenderDevice : public NonCopyable {
public:
    virtual ~IRenderDevice() = default;

    /// Called on the thread that owns `context` (current), before any Execute().
    /// Worker threads the device may use (software rasteriser); call before Initialize. Ignored by GPU devices.
    virtual void SetJobSystem(IJobSystem*) {}
    /// Where compiled GPU programs are kept between runs (cache://gpu): call before Initialize. No-op where the
    /// device keeps nothing.
    virtual void SetFiles(VirtualFileSystem*) {}
    virtual bool Initialize(IGraphicsContext& context) = 0;
    /// Called on the thread that owns the context; releases every GPU object.
    virtual void Shutdown() = 0;
    virtual GraphicsApi Api() const = 0;

    // ---- resources: callable from any thread, applied at the next Execute()
    /// `pixels` is copied (RGBA8: 4 bytes per texel, R8: 1, RGBA16F: 4 floats); may be null.
    virtual TextureId CreateTexture(const TextureDesc& desc, const void* pixels) = 0;
    virtual void UpdateTexture(TextureId id, const TextureDesc& desc, const void* pixels) = 0;
    virtual void DestroyTexture(TextureId id) = 0;
    /// Compiles a material (see ShaderDesc). Errors are logged by the device when it compiles.
    virtual ShaderId CreateShader(const ShaderDesc& desc) = 0;
    virtual void DestroyShader(ShaderId id) = 0;

    // ---- frames: on the context thread
    /// 3D (Render3D.hpp): meshes live on the GPU; views in RenderFrame::views3D draw them. Devices without 3D
    /// return false / invalid ids (the front end then records nothing).
    virtual bool Supports3D() const { return false; }
    /// Blends in linear light with sRGB textures decoded (gfx); false: textures are used as stored (the GL path).
    virtual bool LinearBlending() const { return false; }
    virtual MeshId CreateMesh(const MeshData& mesh) { (void)mesh; return {}; }
    virtual void DestroyMesh(MeshId mesh) { (void)mesh; }
    /// New vertex data for a mesh (same count; indices unchanged): morph targets, CPU deformation.
    virtual void UpdateMeshVertices(MeshId mesh, std::span<const Vertex3D> vertices) { (void)mesh, (void)vertices; }
    /// Gaussian splats (Splats.hpp): the cloud's data goes to the GPU once; invalid id when unsupported.
    virtual SplatsId CreateSplats(const GaussianCloud& cloud) { (void)cloud; return {}; }
    virtual void DestroySplats(SplatsId splats) { (void)splats; }
    /// The API's own handle for a texture (OpenGL: the texture name; Vulkan: the VkImage), 0 when unknown or not
    /// created yet. Only on the thread that executes frames (IRenderHooks), where the handle is valid.
    virtual std::uint64_t NativeTexture(TextureId id) const { (void)id; return 0; }
    /// The graphics API underneath (for OpenXR's session binding). Api::None when it cannot be shared.
    virtual NativeGraphics Native() const { return {}; }
    /// Copies the 3D view drawn into `view` this frame into `target` (an image of the same API) as part of the next
    /// Execute. Call it on the render thread before Execute (IRenderHooks::BeforeExecute). False when unsupported.
    virtual bool ExportView(TextureId view, const NativeImageTarget& target) { (void)view, (void)target; return false; }

    virtual void Execute(const RenderFrame& frame) = 0;
    virtual RenderStats LastStats() const = 0;
    /// Shader compile/link errors and the like, collected since the last call (thread-safe).
    virtual std::string TakeError() { return {}; }
    /// What draws the frames, for the log: "OpenGL: <GPU>", "gfx / vulkan: <GPU>", ...
    virtual std::string Description() const { return {}; }
    /// Screenshots: a frame with RenderFrame::capture set passes its finished pixels to it. False if this device
    /// cannot (then capture is never called).
    virtual bool CanCapture() const { return false; }
    /// The device's own timings of the newest frame it has measured: (name, ms). Names starting with "[cpu]" are CPU
    /// work in the backend, "[wait]" waiting (vsync: acquire / next drawable), the others GPU time. Empty when the device measures nothing.
    virtual std::vector<std::pair<std::string, double>> TakeTimings() { return {}; }
    /// The GPU's capabilities in one line (gfx: GpuCapabilities::Summary), or empty. (Kept last: vtable order.)
    virtual std::string GpuSummary() const { return {}; }
    /// HDR display output where the window's display has it (Vulkan scRGB / HDR10, Metal EDR); SDR otherwise.
    /// `paperWhiteNits`: how bright SDR white (UI, text) looks; `peakNits`: the display's brightest. The 3D tone map
    /// then keeps highlights up to the display's headroom (peak / paper white) instead of clipping them at white.
    virtual void SetHdrOutput(bool on, float paperWhiteNits = 200.0f, float peakNits = 1000.0f) { (void)on, (void)paperWhiteNits, (void)peakNits; }
    /// The display's headroom over SDR white in use (1 = SDR output).
    virtual float DisplayHeadroom() const { return 1.0f; }
    /// Accessibility colour-vision filter for 3D views (IRenderer3D::SetColorVisionFilter forwards here).
    virtual void SetColorVisionFilter(std::uint8_t vision, float severity, bool simulate) { (void)vision, (void)severity, (void)simulate; }
    /// The device culls instanced draws itself (frustum + last frame's depth, View3D::gpuCulling): the front end then
    /// hands it every opaque copy, on screen or not, as instances (gfx). False: the front end culls (GL).
    virtual bool GpuCulls() const { return false; }
    /// Computes RenderFrame::radiance2D (2D radiance cascades): gfx.
    virtual bool SupportsRadiance2D() const { return false; }
    /// CreateTexture takes PixelFormat::BC7 (gfx on devices with GpuCapabilities::textureBC7).
    virtual bool SupportsBC7() const { return false; }
};

/// Picks the device implementation that matches the context's API (GL family -> GLRenderDevice).
std::unique_ptr<IRenderDevice> CreateRenderDevice(GraphicsApi api);
/// The 2D device built on gfx ops (Vulkan, WebGPU, software): what CreateRenderDevice returns for Vulkan / WebGPU.
std::unique_ptr<IRenderDevice> CreateGfxRenderDevice(GraphicsApi api);

/// Device that accepts every call and draws nothing (tests, servers, headless runs with a renderer).
class NullRenderDevice final : public IRenderDevice {
public:
    bool Initialize(IGraphicsContext&) override { return true; }
    void Shutdown() override {}
    GraphicsApi Api() const override { return GraphicsApi::None; }
    TextureId CreateTexture(const TextureDesc&, const void*) override { return TextureId{++m_next}; }
    void UpdateTexture(TextureId, const TextureDesc&, const void*) override {}
    void DestroyTexture(TextureId) override {}
    ShaderId CreateShader(const ShaderDesc&) override { return ShaderId{++m_next}; }
    void DestroyShader(ShaderId) override {}
    MeshId CreateMesh(const MeshData&) override { return MeshId{++m_next}; }
    SplatsId CreateSplats(const GaussianCloud&) override { return SplatsId{++m_next}; }
    void Execute(const RenderFrame& frame) override {
        m_stats = {};
        m_stats.drawCalls = static_cast<std::uint32_t>(frame.commands.size());
        m_stats.instances = static_cast<std::uint32_t>(frame.instances.size());
    }
    RenderStats LastStats() const override { return m_stats; }

private:
    std::uint32_t m_next = 0;
    RenderStats m_stats{};
};

} // namespace macro
