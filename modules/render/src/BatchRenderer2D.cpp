#include "macro/render/BatchRenderer2D.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/render/Font.hpp"
#include <algorithm>
#include <cmath>
#include <string>

extern "C" int macro_easy_font_print(float x, float y, char* text, unsigned char color[4], void* vertex_buffer, int vbuf_size);
extern "C" int macro_easy_font_width(char* text);

namespace macro {
namespace {

constexpr float kIsotropic = 8.0f; // Instance2D::shape flag: build the quad in isotropic canvas space

// Canvas units are anisotropic (x = fraction of reference width, y = fraction of reference height).
Vec2 IsoScale(DrawSpace space, ReferenceResolution ref) {
    return space == DrawSpace::Canvas ? Vec2{ref.height / ref.width, 1.0f} : Vec2{1.0f, 1.0f};
}

} // namespace

BatchRenderer2D::BatchRenderer2D(IRenderDevice& device) : m_device(device) {
    const std::uint32_t white = 0xFFFFFFFFu;
    m_white = m_device.CreateTexture(TextureDesc{1, 1}, &white);
    m_canvas.Update(m_reference, m_viewport);
}

BatchRenderer2D::~BatchRenderer2D() {
    m_device.DestroyTexture(m_white);
    if (m_debugFont.IsValid()) { m_device.DestroyTexture(m_debugFont); }
}

namespace {
constexpr int kDebugCellW = 8, kDebugCellH = 10, kDebugCols = 16, kDebugRows = 6; // glyphs span x 0..7, y 0..9
constexpr int kDebugAtlasW = kDebugCellW * kDebugCols, kDebugAtlasH = 64;
} // namespace

void BatchRenderer2D::BakeDebugFont() {
    struct EasyVertex { float x, y, z; unsigned char rgba[4]; };
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kDebugAtlasW * kDebugAtlasH), 0x00FFFFFFu);
    std::vector<EasyVertex> quads(4 * 64);
    unsigned char col[4] = {255, 255, 255, 255};
    for (int c = 32; c < 128; ++c) {
        char text[2] = {static_cast<char>(c), 0};
        DebugGlyph& g = m_debugGlyphs[static_cast<std::size_t>(c - 32)];
        g.advance = static_cast<float>(macro_easy_font_width(text));
        const int n = macro_easy_font_print(0, 0, text, col, quads.data(), static_cast<int>(quads.size() * sizeof(EasyVertex)));
        const int cx = ((c - 32) % kDebugCols) * kDebugCellW, cy = ((c - 32) / kDebugCols) * kDebugCellH;
        for (int q = 0; q < n; ++q) {
            const EasyVertex& a = quads[static_cast<std::size_t>(q * 4)];
            const EasyVertex& b = quads[static_cast<std::size_t>(q * 4 + 2)];
            for (int y = static_cast<int>(std::min(a.y, b.y)); y < static_cast<int>(std::max(a.y, b.y)); ++y) {
                for (int x = static_cast<int>(std::min(a.x, b.x)); x < static_cast<int>(std::max(a.x, b.x)); ++x) {
                    if (x < 0 || x >= kDebugCellW || y < 0 || y >= kDebugCellH) { continue; }
                    pixels[static_cast<std::size_t>((cy + y) * kDebugAtlasW + cx + x)] = 0xFFFFFFFFu;
                    g.ink = true;
                }
            }
        }
    }
    m_debugFont = m_device.CreateTexture(TextureDesc{kDebugAtlasW, kDebugAtlasH}, pixels.data()); // nearest filtering
}

void BatchRenderer2D::SetReferenceResolution(ReferenceResolution ref) {
    m_reference = ref;
    m_canvas.Update(m_reference, m_viewport);
}

void BatchRenderer2D::BeginFrame(Vec2 framebufferPixels, float timeSeconds) {
    if (framebufferPixels.x > 0 && framebufferPixels.y > 0) { m_viewport = framebufferPixels; }
    m_canvas.Update(m_reference, m_viewport);
    m_time = static_cast<float>(std::fmod(double(timeSeconds), 3600.0)); // looped hourly: a float of many hours' seconds loses the steps animations need
    m_instances.clear();
    m_items.clear();
    m_meshes.clear();
    m_meshVertices.clear();
    m_meshIndices.clear();
    m_spritesThisFrame = 0; // m_stats keeps describing the last finished frame until EndFrame
}

std::uint64_t BatchRenderer2D::Key(DrawSpace space, std::int16_t layer, ShaderId shader, TextureId texture) {
    const std::uint64_t s = space == DrawSpace::World ? 0u : 1u; // world first, UI canvas on top
    const std::uint64_t l = static_cast<std::uint64_t>(static_cast<std::int32_t>(layer) + 32768) & 0xFFFFu;
    return (s << 63) | (l << 47) | ((static_cast<std::uint64_t>(shader.value) & 0x7FFFu) << 32) | texture.value;
}

void BatchRenderer2D::PushInstance(const Instance2D& instance, DrawSpace space, std::int16_t layer, TextureId texture,
                                   ShaderId shader, TextureId texture1, TextureId texture2) {
    const TextureId tex = texture.IsValid() ? texture : m_white;
    m_items.push_back(Item{Key(space, layer, shader, tex), static_cast<std::uint32_t>(m_items.size()),
                           static_cast<std::uint32_t>(m_instances.size()), false, m_blend, shader, tex, texture1, space,
                           ClipFor(space)});
    m_items.back().viewport = space == DrawSpace::World ? std::int8_t(m_currentViewport) : std::int8_t(-1);
    m_items.back().texture2 = texture2;
    m_instances.push_back(instance);
    CountSource();
}

void BatchRenderer2D::CountSource() {
    // Which system asked for this draw (pipeline introspection, shown in the profiler). The label's storage is stable
    // while its system runs, so a pointer compare finds the common case of many draws in a row from one system.
    const std::string_view label = m_sourceOverride.empty() ? CurrentSystemLabel() : m_sourceOverride;
    if (label.data() != m_lastSourceLabel || m_lastSource >= m_sources.size()) { // (first draw outside any system: both null)
        m_lastSourceLabel = label.data();
        const std::string_view name = label.empty() ? std::string_view("(outside systems)") : label.substr(label.rfind(": ") == std::string_view::npos ? 0 : label.rfind(": ") + 2);
        m_lastSource = m_sources.size();
        for (std::size_t i = 0; i < m_sources.size(); ++i) {
            if (m_sources[i].first == name) { m_lastSource = i; break; }
        }
        if (m_lastSource == m_sources.size()) { m_sources.emplace_back(std::string(name), 0u); }
    }
    ++m_sources[m_lastSource].second;
}

void BatchRenderer2D::DrawSprite(const SpriteDraw& s) {
    // The quad's centre in sprite-local space is (size/2 - pivot*size); the GPU rotates the rest.
    const Vec2 origin = s.size * s.pivot;
    Instance2D in;
    in.center = s.transform.TransformPoint(s.size * 0.5f - origin);
    in.halfSize = s.size * s.transform.scale * 0.5f;
    in.rotation = s.transform.rotation;
    in.color = s.tint.ToRGBA8();
    in.uv[0] = s.uv.min.x; in.uv[1] = s.uv.min.y; in.uv[2] = s.uv.max.x; in.uv[3] = s.uv.max.y;
    PushInstance(in, s.space, s.layer, s.texture);
    ++m_spritesThisFrame;
}

void BatchRenderer2D::DrawRect(Vec2 center, Vec2 size, float rotation, Color color, std::int16_t layer, DrawSpace space) {
    Instance2D in;
    in.center = center;
    in.halfSize = size * 0.5f;
    in.rotation = rotation;
    in.color = color.ToRGBA8();
    PushInstance(in, space, layer, m_white);
}

void BatchRenderer2D::DrawRoundedRect(Vec2 center, Vec2 size, float radius, Color color, float border, std::int16_t layer, DrawSpace space) {
    // Built in isotropic units (canvas x measured in fractions of the height) so the corner arcs are round.
    const Vec2 iso = IsoScale(space, m_reference);
    Instance2D in;
    in.center = center;
    in.halfSize = {size.x * 0.5f / iso.x, size.y * 0.5f};
    in.shape = static_cast<float>(Shape::RoundedRect) + kIsotropic;
    in.params[0] = std::max(border, 0.0f);
    in.params[1] = std::clamp(radius, 0.0f, std::min(in.halfSize.x, in.halfSize.y));
    in.color = color.ToRGBA8();
    PushInstance(in, space, layer, m_white);
}

void BatchRenderer2D::DrawCircle(Vec2 center, float radius, Color color, std::int16_t layer, int /*segments: exact on the GPU*/, DrawSpace space) {
    Instance2D in;
    in.center = center;
    in.halfSize = {radius, radius};
    in.shape = static_cast<float>(Shape::Circle) + kIsotropic;
    in.color = color.ToRGBA8();
    PushInstance(in, space, layer, m_white);
}

void BatchRenderer2D::DrawRing(Vec2 center, float radius, float width, Color color, std::int16_t layer, DrawSpace space) {
    Instance2D in;
    in.center = center;
    in.halfSize = {radius, radius};
    in.shape = static_cast<float>(Shape::Circle) + kIsotropic;
    in.params[0] = std::max(width, 0.0f);
    in.color = color.ToRGBA8();
    PushInstance(in, space, layer, m_white);
}

void BatchRenderer2D::DrawLine(Vec2 a, Vec2 b, float thickness, Color color, std::int16_t layer, DrawSpace space) {
    // Direction and length are measured in isotropic space; the vertex shader squashes x back.
    const Vec2 iso = IsoScale(space, m_reference);
    const Vec2 d{(b.x - a.x) / iso.x, b.y - a.y};
    const float r = thickness * 0.5f;
    Instance2D in;
    in.center = (a + b) * 0.5f;
    in.halfSize = {d.Length() * 0.5f + r, r};
    in.rotation = std::atan2(d.y, d.x);
    in.shape = static_cast<float>(Shape::Capsule) + kIsotropic;
    in.color = color.ToRGBA8();
    PushInstance(in, space, layer, m_white);
}

void BatchRenderer2D::DrawMaterial(const MaterialDraw& m) {
    Instance2D in;
    in.center = m.center;
    in.halfSize = m.size * 0.5f;
    in.rotation = m.rotation;
    in.color = m.color.ToRGBA8();
    for (int i = 0; i < 4; ++i) { in.params[i] = m.params[i]; }
    in.uv[0] = m.uv.min.x, in.uv[1] = m.uv.min.y, in.uv[2] = m.uv.max.x, in.uv[3] = m.uv.max.y;
    PushInstance(in, m.space, m.layer, m.texture0.IsValid() ? m.texture0 : m_white, m.material, m.texture1.IsValid() ? m.texture1 : m_white, m.texture2.IsValid() ? m.texture2 : m_white);
}

void BatchRenderer2D::DrawPolygon(std::span<const Vec2> points, Color color, std::int16_t layer, DrawSpace space) {
    if (points.size() < 3) { return; }
    const auto base = static_cast<std::uint32_t>(m_meshVertices.size());
    const std::uint32_t c = color.ToRGBA8();
    for (const Vec2& p : points) { m_meshVertices.push_back({p, {0.5f, 0.5f}, c}); }
    const auto first = static_cast<std::uint32_t>(m_meshIndices.size());
    for (std::uint32_t i = 1; i + 1 < points.size(); ++i) { m_meshIndices.insert(m_meshIndices.end(), {base, base + i, base + i + 1}); }
    m_items.push_back(Item{Key(space, layer, {}, m_white), static_cast<std::uint32_t>(m_items.size()), static_cast<std::uint32_t>(m_meshes.size()),
                           true, m_blend, {}, m_white, {}, space, ClipFor(space)});
    m_items.back().viewport = space == DrawSpace::World ? std::int8_t(m_currentViewport) : std::int8_t(-1);
    m_meshes.push_back({first, static_cast<std::uint32_t>(m_meshIndices.size()) - first});
}

void BatchRenderer2D::DrawMesh(std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices, TextureId texture,
                               std::int16_t layer, DrawSpace space) {
    // Caller-supplied indices must stay inside the caller's vertices (they are rebased into the shared
    // buffer, where a bad index would draw someone else's geometry or read past the buffer).
    if (indices.size() % 3 != 0) { return; }
    for (const std::uint32_t i : indices) {
        if (i >= vertices.size()) { return; }
    }
    const auto base = static_cast<std::uint32_t>(m_meshVertices.size());
    m_meshVertices.insert(m_meshVertices.end(), vertices.begin(), vertices.end());
    const auto first = static_cast<std::uint32_t>(m_meshIndices.size());
    for (const std::uint32_t i : indices) { m_meshIndices.push_back(base + i); }
    const TextureId tex = texture.IsValid() ? texture : m_white;
    m_items.push_back(Item{Key(space, layer, {}, tex), static_cast<std::uint32_t>(m_items.size()), static_cast<std::uint32_t>(m_meshes.size()),
                           true, m_blend, {}, tex, {}, space, ClipFor(space)});
    m_items.back().viewport = space == DrawSpace::World ? std::int8_t(m_currentViewport) : std::int8_t(-1);
    m_meshes.push_back({first, static_cast<std::uint32_t>(indices.size())});
    CountSource();
}


float BatchRenderer2D::PixelsPerUnit(DrawSpace space, float& originPx) const {
    if (space == DrawSpace::Canvas) {
        originPx = m_canvas.ToPixels({0, 0}).y;
        return m_canvas.ToPixels({0, 1}).y - originPx;
    }
    if (m_camera.rotation != 0.0f || !m_viewports.empty() || m_viewport.y <= 0) { return 0.0f; }
    const float ppu = m_viewport.y / m_camera.VisibleExtent(m_viewport).y;
    originPx = m_viewport.y * 0.5f - m_camera.center.y * ppu;
    return ppu;
}

float BatchRenderer2D::TextScale(const Font& font, float height, DrawSpace space) const {
    float scale = height / std::max(font.ascent + font.descent, 1.0f); // baked pixels -> output units
    float origin = 0;
    const float ppu = PixelsPerUnit(space, origin);
    if (ppu > 0 && font.xHeight > 0 && height * ppu < 28.0f) { // small text: a whole number of pixels for the x-height (crisper stems and tops)
        const float xh = font.xHeight * scale * ppu;
        scale *= std::max(1.0f, std::round(xh)) / std::max(xh, 1e-3f);
    }
    return scale;
}

void BatchRenderer2D::DrawText(const Font& font, std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) {
    if (font.isFallback || !font.texture.IsValid()) { DrawText(text, position, height, color, layer, space); return; }
    const Vec2 iso = IsoScale(space, m_reference);
    const float scale = TextScale(font, height, space);
    float baseline = position.y - font.ascent * scale;
    float origin = 0;
    if (const float ppu = PixelsPerUnit(space, origin); ppu > 0) { baseline = (std::round(origin + baseline * ppu) - origin) / ppu; } // on a pixel row (x stays fractional: even spacing)
    const std::uint32_t c = color.ToRGBA8();
    font.Layout(text, m_placed); // shaped: ligatures, kerning, marks (baked pixels along the line)
    for (const FontPlacedGlyph& p : m_placed) {
        const Font::Glyph* g = p.glyph;
        if (!(g->x1 > g->x0 && g->y1 > g->y0)) { continue; }
        // Glyph boxes are y-down from the baseline; output space is y-up.
        const Vec2 a{position.x + (p.x + g->x0) * scale * iso.x, baseline - (p.y + g->y0) * scale};
        const Vec2 b{position.x + (p.x + g->x1) * scale * iso.x, baseline - (p.y + g->y1) * scale};
        Instance2D in;
        in.center = (a + b) * 0.5f;
        in.halfSize = {std::abs(b.x - a.x) * 0.5f, std::abs(b.y - a.y) * 0.5f};
        in.color = c;
        in.uv[0] = g->u0; in.uv[1] = g->v0; in.uv[2] = g->u1; in.uv[3] = g->v1;
        if (g->color) { // a colour picture (emoji): its own colours, the text's alpha
            in.color = Color{1, 1, 1, color.a}.ToRGBA8();
        } else if (font.sdf) {
            in.shape = static_cast<float>(Shape::SdfGlyph);
            // distance per atlas uv: the shader turns it into distance per screen pixel from the uv's screen
            // derivative, so small text keeps thin stems (fwidth of the distance itself cancels out when a stem sits
            // between two pixel centres, and the stem vanished)
            in.params[0] = 0.5f / std::max(font.sdfSpread, 1.0f) * float(font.atlasWidth);
        }
        PushInstance(in, space, layer, font.texture);
    }
    if (font.source) { font.source->Flush(); } // glyphs baked for this text (first use of a character) reach the GPU
}

float BatchRenderer2D::MeasureText(const Font& font, std::string_view text, float height, DrawSpace space) const {
    if (font.isFallback || !font.texture.IsValid()) { return MeasureText(text, height, space); }
    const float pen = font.Layout(text, m_placed);
    return pen * TextScale(font, height, space) * IsoScale(space, m_reference).x;
}

float BatchRenderer2D::MeasureText(std::string_view text, float height, DrawSpace space) const {
    std::string copy(text); // stb wants a mutable, zero-terminated string
    // stb_easy_font_width counts the advance after the last glyph too; that one pixel column is trimmed.
    const float units = std::max(0.0f, static_cast<float>(macro_easy_font_width(copy.data())) - 1.0f);
    return units * (height / 7.0f) * IsoScale(space, m_reference).x;
}

void BatchRenderer2D::DrawText(std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) {
    // stb_easy_font glyphs are ~7 units tall in a y-down space; each character is one quad from the baked atlas
    // (BakeDebugFont), placed exactly where stb_easy_font_print would put its strokes.
    if (!m_debugFont.IsValid()) { BakeDebugFont(); }
    const Vec2 iso = IsoScale(space, m_reference);
    const float scale = height / 7.0f;
    const std::uint32_t c = color.ToRGBA8();
    float penX = 0.0f, penY = 0.0f;
    for (const char ch : text) {
        if (ch == '\n') { penX = 0.0f; penY += 12.0f; continue; } // stb_easy_font's line step
        const int code = static_cast<unsigned char>(ch);
        if (code < 32 || code >= 128) { continue; }
        const DebugGlyph& g = m_debugGlyphs[static_cast<std::size_t>(code - 32)];
        if (g.ink) {
            const Vec2 a = position + Vec2{penX * scale * iso.x, -penY * scale};
            const Vec2 b = position + Vec2{(penX + kDebugCellW) * scale * iso.x, -(penY + kDebugCellH) * scale};
            Instance2D in;
            in.center = (a + b) * 0.5f;
            in.halfSize = {std::abs(b.x - a.x) * 0.5f, std::abs(b.y - a.y) * 0.5f};
            in.color = c;
            const int cx = ((code - 32) % kDebugCols) * kDebugCellW, cy = ((code - 32) / kDebugCols) * kDebugCellH;
            in.uv[0] = static_cast<float>(cx) / kDebugAtlasW;
            in.uv[1] = static_cast<float>(cy) / kDebugAtlasH;
            in.uv[2] = static_cast<float>(cx + kDebugCellW) / kDebugAtlasW;
            in.uv[3] = static_cast<float>(cy + kDebugCellH) / kDebugAtlasH;
            PushInstance(in, space, layer, m_debugFont);
        }
        penX += g.advance;
    }
}

void BatchRenderer2D::EndFrame(RenderFrame& out) {
    out.Reset();
    out.radiance2D.swap(m_radiance), m_radiance.clear();
    out.framebufferSize = m_viewport;
    out.clear[0] = m_clear.r; out.clear[1] = m_clear.g; out.clear[2] = m_clear.b; out.clear[3] = m_clear.a;
    out.views[0] = m_camera.ViewProjection(m_viewport);
    out.views[1] = Mat3::Ortho(m_canvas.VisibleCanvas());
    out.aspect[0] = {1.0f, 1.0f};
    out.aspect[1] = IsoScale(DrawSpace::Canvas, m_reference);
    for (std::size_t v = 0; v < m_viewports.size(); ++v) { // each camera into its area of the window (NDC sub-rectangle)
        const Viewport& vp = m_viewports[v];
        const Vec2 pixels{std::max((vp.area.max.x - vp.area.min.x) * m_viewport.x, 1.0f), std::max((vp.area.max.y - vp.area.min.y) * m_viewport.y, 1.0f)};
        const Vec2 a = vp.area.min * 2.0f - Vec2{1, 1}, b = vp.area.max * 2.0f - Vec2{1, 1}; // the area in NDC
        const Vec2 scale = (b - a) * 0.5f, centre = (a + b) * 0.5f;
        // x -> x * scale + centre as an Ortho: Ortho(R) maps R to [-1, 1], so R = [(-1 - c) / s, (1 - c) / s]
        const Mat3 place = Mat3::Ortho(Rect{{(-1.0f - centre.x) / scale.x, (-1.0f - centre.y) / scale.y}, {(1.0f - centre.x) / scale.x, (1.0f - centre.y) / scale.y}});
        out.views[2 + v] = place * vp.camera.ViewProjection(pixels);
        out.aspect[2 + v] = {1.0f, 1.0f};
    }
    out.time = m_time;

    std::sort(m_items.begin(), m_items.end(), [](const Item& a, const Item& b) {
        return a.key != b.key ? a.key < b.key : a.viewport != b.viewport ? a.viewport < b.viewport : a.clip != b.clip ? a.clip < b.clip : a.sequence < b.sequence;
    });

    // Lay instances out in draw order and merge runs with identical GPU state into one command.
    out.instances.reserve(m_instances.size());
    out.meshVertices.swap(m_meshVertices); // mesh data is already final; take it without copying
    out.meshIndices.swap(m_meshIndices);
    for (const Item& item : m_items) {
        const std::uint8_t view = item.space == DrawSpace::World ? (item.viewport >= 0 ? std::uint8_t(2 + item.viewport) : 0) : 1;
        if (item.mesh) {
            const MeshRange& range = m_meshes[item.index];
            out.commands.push_back(DrawCommand{DrawCommand::Kind::Mesh, item.blend, view, {}, item.texture0, {}, range.firstIndex, range.count, m_clips[item.clip]});
            continue;
        }
        const auto index = static_cast<std::uint32_t>(out.instances.size());
        out.instances.push_back(m_instances[item.index]);
        if (!out.commands.empty()) {
            DrawCommand& last = out.commands.back();
            if (last.kind == DrawCommand::Kind::Instances && last.view == view && last.blend == item.blend &&
                last.shader.value == item.shader.value && last.texture0 == item.texture0 && last.texture1 == item.texture1 && last.texture2 == item.texture2 &&
                last.first + last.count == index && last.scissor == m_clips[item.clip]) {
                ++last.count;
                continue;
            }
        }
        out.commands.push_back(DrawCommand{DrawCommand::Kind::Instances, item.blend, view, item.shader, item.texture0, item.texture1, index, 1, m_clips[item.clip], item.texture2});
    }
    m_stats.sprites = m_spritesThisFrame;
    m_stats.drawCalls = static_cast<std::uint32_t>(out.commands.size());
    m_stats.instances = static_cast<std::uint32_t>(out.instances.size());
    m_stats.vertices = static_cast<std::uint32_t>(out.meshVertices.size());
    m_lastSources.clear();
    for (auto& [name, count] : m_sources) {
        if (count) { m_lastSources.emplace_back(name, count); }
        count = 0;
    }
    m_lastSourceLabel = nullptr;
    m_meshVertices.clear(); // (now holds the previous frame's recycled storage)
    m_meshIndices.clear();
    m_clips.resize(1);
    m_clipStack.clear();
    m_viewportClipFor = -2;
}

void BatchRenderer2D::SetViewports(std::span<const Viewport> viewports) {
    m_viewports.assign(viewports.begin(), viewports.begin() + std::min<std::size_t>(viewports.size(), kMaxViewports2D));
    m_currentViewport = -1, m_viewportClipFor = -2;
}

std::uint16_t BatchRenderer2D::ClipFor(DrawSpace space) {
    const std::uint16_t stack = m_clipStack.empty() ? std::uint16_t(0) : m_clipStack.back();
    if (space != DrawSpace::World || m_currentViewport < 0) { return stack; }
    if (m_viewportClipFor == m_currentViewport && m_viewportClipStack == int(stack)) { return m_viewportClip; }
    const Rect area = m_viewports[std::size_t(m_currentViewport)].area;
    std::array<int, 4> px{int(std::floor(area.min.x * m_viewport.x)), int(std::floor(area.min.y * m_viewport.y)), int(std::ceil(area.max.x * m_viewport.x)),
                          int(std::ceil(area.max.y * m_viewport.y))};
    if (stack) {
        const auto& o = m_clips[stack];
        px = {std::max(px[0], o[0]), std::max(px[1], o[1]), std::min(px[2], o[2]), std::min(px[3], o[3])};
        if (px[2] <= px[0] || px[3] <= px[1]) { px = {-2, -2, -1, -1}; }
    }
    m_clips.push_back(px);
    m_viewportClipFor = m_currentViewport, m_viewportClipStack = int(stack);
    m_viewportClip = static_cast<std::uint16_t>(std::min<std::size_t>(m_clips.size() - 1, 0xFFFF));
    return m_viewportClip;
}

int BatchRenderer2D::ViewportAt(Vec2 pixel) const {
    for (int v = int(m_viewports.size()) - 1; v >= 0; --v) {
        const Rect a = m_viewports[std::size_t(v)].area;
        const Vec2 f{pixel.x / std::max(m_viewport.x, 1.0f), pixel.y / std::max(m_viewport.y, 1.0f)};
        if (f.x >= a.min.x && f.x < a.max.x && f.y >= a.min.y && f.y < a.max.y) { return v; }
    }
    return -1;
}

Vec2 BatchRenderer2D::ViewportToWorld(int viewport, Vec2 pixel) const {
    if (viewport < 0 || viewport >= int(m_viewports.size())) { return m_camera.ScreenToWorld(pixel, m_viewport); }
    const Viewport& vp = m_viewports[std::size_t(viewport)];
    const Vec2 origin{vp.area.min.x * m_viewport.x, vp.area.min.y * m_viewport.y};
    const Vec2 size{std::max((vp.area.max.x - vp.area.min.x) * m_viewport.x, 1.0f), std::max((vp.area.max.y - vp.area.min.y) * m_viewport.y, 1.0f)};
    return vp.camera.ScreenToWorld(pixel - origin, size);
}

void BatchRenderer2D::PushClip(Rect rect, DrawSpace space) {
    // To framebuffer pixels (origin bottom-left) now: the camera and canvas of this frame are known.
    Vec2 a, b;
    if (space == DrawSpace::Canvas) {
        a = m_canvas.ToPixels(rect.min), b = m_canvas.ToPixels(rect.max);
    } else {
        const Mat3 vp = m_camera.ViewProjection(m_viewport);
        const Vec2 na = vp.TransformPoint(rect.min), nb = vp.TransformPoint(rect.max);
        a = {(na.x * 0.5f + 0.5f) * m_viewport.x, (na.y * 0.5f + 0.5f) * m_viewport.y};
        b = {(nb.x * 0.5f + 0.5f) * m_viewport.x, (nb.y * 0.5f + 0.5f) * m_viewport.y};
    }
    std::array<int, 4> px{int(std::floor(std::min(a.x, b.x))), int(std::floor(std::min(a.y, b.y))), int(std::ceil(std::max(a.x, b.x))),
                          int(std::ceil(std::max(a.y, b.y)))};
    if (!m_clipStack.empty()) { // nested: intersect with the enclosing clip
        const auto& o = m_clips[m_clipStack.back()];
        px = {std::max(px[0], o[0]), std::max(px[1], o[1]), std::min(px[2], o[2]), std::min(px[3], o[3])};
    }
    if (px[2] <= px[0] || px[3] <= px[1]) { px = {-2, -2, -1, -1}; } // nothing visible: a 1-pixel rectangle off screen
    m_clips.push_back(px);
    m_clipStack.push_back(static_cast<std::uint16_t>(std::min<std::size_t>(m_clips.size() - 1, 0xFFFF)));
}

void BatchRenderer2D::PopClip() {
    if (!m_clipStack.empty()) { m_clipStack.pop_back(); }
}

} // namespace macro
