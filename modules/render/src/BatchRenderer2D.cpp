#include "macro/render/BatchRenderer2D.hpp"
#include <algorithm>
#include <cmath>

extern "C" int macro_easy_font_print(float x, float y, char* text, unsigned char color[4], void* vertex_buffer, int vbuf_size);

namespace macro {
namespace {

constexpr const char* kVertexShader = R"(
layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
uniform mat3 uViewProjection;
out vec2 vUv;
out vec4 vColor;
void main() {
    vUv = aUv;
    vColor = aColor;
    vec3 p = uViewProjection * vec3(aPosition, 1.0);
    gl_Position = vec4(p.xy, 0.0, 1.0);
}
)";

constexpr const char* kFragmentShader = R"(
in vec2 vUv;
in vec4 vColor;
uniform sampler2D uTexture;
out vec4 FragColor;
void main() {
    FragColor = texture(uTexture, vUv) * vColor;
}
)";

} // namespace

BatchRenderer2D::BatchRenderer2D(IRenderDevice& device) : m_device(device) {
    m_shader = m_device.CreateShader(ShaderDesc{kVertexShader, kFragmentShader});
    const std::uint32_t white = 0xFFFFFFFFu;
    m_white = m_device.CreateTexture(TextureDesc{1, 1}, &white);
    m_canvas.Update(m_reference, m_viewport);
}

BatchRenderer2D::~BatchRenderer2D() {
    m_device.DestroyTexture(m_white);
    m_device.DestroyShader(m_shader);
}

void BatchRenderer2D::SetReferenceResolution(ReferenceResolution ref) {
    m_reference = ref;
    m_canvas.Update(m_reference, m_viewport);
}

void BatchRenderer2D::BeginFrame(Vec2 framebufferPixels) {
    if (framebufferPixels.x > 0 && framebufferPixels.y > 0) { m_viewport = framebufferPixels; }
    m_canvas.Update(m_reference, m_viewport);
    m_vertices.clear();
    m_indices.clear();
    m_commands.clear();
    m_stats = {};
}

void BatchRenderer2D::Push(DrawSpace space, std::int16_t layer, TextureId texture, std::span<const Vertex2D> v,
                           std::span<const std::uint32_t> i) {
    Command cmd{space, layer, texture.IsValid() ? texture : m_white,
                static_cast<std::uint32_t>(m_vertices.size()), static_cast<std::uint32_t>(v.size()),
                static_cast<std::uint32_t>(m_indices.size()), static_cast<std::uint32_t>(i.size()),
                static_cast<std::uint32_t>(m_commands.size())};
    m_vertices.insert(m_vertices.end(), v.begin(), v.end());
    m_indices.insert(m_indices.end(), i.begin(), i.end());
    m_commands.push_back(cmd);
}

void BatchRenderer2D::PushQuad(DrawSpace space, std::int16_t layer, TextureId texture, const Vec2 corners[4], const Rect& uv, Color color) {
    const std::uint32_t c = color.ToRGBA8();
    const Vertex2D v[4] = {
        {corners[0], {uv.min.x, uv.max.y}, c}, // bottom-left  (image rows are stored top-down)
        {corners[1], {uv.max.x, uv.max.y}, c}, // bottom-right
        {corners[2], {uv.max.x, uv.min.y}, c}, // top-right
        {corners[3], {uv.min.x, uv.min.y}, c}, // top-left
    };
    static constexpr std::uint32_t kIdx[6] = {0, 1, 2, 0, 2, 3};
    Push(space, layer, texture, v, kIdx);
}

void BatchRenderer2D::DrawSprite(const SpriteDraw& s) {
    const Vec2 origin = s.size * s.pivot;
    const Vec2 local[4] = {Vec2{0, 0} - origin, Vec2{s.size.x, 0} - origin, s.size - origin, Vec2{0, s.size.y} - origin};
    Vec2 corners[4];
    for (int i = 0; i < 4; ++i) { corners[i] = s.transform.TransformPoint(local[i]); }
    PushQuad(s.space, s.layer, s.texture, corners, s.uv, s.tint);
    ++m_stats.sprites;
}

void BatchRenderer2D::DrawRect(Vec2 center, Vec2 size, float rotation, Color color, std::int16_t layer, DrawSpace space) {
    SpriteDraw s;
    s.transform.position = center;
    s.transform.rotation = rotation;
    s.size = size;
    s.tint = color;
    s.layer = layer;
    s.space = space;
    DrawSprite(s);
}

// Canvas units are anisotropic (x = fraction of reference width, y = fraction of reference height).
// Round shapes are built in an isotropic space and squashed back.
static Vec2 IsoScale(DrawSpace space, ReferenceResolution ref) {
    return space == DrawSpace::Canvas ? Vec2{ref.height / ref.width, 1.0f} : Vec2{1.0f, 1.0f};
}

void BatchRenderer2D::DrawCircle(Vec2 center, float radius, Color color, std::int16_t layer, int segments, DrawSpace space) {
    segments = std::clamp(segments, 3, 128);
    const Vec2 iso = IsoScale(space, m_reference);
    std::vector<Vertex2D> v;
    std::vector<std::uint32_t> idx;
    const std::uint32_t c = color.ToRGBA8();
    v.push_back({center, {0.5f, 0.5f}, c});
    for (int i = 0; i <= segments; ++i) {
        const Vec2 d = Vec2::FromAngle(kTau * static_cast<float>(i) / static_cast<float>(segments)) * radius;
        v.push_back({center + d * iso, {0.5f, 0.5f}, c});
        if (i > 0) {
            idx.push_back(0);
            idx.push_back(static_cast<std::uint32_t>(i));
            idx.push_back(static_cast<std::uint32_t>(i + 1));
        }
    }
    Push(space, layer, m_white, v, idx);
}

void BatchRenderer2D::DrawLine(Vec2 a, Vec2 b, float thickness, Color color, std::int16_t layer, DrawSpace space) {
    const Vec2 iso = IsoScale(space, m_reference);
    const Vec2 ia{a.x / iso.x, a.y}, ib{b.x / iso.x, b.y};
    const Vec2 n = (ib - ia).Normalized().Perp() * (thickness * 0.5f);
    const Vec2 corners[4] = {(ia - n) * iso, (ib - n) * iso, (ib + n) * iso, (ia + n) * iso};
    PushQuad(space, layer, m_white, corners, Rect{{0, 0}, {1, 1}}, color);
}

void BatchRenderer2D::DrawPolygon(std::span<const Vec2> points, Color color, std::int16_t layer, DrawSpace space) {
    if (points.size() < 3) { return; }
    std::vector<Vertex2D> v;
    std::vector<std::uint32_t> idx;
    const std::uint32_t c = color.ToRGBA8();
    for (const Vec2& p : points) { v.push_back({p, {0.5f, 0.5f}, c}); }
    for (std::uint32_t i = 1; i + 1 < points.size(); ++i) { idx.insert(idx.end(), {0u, i, i + 1}); }
    Push(space, layer, m_white, v, idx);
}

void BatchRenderer2D::DrawMesh(std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices, TextureId texture,
                               std::int16_t layer, DrawSpace space) {
    Push(space, layer, texture, vertices, indices);
}

void BatchRenderer2D::DrawText(std::string_view text, Vec2 position, float height, Color color, std::int16_t layer, DrawSpace space) {
    // stb_easy_font emits quads (x, y, z, rgba) in a y-down pixel space where a glyph is ~7 units tall.
    struct EasyVertex { float x, y, z; unsigned char rgba[4]; };
    static thread_local std::vector<EasyVertex> buffer(4 * 2048);
    std::string copy(text);
    unsigned char col[4] = {255, 255, 255, 255};
    const int quads = macro_easy_font_print(0, 0, copy.data(), col, buffer.data(), static_cast<int>(buffer.size() * sizeof(EasyVertex)));
    const Vec2 iso = IsoScale(space, m_reference);
    const float scale = height / 7.0f;
    std::vector<Vertex2D> v;
    std::vector<std::uint32_t> idx;
    v.reserve(static_cast<std::size_t>(quads) * 4);
    const std::uint32_t c = color.ToRGBA8();
    for (int q = 0; q < quads; ++q) {
        const auto base = static_cast<std::uint32_t>(v.size());
        for (int k = 0; k < 4; ++k) {
            const EasyVertex& e = buffer[static_cast<std::size_t>(q * 4 + k)];
            v.push_back({position + Vec2{e.x * scale * iso.x, -e.y * scale}, {0.5f, 0.5f}, c});
        }
        idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    Push(space, layer, m_white, v, idx);
}

void BatchRenderer2D::EndFrame() {
    m_device.BeginFrame(m_viewport, m_clear);
    std::ranges::sort(m_commands, [](const Command& a, const Command& b) {
        if (a.space != b.space) { return a.space < b.space; } // world first, UI canvas on top
        if (a.layer != b.layer) { return a.layer < b.layer; }
        return a.sequence < b.sequence;
    });
    const Mat3 worldVP = m_camera.ViewProjection(m_viewport);
    const Mat3 canvasVP = Mat3::Ortho(m_canvas.VisibleCanvas());

    std::size_t i = 0;
    while (i < m_commands.size()) {
        const Command& first = m_commands[i];
        m_batchVertices.clear();
        m_batchIndices.clear();
        std::size_t j = i;
        // Merge consecutive commands that share space + texture (sorting keeps draw order intact).
        while (j < m_commands.size() && m_commands[j].space == first.space && m_commands[j].texture == first.texture) {
            const Command& c = m_commands[j];
            const auto base = static_cast<std::uint32_t>(m_batchVertices.size());
            m_batchVertices.insert(m_batchVertices.end(), m_vertices.begin() + c.firstVertex, m_vertices.begin() + c.firstVertex + c.vertexCount);
            for (std::uint32_t k = 0; k < c.indexCount; ++k) { m_batchIndices.push_back(base + m_indices[c.firstIndex + k]); }
            ++j;
        }
        m_device.DrawIndexed(m_shader, first.texture, BlendMode::Alpha, first.space == DrawSpace::World ? worldVP : canvasVP,
                             m_batchVertices, m_batchIndices);
        ++m_stats.drawCalls;
        m_stats.vertices += static_cast<std::uint32_t>(m_batchVertices.size());
        i = j;
    }
    m_device.EndFrame();
}

} // namespace macro
