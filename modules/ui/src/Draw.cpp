#include <algorithm>
#include <cmath>
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/ui/Ui.hpp"

namespace macro::ui {

namespace {

/// Canvas px (y down, origin top-left) -> the renderer's canvas space (0..1, y up).
struct ToCanvas {
    Vec2 reference;
    Vec2 Point(Vec2 p) const { return {p.x / reference.x, 1.0f - p.y / reference.y}; }
    Vec2 Size(Vec2 s) const { return {s.x / reference.x, s.y / reference.y}; }
};

void Fill(IRenderer2D& r, const ToCanvas& c, Rect box, Color color, std::int16_t layer) {
    if (color.a <= 0 || box.max.x <= box.min.x || box.max.y <= box.min.y) { return; }
    const Vec2 centre{(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f};
    r.DrawRect(c.Point(centre), c.Size(box.max - box.min), 0.0f, color, layer, DrawSpace::Canvas);
}

} // namespace

void Document::Draw(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font) const { DrawNode(r, reference, layer, font, 0, 1.0f, 0); }

void Document::DrawNode(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font, NodeId id, float parentOpacity, int depth) const {
    const ToCanvas c{reference};
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    if (st.display == Display::None) { return; }
    const float opacity = parentOpacity * st.opacity;
    // Each depth gets its own layers (box, then text): the renderer sorts by layer, so a child never ends up under
    // its parent's background.
    const auto boxLayer = std::int16_t(layer + 2 * depth), textLayer = std::int16_t(boxLayer + 1);
    auto fade = [&](Color col) { return Color{col.r, col.g, col.b, col.a * opacity}; };
    if (st.borderRadius > 0) { // round corners: distance-field rectangle (background, then the outline on top)
        const Vec2 centre{(n.box.min.x + n.box.max.x) * 0.5f, (n.box.min.y + n.box.max.y) * 0.5f};
        const float radius = std::min(st.borderRadius, std::min(n.box.max.x - n.box.min.x, n.box.max.y - n.box.min.y) * 0.5f) / reference.y;
        if (st.background.a > 0) { r.DrawRoundedRect(c.Point(centre), c.Size(n.box.max - n.box.min), radius, fade(st.background), 0.0f, boxLayer, DrawSpace::Canvas); }
        if (st.borderWidth > 0) { r.DrawRoundedRect(c.Point(centre), c.Size(n.box.max - n.box.min), radius, fade(st.borderColor), st.borderWidth / reference.y, boxLayer, DrawSpace::Canvas); }
    } else {
        Fill(r, c, n.box, fade(st.background), boxLayer);
        if (st.borderWidth > 0) {
            const float b = st.borderWidth;
            const Rect& x = n.box;
            const Color bc = fade(st.borderColor);
            Fill(r, c, {{x.min.x, x.min.y}, {x.max.x, x.min.y + b}}, bc, boxLayer);
            Fill(r, c, {{x.min.x, x.max.y - b}, {x.max.x, x.max.y}}, bc, boxLayer);
            Fill(r, c, {{x.min.x, x.min.y + b}, {x.min.x + b, x.max.y - b}}, bc, boxLayer);
            Fill(r, c, {{x.max.x - b, x.min.y + b}, {x.max.x, x.max.y - b}}, bc, boxLayer);
        }
    }
    if (n.image.IsValid()) { // the content box (inside border and padding)
        const Rect inner{{n.box.min.x + st.borderWidth + st.padding.left, n.box.min.y + st.borderWidth + st.padding.top},
                         {n.box.max.x - st.borderWidth - st.padding.right, n.box.max.y - st.borderWidth - st.padding.bottom}};
        if (inner.max.x > inner.min.x && inner.max.y > inner.min.y) {
            SpriteDraw s;
            s.texture = n.image;
            s.transform.position = c.Point({(inner.min.x + inner.max.x) * 0.5f, (inner.min.y + inner.max.y) * 0.5f});
            s.size = c.Size(inner.max - inner.min);
            s.tint = fade(Color::White());
            s.layer = textLayer, s.space = DrawSpace::Canvas;
            r.DrawSprite(s);
        }
    }
    if (n.edit) { DrawField(r, reference, font, id, textLayer, opacity); }
    if (!n.lines.empty()) {
        const float left = n.box.min.x + st.borderWidth + st.padding.left, right = n.box.max.x - st.borderWidth - st.padding.right;
        const float lineHeight = st.fontSize * 1.2f;
        float y = n.box.min.y + st.borderWidth + st.padding.top;
        const float h = st.fontSize / reference.y; // the renderer's text height is in canvas units of y
        for (const std::string& line : n.lines) {
            const float w = (font ? r.MeasureText(*font, line, h) : r.MeasureText(line, h)) * reference.x;
            const float x = st.textAlign == TextAlign::Center ? (left + right - w) * 0.5f : st.textAlign == TextAlign::End ? right - w : left;
            const Vec2 at = c.Point({x, y + (lineHeight - st.fontSize) * 0.5f});
            if (font) { r.DrawText(*font, line, at, h, fade(st.color), textLayer); }
            else { r.DrawText(line, at, h, fade(st.color), textLayer); }
            y += lineHeight;
        }
    }
    const bool clip = st.overflow != Overflow::Visible;
    if (clip) { // children only inside the padding box
        const Rect inner{{n.box.min.x + st.borderWidth, n.box.min.y + st.borderWidth}, {n.box.max.x - st.borderWidth, n.box.max.y - st.borderWidth}};
        r.PushClip({c.Point({inner.min.x, inner.max.y}), c.Point({inner.max.x, inner.min.y})}, DrawSpace::Canvas);
    }
    for (NodeId child : n.children) { DrawNode(r, reference, layer, font, child, opacity, depth + 1); }
    if (clip) { r.PopClip(); }
    if (st.overflow == Overflow::Scroll && n.scrollMax > 0) { // thin scroll bar on the right edge
        const float trackTop = n.box.min.y + st.borderWidth + 4, trackBottom = n.box.max.y - st.borderWidth - 4;
        const float track = std::max(trackBottom - trackTop, 1.0f), visible = n.box.max.y - n.box.min.y;
        const float thumb = std::max(track * visible / (visible + n.scrollMax), 24.0f);
        const float y0 = trackTop + (track - thumb) * (n.scrollY / n.scrollMax);
        const float x1 = n.box.max.x - st.borderWidth - 4;
        Fill(r, c, {{x1 - 6, y0}, {x1, y0 + thumb}}, fade(Color{1, 1, 1, 0.35f}), std::int16_t(textLayer + 2));
    }
}

void Document::DrawField(IRenderer2D& r, Vec2 reference, const Font* font, NodeId id, std::int16_t layer, float opacity) const {
    const ToCanvas c{reference};
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const TextEdit& e = *n.edit;
    const Rect inner{{n.box.min.x + st.borderWidth + st.padding.left, n.box.min.y + st.borderWidth + st.padding.top},
                     {n.box.max.x - st.borderWidth - st.padding.right, n.box.max.y - st.borderWidth - st.padding.bottom}};
    const float h = st.fontSize / reference.y, lineHeight = st.fontSize * m_measure.lineHeight;
    const auto width = [&](std::string_view s) { return (font ? r.MeasureText(*font, s, h) : r.MeasureText(s, h)) * reference.x; };
    const auto text = [&](std::string_view s, Vec2 at, Color col) {
        const Vec2 p = c.Point({at.x, at.y + (lineHeight - st.fontSize) * 0.5f});
        if (font) { r.DrawText(*font, s, p, h, col, layer); }
        else { r.DrawText(s, p, h, col, layer); }
    };
    // Clip to the content box (with room for the caret at the edges).
    r.PushClip({c.Point({inner.min.x - 2, inner.max.y}), c.Point({inner.max.x + 2, inner.min.y})}, DrawSpace::Canvas);
    const float left = inner.min.x - n.scrollX, top = inner.min.y;
    if (e.Text().empty() && !n.placeholder.empty()) {
        text(n.placeholder, {left, top}, Color{st.color.r, st.color.g, st.color.b, st.color.a * 0.45f * opacity});
    }
    // Shown text (passwords as '*'), its byte offsets, and the selection / caret in shown bytes.
    std::vector<std::pair<std::size_t, std::size_t>> map;
    std::string shown;
    for (std::size_t i = 0; i <= e.Text().size();) {
        map.push_back({i, shown.size()});
        if (i == e.Text().size()) { break; }
        const std::size_t next = e.NextChar(i);
        if (e.password) { shown += '*'; }
        else { shown.append(e.Text(), i, next - i); }
        i = next;
    }
    const auto toShown = [&](std::size_t valueByte) {
        for (const auto& [v, s] : map) {
            if (v >= valueByte) { return s; }
        }
        return shown.size();
    };
    const auto [selB, selE] = e.Selection();
    const std::size_t sb = toShown(selB), se = toShown(selE), caret = toShown(e.Caret());
    const Color selection{0.25f, 0.5f, 1.0f, 0.45f * opacity};
    std::size_t lineStart = 0;
    float y = top;
    while (true) {
        std::size_t lineEnd = shown.find('\n', lineStart);
        if (lineEnd == std::string::npos) { lineEnd = shown.size(); }
        const std::string_view line = std::string_view(shown).substr(lineStart, lineEnd - lineStart);
        // Selection highlight within this line (a newline inside the selection shows as a small block).
        const std::size_t a = std::max(sb, lineStart), b = std::min(se, lineEnd);
        if (sb != se && (a < b || (se > lineEnd && sb <= lineEnd && lineEnd < shown.size()))) {
            const float x0 = left + width(line.substr(0, a - lineStart)), x1 = left + width(line.substr(0, b - lineStart)) + (se > lineEnd ? st.fontSize * 0.3f : 0.0f);
            const Rect box{{x0, y}, {x1, y + lineHeight}};
            r.DrawRect(c.Point({(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f}), c.Size(box.max - box.min), 0.0f, selection,
                       std::int16_t(layer - 1), DrawSpace::Canvas);
        }
        if (!line.empty()) { text(line, {left, y}, Color{st.color.r, st.color.g, st.color.b, st.color.a * opacity}); }
        // Caret: solid for half a second after it moved, then blinking (1 s period), only while focused.
        if (n.focused && caret >= lineStart && caret <= lineEnd) {
            const double since = m_time - m_caretTime;
            if (since < 0.5 || std::fmod(since, 1.0) < 0.5) {
                const float x = left + width(line.substr(0, caret - lineStart));
                r.DrawRect(c.Point({x, y + lineHeight * 0.5f}), c.Size({2.0f, st.fontSize * 1.05f}), 0.0f,
                           Color{st.color.r, st.color.g, st.color.b, st.color.a * opacity}, std::int16_t(layer + 1), DrawSpace::Canvas);
            }
        }
        if (lineEnd >= shown.size()) { break; }
        lineStart = lineEnd + 1;
        y += lineHeight;
    }
    r.PopClip();
}

TextMeasure Document::MeasureWith(const IRenderer2D& r, Vec2 reference, const Font* font) {
    TextMeasure m;
    m.width = [&r, reference, font](std::string_view text, float fontSize) {
        const float h = fontSize / reference.y;
        return (font ? r.MeasureText(*font, text, h) : r.MeasureText(text, h)) * reference.x;
    };
    return m;
}

} // namespace macro::ui
