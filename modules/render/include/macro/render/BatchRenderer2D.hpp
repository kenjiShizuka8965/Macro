#pragma once
#include <algorithm>
#include <unordered_map>
#include <array>
#include <string>
#include <vector>
#include "macro/core/render/Font.hpp"
#include "macro/core/render/IRenderDevice.hpp"
#include "macro/core/render/IRenderer2D.hpp"

namespace macro {

/// IRenderer2D implementation that *records* a frame as data (RenderFrame) for an IRenderDevice.
///
/// Every draw becomes one 64-byte Instance2D (sprites, rects, glyphs, circles, rings, lines, material
/// quads) or, rarely, a mesh range (polygons, user meshes). EndFrame() sorts the recorded draws by
/// (space, layer, shader, texture, submission order), lays the instances out in that order and merges
/// runs that share GPU state into single instanced draw commands. Draw order is guaranteed between
/// layers; inside one layer, draws are grouped by shader/texture (the usual batching trade-off).
///
/// Recording never touches the GPU: the finished RenderFrame can be executed on another thread.
class BatchRenderer2D final : public IRenderer2D {
public:
    explicit BatchRenderer2D(IRenderDevice& device);
    ~BatchRenderer2D() override;

    void BeginFrame(Vec2 framebufferPixels, float timeSeconds = 0.0f);
    /// Finishes recording: sorts, merges and moves the frame into `out` (whose storage is recycled).
    void EndFrame(RenderFrame& out);

    void SetCamera(const Camera2D& camera) override { m_camera = camera; }
    void SetViewports(std::span<const Viewport> viewports) override;
    void SetViewport(int index) override { m_currentViewport = index < int(m_viewports.size()) ? index : -1; }
    int ViewportAt(Vec2 pixel) const override;
    Vec2 ViewportToWorld(int viewport, Vec2 pixel) const override;
    const Camera2D& GetCamera() const override { return m_camera; }
    void SetReferenceResolution(ReferenceResolution ref) override;
    const CanvasScaler& Canvas() const override { return m_canvas; }
    Vec2 ViewportPixels() const override { return m_viewport; }
    void SetClearColor(Color color) override { m_clear = color; }

    void DrawSprite(const SpriteDraw& sprite) override;
    void DrawRect(Vec2 center, Vec2 size, float rotation, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawCircle(Vec2 center, float radius, Color color, std::int16_t layer, int segments, DrawSpace space) override;
    void PushClip(Rect rect, DrawSpace space) override;
    void SetBlendMode(BlendMode mode) override { m_blend = mode; }
    void PopClip() override;
    void DrawRoundedRect(Vec2 center, Vec2 size, float radius, Color color, float border, std::int16_t layer, DrawSpace space) override;
    void DrawRing(Vec2 center, float radius, float width, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawLine(Vec2 a, Vec2 b, float thickness, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawPolygon(std::span<const Vec2> points, Color color, std::int16_t layer, DrawSpace space) override;
    void DrawMesh(std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices, TextureId texture,
                  std::int16_t layer, DrawSpace space) override;
    void DrawText(std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) override;
    float MeasureText(std::string_view text, float height, DrawSpace space) const override;
    void DrawText(const Font& font, std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) override;
    float MeasureText(const Font& font, std::string_view text, float height, DrawSpace space) const override;
    void DrawMaterial(const MaterialDraw& draw) override;

    ShaderId CreateMaterial(std::string_view glslMaterial) override { return m_device.CreateShader(ShaderDesc{glslMaterial, {}}); }
    ShaderId CreateMaterial(MaterialFn program) override { return m_device.CreateShader(ShaderDesc{{}, std::move(program)}); }
    void DestroyMaterial(ShaderId material) override { m_device.DestroyShader(material); }
    TextureId CreateTexture(const TextureDesc& desc, const void* pixels) override {
        const TextureId id = m_device.CreateTexture(desc, pixels);
        const std::size_t bpp = desc.format == PixelFormat::R8 ? 1 : desc.format == PixelFormat::RGBA16F ? 8 : 4;
        if (id.IsValid()) {
            m_textureBytes[id.value] = desc.format == PixelFormat::NV12 ? Nv12Bytes(std::max(desc.width, 0), std::max(desc.height, 0))
                                                                        : std::size_t(std::max(desc.width, 0)) * std::size_t(std::max(desc.height, 0)) * bpp;
        }
        return id;
    }
    void UpdateTexture(TextureId texture, const TextureDesc& desc, const void* pixels) override { m_device.UpdateTexture(texture, desc, pixels); }
    void DestroyTexture(TextureId texture) override {
        m_textureBytes.erase(texture.value);
        m_device.DestroyTexture(texture);
    }
    /// Resource monitor: texture memory created through this renderer (CPU-side estimate of the GPU copies).
    std::size_t TextureBytes() const noexcept {
        std::size_t total = 0;
        for (const auto& [id, bytes] : m_textureBytes) { total += bytes; }
        return total;
    }
    std::size_t TextureCount() const noexcept { return m_textureBytes.size(); }

    TextureId WhiteTexture() const override { return m_white; }
    RenderStats Stats() const override { return m_stats; }
    bool SupportsRadiance2D() const override { return m_device.SupportsRadiance2D(); }
    void ComputeRadiance2D(const Radiance2DJob& job) override { m_radiance.push_back(job); }

private:
    struct Item {
        std::uint64_t key;      ///< space | layer | shader | texture
        std::uint32_t sequence; ///< submission order (stable tie-break)
        std::uint32_t index;    ///< instance index, or mesh range index
        bool mesh;
        BlendMode blend;
        ShaderId shader;
        TextureId texture0, texture1;
        DrawSpace space;
        std::uint16_t clip = 0; ///< index into m_clips (0 = none)
        std::int8_t viewport = -1; ///< world draws: the split-screen viewport (-1 = the main camera)
        TextureId texture2{};
    };
    struct MeshRange { std::uint32_t firstIndex, count; };

    void PushInstance(const Instance2D& instance, DrawSpace space, std::int16_t layer, TextureId texture,
                      ShaderId shader = {}, TextureId texture1 = {}, TextureId texture2 = {});
    static std::uint64_t Key(DrawSpace space, std::int16_t layer, ShaderId shader, TextureId texture);
    BlendMode m_blend = BlendMode::Alpha; ///< SetBlendMode: for the draws that follow
    std::vector<std::array<int, 4>> m_clips{{0, 0, 0, 0}}; ///< this frame's clip rectangles (framebuffer pixels); 0 = none
    std::vector<std::uint16_t> m_clipStack;

    IRenderDevice& m_device;
    std::vector<Radiance2DJob> m_radiance; ///< this frame's (EndFrame hands them over)
    std::unordered_map<std::uint32_t, std::size_t> m_textureBytes;
    TextureId m_white{};
    /// The debug font baked once into a 1-pixel-per-unit atlas (nearest filtering keeps the pixel look): one quad per
    /// character instead of ~4 stroke quads, which made text the bulk of a HUD's instances.
    TextureId m_debugFont{};
    struct DebugGlyph { float advance = 0; bool ink = false; };
    std::array<DebugGlyph, 96> m_debugGlyphs{}; ///< ASCII 32..127
    void BakeDebugFont();
    // Pipeline introspection: draws (instances + meshes) per system, this frame and the last finished one.
    void CountSource();
    std::vector<std::pair<std::string, std::uint32_t>> m_sources, m_lastSources;
    const char* m_lastSourceLabel = nullptr;
    std::size_t m_lastSource = 0;

public:
    /// The last frame's draws by the system that made them ("Turbo.DrawTrack", 812), in first-seen order.
    const std::vector<std::pair<std::string, std::uint32_t>>& DrawsBySystem() const noexcept { return m_lastSources; }
    /// Attributes the following draws to `name` instead of the running system (empty = back to the system), for
    /// engine-internal drawing such as the profiler overlay.
    void SetDrawSource(std::string_view name) { m_sourceOverride = name; m_lastSourceLabel = nullptr; }

private:
    std::string_view m_sourceOverride;


private:
    Camera2D m_camera{};
    std::vector<Viewport> m_viewports;     ///< split screen (SetViewports)
    int m_currentViewport = -1;
    int m_viewportClipFor = -2, m_viewportClipStack = -1; ///< (cache: the m_clips entry made for this viewport + clip)
    std::uint16_t m_viewportClip = 0;
    std::uint16_t ClipFor(DrawSpace space);   ///< the clip of a new draw: the clip stack's, cut to the viewport
    CanvasScaler m_canvas{};
    /// Output pixels per unit of `space` along y and where y = 0 falls (0 when unknown: a rotated camera, split views).
    float PixelsPerUnit(DrawSpace space, float& originPx) const;
    /// Font pixels -> output units for text `height` tall: small text has its x-height snapped to whole pixels.
    float TextScale(const Font& font, float height, DrawSpace space) const;
    ReferenceResolution m_reference{1920, 1080};
    mutable std::vector<FontPlacedGlyph> m_placed; // scratch for Font::Layout (DrawText / MeasureText)
    Vec2 m_viewport{1280, 720};
    Color m_clear = Color::FromHex(0x1E1E1EFF);
    float m_time = 0.0f;
    // Recording buffers (reused every frame: no allocation in steady state).
    std::vector<Instance2D> m_instances;
    std::vector<Item> m_items;
    std::vector<MeshRange> m_meshes;
    std::vector<Vertex2D> m_meshVertices;
    std::vector<std::uint32_t> m_meshIndices;
    RenderStats m_stats{};          ///< of the last finished frame
    std::uint32_t m_spritesThisFrame = 0;
    std::vector<float> m_textScratch;  ///< stb_easy_font output (16-byte vertices)
    std::string m_textCopy;
};

} // namespace macro
