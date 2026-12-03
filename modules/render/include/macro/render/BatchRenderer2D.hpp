#pragma once
#include <vector>
#include "macro/render/IRenderDevice.hpp"
#include "macro/render/IRenderer2D.hpp"

namespace macro {

/// IRenderer2D implementation that records draws and flushes them as sorted batches through any
/// IRenderDevice.
class BatchRenderer2D final : public IRenderer2D {
public:
    explicit BatchRenderer2D(IRenderDevice& device);
    ~BatchRenderer2D() override;

    void BeginFrame(Vec2 framebufferPixels);
    void EndFrame(); ///< sorts, batches and submits everything recorded this frame

    void SetCamera(const Camera2D& camera) override { m_camera = camera; }
    const Camera2D& GetCamera() const override { return m_camera; }
    void SetReferenceResolution(ReferenceResolution ref) override;
    const CanvasScaler& Canvas() const override { return m_canvas; }
    Vec2 ViewportPixels() const override { return m_viewport; }
    void SetClearColor(Color color) override { m_clear = color; }

    void DrawSprite(const SpriteDraw& sprite) override;
    void DrawRect(Vec2 center, Vec2 size, float rotation, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawCircle(Vec2 center, float radius, Color color, std::int16_t layer, int segments, DrawSpace space) override;
    void DrawLine(Vec2 a, Vec2 b, float thickness, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawPolygon(std::span<const Vec2> points, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawMesh(std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices, TextureId texture,
                  std::int16_t layer, DrawSpace space) override;
    void DrawText(std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) override;

    TextureId WhiteTexture() const override { return m_white; }
    RenderStats Stats() const override { return m_stats; }

private:
    struct Command {
        DrawSpace space;
        std::int16_t layer;
        TextureId texture;
        std::uint32_t firstVertex, vertexCount;
        std::uint32_t firstIndex, indexCount;
        std::uint32_t sequence;
    };
    void Push(DrawSpace space, std::int16_t layer, TextureId texture, std::span<const Vertex2D> v, std::span<const std::uint32_t> i);
    void PushQuad(DrawSpace space, std::int16_t layer, TextureId texture, const Vec2 corners[4], const Rect& uv, Color color);

    IRenderDevice& m_device;
    ShaderId m_shader{};
    TextureId m_white{};
    Camera2D m_camera{};
    CanvasScaler m_canvas{};
    ReferenceResolution m_reference{1920, 1080};
    Vec2 m_viewport{1280, 720};
    Color m_clear = Color::FromHex(0x1E1E1EFF);
    std::vector<Vertex2D> m_vertices;
    std::vector<std::uint32_t> m_indices;
    std::vector<Command> m_commands;
    std::vector<Vertex2D> m_batchVertices;
    std::vector<std::uint32_t> m_batchIndices;
    RenderStats m_stats{};
};

} // namespace macro
