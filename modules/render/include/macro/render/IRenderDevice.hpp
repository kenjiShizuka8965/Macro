#pragma once
// Low-level, API-neutral GPU device. Only BatchRenderer2D (and other renderers) talk to it;
// games never do. Backends: GLRenderDevice (OpenGL 3.3 / GLES 3 / WebGL2), NullRenderDevice.
#include <memory>
#include <span>
#include "macro/core/PlatformEvents.hpp"
#include "macro/render/RenderTypes.hpp"

namespace macro {

class IRenderDevice {
public:
    virtual ~IRenderDevice() = default;
    virtual bool Initialize(IGraphicsContext& context) = 0;
    virtual void Shutdown() = 0;
    virtual GraphicsApi Api() const = 0;

    virtual TextureId CreateTexture(const TextureDesc& desc, const void* pixels) = 0;
    virtual void UpdateTexture(TextureId id, const TextureDesc& desc, const void* pixels) = 0;
    virtual void DestroyTexture(TextureId id) = 0;

    virtual ShaderId CreateShader(const ShaderDesc& desc) = 0;
    virtual void DestroyShader(ShaderId id) = 0;

    virtual void BeginFrame(Vec2 framebufferSize, Color clear) = 0;
    virtual void SetViewport(const Rect& pixels) = 0;
    /// Draws indexed triangles in one call. `viewProjection` maps world/canvas units to clip space.
    virtual void DrawIndexed(ShaderId shader, TextureId texture, BlendMode blend, const Mat3& viewProjection,
                             std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices) = 0;
    virtual void EndFrame() = 0;
};

/// Picks the device implementation that matches the context's API (GL family -> GLRenderDevice).
std::unique_ptr<IRenderDevice> CreateRenderDevice(GraphicsApi api);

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
    void BeginFrame(Vec2, Color) override {}
    void SetViewport(const Rect&) override {}
    void DrawIndexed(ShaderId, TextureId, BlendMode, const Mat3&, std::span<const Vertex2D>, std::span<const std::uint32_t>) override {}
    void EndFrame() override {}

private:
    std::uint32_t m_next = 0;
};

} // namespace macro
