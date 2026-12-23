#include <climits>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/ui/Ui.hpp"

namespace macro::ui {

namespace {

std::size_t NextChar(std::string_view s, std::size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) { ++i; }
    return i;
}

/// Canvas px (y down, origin top-left) -> the renderer's canvas space (0..1, y up), through the current transform
/// (CSS translate / rotate / scale of an ancestor: px -> px, kept as a 2x2 matrix + translation).
struct ToCanvas {
    Vec2 reference;
    Vec2 xx{1, 0}, yy{0, 1}, offset{}; // linear part (columns) + translation, in px
    Vec2 Apply(Vec2 p) const { return {xx.x * p.x + yy.x * p.y + offset.x, xx.y * p.x + yy.y * p.y + offset.y}; }
    Vec2 Point(Vec2 p) const { const Vec2 q = Apply(p); return {q.x / reference.x, 1.0f - q.y / reference.y}; }
    Vec2 Size(Vec2 s) const { // magnitudes along the axes: exact for an axis-aligned rect under the affine
        const float mx = std::hypot(xx.x, xx.y), my = std::hypot(yy.x, yy.y);
        return {mx * s.x / reference.x, my * s.y / reference.y};
    }
    float Y(float px) const { return std::hypot(yy.x, yy.y) * px / reference.y; } ///< lengths the renderer measures in canvas y units
    float Angle() const { return std::atan2(xx.y, xx.x); } ///< the rotation the affine applies to an axis-aligned rect
    Rect Clip(Rect px) const { // the bounding rect of the mapped corners (exact while no ancestor rotates)
        const Vec2 p0 = Point(px.min), p1 = Point(px.max), p2 = Point({px.max.x, px.min.y}), p3 = Point({px.min.x, px.max.y});
        return {{std::min({p0.x, p1.x, p2.x, p3.x}), std::min({p0.y, p1.y, p2.y, p3.y})},
                {std::max({p0.x, p1.x, p2.x, p3.x}), std::max({p0.y, p1.y, p2.y, p3.y})}};
    }
};

void Fill(IRenderer2D& r, const ToCanvas& c, Rect box, Color color, std::int16_t layer) {
    if (color.a <= 0 || box.max.x <= box.min.x || box.max.y <= box.min.y) { return; }
    const Vec2 centre{(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f};
    r.DrawRect(c.Point(centre), c.Size(box.max - box.min), c.Angle(), color, layer, DrawSpace::Canvas);
}

/// Outline of a rounded rectangle (px), clockwise from the top-left corner: 4 x (kArc + 1) points, so two outlines
/// of the same box at different sizes pair up point for point (shadow rings).
constexpr int kArc = 6;
std::vector<Vec2> RoundedOutline(Rect b, std::array<float, 4> radius) {
    std::vector<Vec2> pts;
    pts.reserve(4 * (kArc + 1));
    const Vec2 centres[4] = {{b.min.x + radius[0], b.min.y + radius[0]}, {b.max.x - radius[1], b.min.y + radius[1]},
                             {b.max.x - radius[2], b.max.y - radius[2]}, {b.min.x + radius[3], b.max.y - radius[3]}};
    for (int corner = 0; corner < 4; ++corner) {
        for (int i = 0; i <= kArc; ++i) {
            const float a = 3.14159265f * (1.0f + 0.5f * float(corner) + 0.5f * float(i) / kArc); // 180..270 deg for the top-left, ...
            pts.push_back({centres[corner].x + std::cos(a) * radius[corner], centres[corner].y + std::sin(a) * radius[corner]});
        }
    }
    return pts;
}

std::array<float, 4> FitRadii(std::array<float, 4> radius, Rect b) { // CSS: scale all down if two meet
    const float w = b.max.x - b.min.x, h = b.max.y - b.min.y;
    float f = 1;
    const float sums[4] = {radius[0] + radius[1], radius[1] + radius[2], radius[2] + radius[3], radius[3] + radius[0]};
    const float sides[4] = {w, h, w, h};
    for (int i = 0; i < 4; ++i) { if (sums[i] > sides[i] && sums[i] > 0) { f = std::min(f, sides[i] / sums[i]); } }
    for (float& x : radius) { x = std::max(0.0f, x * f); }
    return radius;
}

Rect Grow(Rect b, float by) { return {{b.min.x - by, b.min.y - by}, {b.max.x + by, b.max.y + by}}; }
std::array<float, 4> GrowRadii(std::array<float, 4> r, float by) { for (float& x : r) { x = std::max(0.0f, x + by); } return r; }

} // namespace

struct Document::Paint {
    std::array<float, 20> m{1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    bool filter = false;
    bool premultiply = false; ///< (mix-blend-mode: multiply: the renderer's Multiply blend takes premultiplied colours)
    float opacity = 1;
    Color operator()(Color c) const {
        if (filter) {
            const float in[4] = {c.r, c.g, c.b, c.a};
            float o[4];
            for (int r = 0; r < 4; ++r) { o[r] = std::clamp(m[r * 5] * in[0] + m[r * 5 + 1] * in[1] + m[r * 5 + 2] * in[2] + m[r * 5 + 3] * in[3] + m[r * 5 + 4], 0.0f, 1.0f); }
            c = {o[0], o[1], o[2], o[3]};
        }
        c.a *= opacity;
        if (premultiply) { c.r *= c.a, c.g *= c.a, c.b *= c.a; }
        return c;
    }
};

namespace {

/// A filled shape with per-corner radii: one distance-field rect if the radii are equal, else four quadrant clips.
/// (Under a rotated ancestor: a plain rotated rect - the rounded-corner shaders are axis-aligned.)
void FillRounded(IRenderer2D& r, const ToCanvas& c, Rect b, std::array<float, 4> radius, Color color, float border, std::int16_t layer) {
    if (color.a <= 0 || b.max.x <= b.min.x || b.max.y <= b.min.y) { return; }
    radius = FitRadii(radius, b);
    const Vec2 centre{(b.min.x + b.max.x) * 0.5f, (b.min.y + b.max.y) * 0.5f};
    const bool uniform = radius[0] == radius[1] && radius[1] == radius[2] && radius[2] == radius[3];
    if (uniform && radius[0] <= 0 && border <= 0) { Fill(r, c, b, color, layer); return; }
    if (std::fabs(c.Angle()) > 1e-4f) { Fill(r, c, b, color, layer); return; }
    if (uniform) { r.DrawRoundedRect(c.Point(centre), c.Size(b.max - b.min), c.Y(radius[0]), color, c.Y(border), layer, DrawSpace::Canvas); return; }
    const Rect quads[4] = {{b.min, centre}, {{centre.x, b.min.y}, {b.max.x, centre.y}}, {centre, b.max}, {{b.min.x, centre.y}, {centre.x, b.max.y}}};
    for (int q = 0; q < 4; ++q) {
        r.PushClip(c.Clip(quads[q]), DrawSpace::Canvas);
        if (radius[q] > 0 || border > 0) { r.DrawRoundedRect(c.Point(centre), c.Size(b.max - b.min), c.Y(radius[q]), color, c.Y(border), layer, DrawSpace::Canvas); }
        else { Fill(r, c, b, color, layer); }
        r.PopClip();
    }
}

/// Straight border sides (any widths and colours; dashed / dotted / double).
void StraightBorder(IRenderer2D& r, const ToCanvas& c, Rect x, Edges w, const std::array<Color, 4>& col, BorderStyle style, std::int16_t layer) {
    // At least one device pixel thick (browsers snap borders the same way): a 1px border of a 1080p canvas drawn at
    // 720p is 0.67 px, and a plain quad that thin covers no pixel centre on some rows - box edges went missing.
    const Vec2 viewport = r.ViewportPixels();
    const float minThick = viewport.y > 0 && c.reference.y > 0 ? c.reference.y / viewport.y : 0.0f;
    auto side = [&](Rect bar, Color colour, bool horizontal, float thick) {
        if (thick <= 0 || colour.a <= 0) { return; }
        if (thick < minThick) {
            const float grow = (minThick - thick) * 0.5f;
            if (horizontal) { bar.min.y -= grow, bar.max.y += grow; } else { bar.min.x -= grow, bar.max.x += grow; }
            thick = minThick;
        }
        if (style == BorderStyle::Solid) { Fill(r, c, bar, colour, layer); return; }
        if (style == BorderStyle::Double) {
            const float t = std::max(1.0f, thick / 3);
            if (horizontal) { Fill(r, c, {bar.min, {bar.max.x, bar.min.y + t}}, colour, layer), Fill(r, c, {{bar.min.x, bar.max.y - t}, bar.max}, colour, layer); }
            else { Fill(r, c, {bar.min, {bar.min.x + t, bar.max.y}}, colour, layer), Fill(r, c, {{bar.max.x - t, bar.min.y}, bar.max}, colour, layer); }
            return;
        }
        const float dash = style == BorderStyle::Dashed ? 3 * thick : thick, length = horizontal ? bar.max.x - bar.min.x : bar.max.y - bar.min.y;
        const int count = std::max(1, int(std::round((length + dash) / (2 * dash)))); // whole dashes, ends included
        const float step = count > 1 ? (length - dash) / float(count - 1) : 0.0f;
        for (int i = 0; i < count; ++i) {
            const float s = horizontal ? bar.min.x + step * float(i) : bar.min.y + step * float(i);
            Fill(r, c, horizontal ? Rect{{s, bar.min.y}, {std::min(s + dash, bar.max.x), bar.max.y}} : Rect{{bar.min.x, s}, {bar.max.x, std::min(s + dash, bar.max.y)}}, colour, layer);
        }
    };
    side({{x.min.x, x.min.y}, {x.max.x, x.min.y + w.top}}, col[0], true, w.top);
    side({{x.min.x, x.max.y - w.bottom}, {x.max.x, x.max.y}}, col[2], true, w.bottom);
    side({{x.min.x, x.min.y + w.top}, {x.min.x + w.left, x.max.y - w.bottom}}, col[3], false, w.left);
    side({{x.max.x - w.right, x.min.y + w.top}, {x.max.x, x.max.y - w.bottom}}, col[1], false, w.right);
}

/// Soft shadow: an opaque core, then rings fading to nothing (a piecewise-linear Gaussian edge: 100 % at -blur,
/// 50 % at the edge, 0 at +blur).
void SoftShape(IRenderer2D& r, const ToCanvas& c, Rect b, std::array<float, 4> radius, float blur, Color color, std::int16_t layer) {
    if (blur <= 0.5f) { FillRounded(r, c, b, radius, color, 0, layer); return; }
    const float inset = std::min(blur, std::min(b.max.x - b.min.x, b.max.y - b.min.y) * 0.5f - 0.01f);
    const Rect core = Grow(b, -inset);
    FillRounded(r, c, core, GrowRadii(radius, -inset), color, 0, layer);
    const auto o0 = RoundedOutline(core, FitRadii(GrowRadii(radius, -inset), core)), o1 = RoundedOutline(b, FitRadii(radius, b));
    const auto o2 = RoundedOutline(Grow(b, blur), FitRadii(GrowRadii(radius, blur), Grow(b, blur)));
    const Color mid{color.r, color.g, color.b, color.a * 0.5f}, none{color.r, color.g, color.b, 0};
    std::vector<Vertex2D> v;
    std::vector<std::uint32_t> idx;
    const std::size_t n = o0.size();
    for (std::size_t i = 0; i < n; ++i) {
        v.push_back({c.Point(o0[i]), {}, color.ToRGBA8()}), v.push_back({c.Point(o1[i]), {}, mid.ToRGBA8()}), v.push_back({c.Point(o2[i]), {}, none.ToRGBA8()});
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t j = (i + 1) % std::uint32_t(n);
        for (std::uint32_t ring = 0; ring < 2; ++ring) {
            const std::uint32_t a = i * 3 + ring, b2 = j * 3 + ring;
            idx.insert(idx.end(), {a, a + 1, b2, b2, a + 1, b2 + 1});
        }
    }
    r.DrawMesh(v, idx, r.WhiteTexture(), layer, DrawSpace::Canvas);
}

/// A gradient over box b as a vertex-coloured grid (exact for axis-aligned linear gradients: rows at the stops),
/// its corners pulled onto the rounded outline.
void Gradient(IRenderer2D& r, const ToCanvas& c, Rect b, std::array<float, 4> radius, const BackgroundLayer& g, const Document::Paint& paint, std::int16_t layer) {
    const float w = b.max.x - b.min.x, h = b.max.y - b.min.y;
    if (w <= 0 || h <= 0 || g.stops.size() < 2) { return; }
    radius = FitRadii(radius, b);
    const float rad = g.angle / 57.29578f;
    const Vec2 dir{std::sin(rad), -std::cos(rad)}; // CSS: 0 deg points up (y down here)
    const float half = (std::fabs(w * dir.x) + std::fabs(h * dir.y)) * 0.5f; // gradient line half-length (CSS)
    const Vec2 centre{(b.min.x + b.max.x) * 0.5f, (b.min.y + b.max.y) * 0.5f};
    const Vec2 rc{b.min.x + g.at.x * w, b.min.y + g.at.y * h};
    float rx = 0, ry = 0; // radial: farthest-corner extent
    if (g.kind == BackgroundLayer::Kind::Radial) {
        const float dx = std::max(g.at.x, 1 - g.at.x) * w, dy = std::max(g.at.y, 1 - g.at.y) * h;
        if (g.circle) { rx = ry = std::sqrt(dx * dx + dy * dy); } else { rx = dx * 1.41421356f, ry = dy * 1.41421356f; }
    }
    auto colourAt = [&](Vec2 p) {
        float t;
        if (g.kind == BackgroundLayer::Kind::Radial) { const float ux = (p.x - rc.x) / std::max(rx, 1e-3f), uy = (p.y - rc.y) / std::max(ry, 1e-3f); t = std::sqrt(ux * ux + uy * uy); }
        else { t = half > 0 ? ((p.x - centre.x) * dir.x + (p.y - centre.y) * dir.y) / (2 * half) + 0.5f : 0.0f; }
        if (t <= g.stops.front().second) { return g.stops.front().first; }
        for (std::size_t i = 1; i < g.stops.size(); ++i) {
            if (t <= g.stops[i].second) {
                const auto& [c0, t0] = g.stops[i - 1];
                const auto& [c1, t1] = g.stops[i];
                const float f = t1 > t0 ? (t - t0) / (t1 - t0) : 1.0f;
                return Color{c0.r + (c1.r - c0.r) * f, c0.g + (c1.g - c0.g) * f, c0.b + (c1.b - c0.b) * f, c0.a + (c1.a - c0.a) * f};
            }
        }
        return g.stops.back().first;
    };
    // Grid lines: axis-aligned linear gradients put lines at the stops; others a fixed grid.
    std::vector<float> xs, ys;
    const bool vertical = g.kind == BackgroundLayer::Kind::Linear && std::fabs(dir.x) < 1e-4f, horizontal = g.kind == BackgroundLayer::Kind::Linear && std::fabs(dir.y) < 1e-4f;
    auto grid = [](std::vector<float>& out, float lo, float size, int n) { for (int i = 0; i <= n; ++i) { out.push_back(lo + size * float(i) / float(n)); } };
    auto stopsAlong = [&](std::vector<float>& out, float lo, float size, bool flip) {
        out = {lo, lo + size};
        for (const auto& s : g.stops) { if (s.second > 0 && s.second < 1) { out.push_back(lo + size * (flip ? 1 - s.second : s.second)); } }
        grid(out, lo, size, 8); // (room for the rounded corners)
        std::sort(out.begin(), out.end());
    };
    if (vertical) { grid(xs, b.min.x, w, 8), stopsAlong(ys, b.min.y, h, dir.y < 0); }
    else if (horizontal) { stopsAlong(xs, b.min.x, w, dir.x < 0), grid(ys, b.min.y, h, 8); }
    else { grid(xs, b.min.x, w, 24), grid(ys, b.min.y, h, 24); }
    std::vector<Vertex2D> v;
    std::vector<std::uint32_t> idx;
    const Vec2 corners[4] = {{b.min.x + radius[0], b.min.y + radius[0]}, {b.max.x - radius[1], b.min.y + radius[1]},
                             {b.max.x - radius[2], b.max.y - radius[2]}, {b.min.x + radius[3], b.max.y - radius[3]}};
    for (float y : ys) {
        for (float x : xs) {
            Vec2 p{x, y};
            for (int k = 0; k < 4; ++k) { // inside a corner square but outside its arc: onto the arc
                const bool inX = k == 0 || k == 3 ? p.x < corners[k].x : p.x > corners[k].x, inY = k < 2 ? p.y < corners[k].y : p.y > corners[k].y;
                if (radius[k] <= 0 || !inX || !inY) { continue; }
                const Vec2 d = p - corners[k];
                const float len = std::sqrt(d.x * d.x + d.y * d.y);
                if (len > radius[k]) { p = corners[k] + d * (radius[k] / len); }
            }
            v.push_back({c.Point(p), {}, paint(colourAt({x, y})).ToRGBA8()});
        }
    }
    const auto nx = std::uint32_t(xs.size());
    for (std::uint32_t j = 0; j + 1 < ys.size(); ++j) {
        for (std::uint32_t i = 0; i + 1 < nx; ++i) {
            const std::uint32_t a = j * nx + i;
            idx.insert(idx.end(), {a, a + 1, a + nx, a + nx, a + 1, a + nx + 1});
        }
    }
    r.DrawMesh(v, idx, r.WhiteTexture(), layer, DrawSpace::Canvas);
}

} // namespace

void Document::DrawBox(IRenderer2D& r, Vec2 reference, const Node& n, std::int16_t layer, const Paint& paint) const {
    const ToCanvas c{reference, m_xfXx, m_xfYy, m_xfOffset};
    const Style& st = n.style;
    const Rect box = n.box;
    for (auto it = st.boxShadows.rbegin(); it != st.boxShadows.rend(); ++it) { // first shadow on top
        const Rect sb = Grow(Rect{box.min + Vec2{it->x, it->y}, box.max + Vec2{it->x, it->y}}, it->spread);
        SoftShape(r, c, sb, GrowRadii(st.radius, it->spread), it->blur, paint(it->color), layer);
    }
    // background-clip: the painting area (border / padding / content box); background-origin: where images are placed
    auto areaOf = [&](int which) {
        Rect a = box;
        if (which >= 1) { a.min += Vec2{st.border.left, st.border.top}, a.max -= Vec2{st.border.right, st.border.bottom}; }
        if (which >= 2) { a.min += Vec2{st.padding.left, st.padding.top}, a.max -= Vec2{st.padding.right, st.padding.bottom}; }
        return a;
    };
    const Rect paintArea = areaOf(st.backgroundClip == 3 ? 0 : st.backgroundClip);
    std::array<float, 4> paintRadius = st.radius;
    if (st.backgroundClip == 1 || st.backgroundClip == 2) { for (float& rr : paintRadius) { rr = std::max(0.0f, rr - std::max(st.border.left, st.border.top)); } }
    if (st.backgroundClip != 3) { FillRounded(r, c, paintArea, paintRadius, paint(st.background), 0, layer); } // (clip: text - the text draws in the background colour instead)
    const bool clipped = st.backgroundClip == 1 || st.backgroundClip == 2;
    if (clipped && !st.backgrounds.empty()) { r.PushClip(c.Clip(paintArea), DrawSpace::Canvas); }
    for (auto it = st.backgrounds.rbegin(); it != st.backgrounds.rend() && st.backgroundClip != 3; ++it) { // first layer on top
        if (it->kind != BackgroundLayer::Kind::Image) { Gradient(r, c, st.backgroundOrigin == 1 && !clipped ? box : areaOf(st.backgroundOrigin), clipped ? paintRadius : st.radius, *it, paint, layer); continue; }
        if (!n.backgroundImage.IsValid() || it->url != n.backgroundSrc) { continue; }
        const Rect pad = areaOf(st.backgroundOrigin);
        const Vec2 area = pad.max - pad.min, natural = n.backgroundImageSize;
        if (area.x <= 0 || area.y <= 0 || natural.x <= 0 || natural.y <= 0) { continue; }
        Vec2 size = natural;
        if (st.backgroundSize == 1 || st.backgroundSize == 2) {
            const float f = st.backgroundSize == 1 ? std::max(area.x / natural.x, area.y / natural.y) : std::min(area.x / natural.x, area.y / natural.y);
            size = natural * f;
        } else if (st.backgroundSize == 3) {
            const CssEnv env{st.fontSize, m_rootFontSize, reference};
            size.x = st.backgroundSizeX.Resolve(area.x, -1, env), size.y = st.backgroundSizeY.Resolve(area.y, -1, env);
            if (size.x < 0 && size.y < 0) { size = natural; } else if (size.x < 0) { size.x = natural.x * size.y / natural.y; } else if (size.y < 0) { size.y = natural.y * size.x / natural.x; }
        }
        if (size.x < 0.5f || size.y < 0.5f) { continue; }
        const Vec2 origin{pad.min.x + (area.x - size.x) * st.backgroundPosition.x, pad.min.y + (area.y - size.y) * st.backgroundPosition.y};
        const int x0 = st.repeatX ? -int(std::ceil((origin.x - pad.min.x) / size.x)) : 0, x1 = st.repeatX ? int(std::ceil((pad.max.x - origin.x) / size.x)) : 1;
        const int y0 = st.repeatY ? -int(std::ceil((origin.y - pad.min.y) / size.y)) : 0, y1 = st.repeatY ? int(std::ceil((pad.max.y - origin.y) / size.y)) : 1;
        if ((x1 - x0) * (y1 - y0) > 4096) { continue; } // (a tiny tile on a huge box)
        r.PushClip(c.Clip(pad), DrawSpace::Canvas);
        for (int ty = y0; ty < y1; ++ty) {
            for (int tx = x0; tx < x1; ++tx) {
                SpriteDraw s;
                s.texture = n.backgroundImage;
                s.transform.position = c.Point({origin.x + size.x * (float(tx) + 0.5f), origin.y + size.y * (float(ty) + 0.5f)});
                s.size = c.Size(size);
                s.transform.rotation = c.Angle();
                s.tint = paint(Color::White());
                s.layer = layer, s.space = DrawSpace::Canvas;
                r.DrawSprite(s);
            }
        }
        r.PopClip();
    }
    if (clipped && !st.backgrounds.empty()) { r.PopClip(); }
    // border
    const Edges& w = st.border;
    if (w.top > 0 || w.right > 0 || w.bottom > 0 || w.left > 0) {
        const bool rounded = st.radius[0] > 0 || st.radius[1] > 0 || st.radius[2] > 0 || st.radius[3] > 0;
        if (rounded) { // (one width and colour around a rounded box: the widest side, the top colour)
            FillRounded(r, c, box, st.radius, paint(st.borderColor[0]), std::max(std::max(w.top, w.bottom), std::max(w.left, w.right)), layer);
        } else {
            std::array<Color, 4> col;
            for (int i = 0; i < 4; ++i) { col[i] = paint(st.borderColor[i]); }
            StraightBorder(r, c, box, w, col, st.borderStyle, layer);
        }
    }
    if (st.outlineWidth > 0) { // outside the border box (+ offset), never takes space
        const float g = st.outlineOffset + st.outlineWidth;
        const Rect ob = Grow(box, g);
        const Color oc = paint(st.outlineColor);
        if (st.radius[0] > 0 || st.radius[1] > 0 || st.radius[2] > 0 || st.radius[3] > 0) { FillRounded(r, c, ob, GrowRadii(st.radius, g), oc, st.outlineWidth, layer); }
        else { StraightBorder(r, c, ob, {st.outlineWidth, st.outlineWidth, st.outlineWidth, st.outlineWidth}, {oc, oc, oc, oc}, st.outlineStyle, layer); }
    }
}

void Document::Draw(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font) const {
    m_xfXx = {1, 0}, m_xfYy = {0, 1}, m_xfOffset = {};
    if (m_canvasBackground.a > 0.0f) { // (html / body background: the whole canvas, CSS 2 14.2)
        SpriteDraw bg;
        bg.space = DrawSpace::Canvas, bg.transform.position = {0.5f, 0.5f}, bg.size = {1.0f, 1.0f}, bg.tint = m_canvasBackground, bg.layer = layer;
        r.DrawSprite(bg);
    }
    DrawNode(r, reference, layer, font, 0, Paint{}, 0, 0);
}

namespace {
/// The alpha of a gradient (mask-image) at t (0..1 along it).
float GradientAlpha(const BackgroundLayer& g, float t) {
    if (g.stops.empty()) { return 1.0f; }
    if (t <= g.stops.front().second) { return g.stops.front().first.a; }
    for (std::size_t i = 1; i < g.stops.size(); ++i) {
        if (t <= g.stops[i].second) {
            const float span = std::max(1e-6f, g.stops[i].second - g.stops[i - 1].second);
            const float f = (t - g.stops[i - 1].second) / span;
            return g.stops[i - 1].first.a + (g.stops[i].first.a - g.stops[i - 1].first.a) * f;
        }
    }
    return g.stops.back().first.a;
}
/// clip-path circle / ellipse / polygon as points in px (circles: 48).
std::vector<Vec2> ClipPolygon(const Style& st, Rect box, const CssEnv& env) {
    const float w = box.max.x - box.min.x, h = box.max.y - box.min.y;
    std::vector<Vec2> pts;
    if (st.clipShape == 3) {
        for (const auto& [x, y] : st.clipPoints) { pts.push_back({box.min.x + x.Resolve(w, 0, env), box.min.y + y.Resolve(h, 0, env)}); }
        return pts;
    }
    const float cx = st.clipCx.Resolve(w, w * 0.5f, env), cy = st.clipCy.Resolve(h, h * 0.5f, env);
    const float closeX = std::min(cx, w - cx), closeY = std::min(cy, h - cy), farX = std::max(cx, w - cx), farY = std::max(cy, h - cy);
    auto radius = [&](const Length& l, float base, float close, float far) {
        if (l.IsAuto()) { return close; }
        if (l.unit == Length::Unit::Percent && l.value < 0) { return far; } // (farthest-side)
        return l.Resolve(base, close, env);
    };
    float rx, ry;
    if (st.clipShape == 1) { rx = ry = radius(st.clipRx, std::sqrt((w * w + h * h) * 0.5f), std::min(closeX, closeY), std::max(farX, farY)); }
    else { rx = radius(st.clipRx, w, closeX, farX), ry = radius(st.clipRy, h, closeY, farY); }
    for (int k = 0; k < 48; ++k) {
        const float a = float(k) / 48.0f * 6.2831853f;
        pts.push_back({box.min.x + cx + std::cos(a) * rx, box.min.y + cy + std::sin(a) * ry});
    }
    return pts;
}
} // namespace

bool Document::InsideClipShape(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (n.style.clipShape == 0) { return true; }
    const std::vector<Vec2> pts = ClipPolygon(n.style, n.box, CssEnv{n.style.fontSize, m_rootFontSize, m_viewport});
    bool in = false; // (even-odd crossing test)
    for (std::size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
        if ((pts[i].y > p.y) != (pts[j].y > p.y) && p.x < (pts[j].x - pts[i].x) * (p.y - pts[i].y) / (pts[j].y - pts[i].y) + pts[i].x) { in = !in; }
    }
    return in;
}

/// filter: blur / drop-shadow and mask-image: the subtree drawn several times (DrawNode with this node's effects off):
/// blur = 9 offset copies averaged (copy k at 1 / (k + 1) of the opacity: a running average), drop-shadow = the
/// copies in the shadow colour first, mask = the subtree in strips across the gradient, each at the mask's alpha there.
/// The 2D renderer has no offscreen layers: these are approximations that cost a few draws, not real filters.
void Document::DrawEffects(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font, NodeId id, const Paint& parentPaint, int depth, int zBase) const {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const NodeId saved = m_skipEffects;
    m_skipEffects = id;
    auto copy = [&](Vec2 d, const Paint& p) {
        const Vec2 o = m_xfOffset;
        m_xfOffset = {o.x + m_xfXx.x * d.x + m_xfYy.x * d.y, o.y + m_xfXx.y * d.x + m_xfYy.y * d.y};
        DrawNode(r, reference, layer, font, id, p, depth, zBase);
        m_xfOffset = o;
    };
    auto taps = [](float b) {
        std::vector<Vec2> t{{0, 0}};
        if (b > 0.5f) {
            const float a = b * 0.5f, d = b * 0.35f;
            for (Vec2 v : {Vec2{a, 0}, Vec2{-a, 0}, Vec2{0, a}, Vec2{0, -a}, Vec2{d, d}, Vec2{-d, d}, Vec2{d, -d}, Vec2{-d, -d}}) { t.push_back(v); }
        }
        return t;
    };
    for (auto it = st.dropShadows.rbegin(); it != st.dropShadows.rend(); ++it) {
        Paint sp = parentPaint;
        sp.filter = true;
        sp.m = {0, 0, 0, 0, it->color.r, 0, 0, 0, 0, it->color.g, 0, 0, 0, 0, it->color.b, 0, 0, 0, it->color.a, 0};
        const auto t = taps(it->blur);
        for (std::size_t k = 0; k < t.size(); ++k) {
            Paint p = sp;
            p.opacity *= 1.0f / float(k + 1);
            copy({it->x + t[k].x, it->y + t[k].y}, p);
        }
    }
    if (st.hasMask) { // strips along the gradient's axis (the nearest of the four: clips are axis-aligned)
        const ToCanvas c{reference, m_xfXx, m_xfYy, m_xfOffset};
        float a = std::fmod(st.mask.angle, 360.0f);
        if (a < 0) { a += 360; }
        const int axis = int(std::lround(a / 90.0f)) % 4; // 0 to top, 1 to right, 2 to bottom, 3 to left
        constexpr int kStrips = 24;
        for (int k = 0; k < kStrips; ++k) {
            const float t0 = float(k) / kStrips, t1 = float(k + 1) / kStrips;
            const float alpha = st.mask.kind == BackgroundLayer::Kind::Linear ? GradientAlpha(st.mask, (t0 + t1) * 0.5f) : GradientAlpha(st.mask, 0.0f);
            if (alpha < 0.01f) { continue; }
            Rect strip = n.box;
            const float w = n.box.max.x - n.box.min.x, h = n.box.max.y - n.box.min.y;
            if (axis == 2) { strip.min.y = n.box.min.y + h * t0, strip.max.y = n.box.min.y + h * t1; }
            else if (axis == 0) { strip.max.y = n.box.max.y - h * t0, strip.min.y = n.box.max.y - h * t1; }
            else if (axis == 1) { strip.min.x = n.box.min.x + w * t0, strip.max.x = n.box.min.x + w * t1; }
            else { strip.max.x = n.box.max.x - w * t0, strip.min.x = n.box.max.x - w * t1; }
            r.PushClip(c.Clip(strip), DrawSpace::Canvas);
            Paint p = parentPaint;
            p.opacity *= alpha;
            copy({0, 0}, p);
            r.PopClip();
        }
    } else {
        const auto t = taps(st.filterBlur);
        for (std::size_t k = 0; k < t.size(); ++k) {
            Paint p = parentPaint;
            p.opacity *= 1.0f / float(k + 1);
            copy(t[k], p);
        }
    }
    m_skipEffects = saved;
}

void Document::DrawNode(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font, NodeId id, const Paint& parentPaint, int depth, int zBase) const {
    const Node& n0 = m_nodes[id];
    if (n0.style.display == Display::None) { return; }
    if (id != m_skipEffects && (n0.style.filterBlur > 0.5f || !n0.style.dropShadows.empty() || n0.style.hasMask)) {
        DrawEffects(r, reference, layer, font, id, parentPaint, depth, zBase);
        return;
    }
    // writing-mode: the node was laid out in a sideways box with the same centre: drawn turned 90 degrees
    Node sideways;
    if (n0.vertical) {
        sideways = n0;
        const Vec2 ctr{(n0.box.min.x + n0.box.max.x) * 0.5f, (n0.box.min.y + n0.box.max.y) * 0.5f};
        const Vec2 half{(n0.box.max.y - n0.box.min.y) * 0.5f, (n0.box.max.x - n0.box.min.x) * 0.5f};
        sideways.box = {{ctr.x - half.x, ctr.y - half.y}, {ctr.x + half.x, ctr.y + half.y}};
    }
    const Node& n = n0.vertical ? sideways : n0;
    const Style& st = n.style;
    const std::uint8_t savedBlend = m_blend;
    if (st.mixBlend != m_blend && (st.mixBlend != 0 || m_blend != 0)) { // mix-blend-mode for this subtree
        m_blend = st.mixBlend;
        r.SetBlendMode(m_blend == 1 ? BlendMode::Additive : m_blend == 2 ? BlendMode::Multiply : BlendMode::Alpha);
    }
    Paint paint = parentPaint;
    paint.premultiply = m_blend == 2;
    paint.opacity *= st.opacity;
    if (st.hasFilter) { // this filter first, then the ancestors': combined = parent * own
        std::array<float, 20> o{};
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 5; ++col) {
                float v = col == 4 ? parentPaint.m[row * 5 + 4] : 0.0f;
                for (int k = 0; k < 4; ++k) { v += parentPaint.m[row * 5 + k] * st.filter[k * 5 + col]; }
                o[row * 5 + col] = v;
            }
        }
        paint.m = o, paint.filter = true;
    }
    // transform: px -> px about the origin; composes with the ancestors' affine (screen = Lp * (L * local + d) + Tp)
    const Vec2 savedXx = m_xfXx, savedYy = m_xfYy, savedOffset = m_xfOffset;
    const float rotateDeg = st.rotate + (n0.vertical ? 90.0f : 0.0f);
    if (st.translate.x != 0 || st.translate.y != 0 || st.scale.x != 1 || st.scale.y != 1 || rotateDeg != 0) {
        const CssEnv env{st.fontSize, m_rootFontSize, reference};
        const Vec2 o{n.box.min.x + st.originX.Resolve(n.box.max.x - n.box.min.x, 0, env), n.box.min.y + st.originY.Resolve(n.box.max.y - n.box.min.y, 0, env)};
        // local affine: rotate * scale with the translation folded in: local' = L * p + d, d = o + t - L * o
        const float rad = rotateDeg / 57.29578f, cosr = std::cos(rad), sinr = std::sin(rad);
        const Vec2 lx{st.scale.x * cosr, st.scale.x * sinr}, ly{-st.scale.y * sinr, st.scale.y * cosr};
        const Vec2 d{st.translate.x + o.x - (lx.x * o.x + ly.x * o.y), st.translate.y + o.y - (lx.y * o.x + ly.y * o.y)};
        const Vec2 newXx{savedXx.x * lx.x + savedYy.x * lx.y, savedXx.y * lx.x + savedYy.y * lx.y};
        const Vec2 newYy{savedXx.x * ly.x + savedYy.x * ly.y, savedXx.y * ly.x + savedYy.y * ly.y};
        m_xfXx = newXx, m_xfYy = newYy; // (both composed with the PARENT's columns; Yy must not see the new Xx)
        m_xfOffset = {savedXx.x * d.x + savedYy.x * d.y + savedOffset.x, savedXx.y * d.x + savedYy.y * d.y + savedOffset.y}; // (parent affine x the local translation)
    }
    const ToCanvas c{reference, m_xfXx, m_xfYy, m_xfOffset};
    zBase += st.zIndex * 256; // z-index: this subtree above / below its siblings
    // Each depth gets its own layers (box, then text): the renderer sorts by layer, so a child never ends up under
    // its parent's background.
    const auto boxLayer = std::int16_t(std::clamp(layer + 2 * depth + zBase, -32000, 32000)), textLayer = std::int16_t(boxLayer + 1);
    if (st.hasClip) { r.PushClip(c.Clip({n.box.min + Vec2{st.clipInset.left, st.clipInset.top}, n.box.max - Vec2{st.clipInset.right, st.clipInset.bottom}}), DrawSpace::Canvas); }
    if (st.hasClipRect) { // clip: rect() - edges measured from the border box's top-left (auto: the box's own edge)
        const CssEnv env{st.fontSize, m_rootFontSize, reference};
        const float w = n.box.max.x - n.box.min.x, h = n.box.max.y - n.box.min.y;
        const float t = st.clipRect[0].IsAuto() ? 0 : st.clipRect[0].Resolve(h, 0, env), rr = st.clipRect[1].IsAuto() ? w : st.clipRect[1].Resolve(w, w, env);
        const float b = st.clipRect[2].IsAuto() ? h : st.clipRect[2].Resolve(h, h, env), l = st.clipRect[3].IsAuto() ? 0 : st.clipRect[3].Resolve(w, 0, env);
        Rect cr{n.box.min + Vec2{l, t}, n.box.min + Vec2{std::max(l, rr), std::max(t, b)}};
        r.PushClip(c.Clip(cr), DrawSpace::Canvas);
    }
    std::vector<Vec2> shape; // clip-path circle / ellipse / polygon: the background filled in the shape, the rest clipped to its bounds
    if (st.clipShape != 0) {
        shape = ClipPolygon(st, n.box, CssEnv{st.fontSize, m_rootFontSize, reference});
        Rect bounds{{1e9f, 1e9f}, {-1e9f, -1e9f}};
        for (Vec2 p : shape) { bounds.min.x = std::min(bounds.min.x, p.x), bounds.min.y = std::min(bounds.min.y, p.y), bounds.max.x = std::max(bounds.max.x, p.x), bounds.max.y = std::max(bounds.max.y, p.y); }
        r.PushClip(c.Clip(bounds), DrawSpace::Canvas);
    }
    if (!st.visible) { // visibility: hidden - only the children that are visible again
        for (NodeId child : n.children) { DrawNode(r, reference, layer, font, child, paint, depth + 1, zBase); }
    } else {
        if (n.tag == "#text") { // normal flow: its pieces, each a one-line text box
            for (const Node::Fragment& f : n.fragments) {
                Node piece;
                piece.style = st;
                piece.style.textAlign = TextAlign::Start, piece.style.textIndent = 0, piece.style.lineHeightPx = st.fontSize, piece.style.lineHeight = 0;
                piece.style.padding = {}, piece.style.border = {};
                piece.box = f.rect, piece.lines = {f.text};
                DrawLines(r, reference, font, piece, textLayer, paint);
            }
        } else if (m_standards && st.display == Display::Inline && !n.fragments.empty()) { // an inline box: its piece on each line
            for (const Node::Fragment& f : n.fragments) {
                Node piece;
                piece.style = st, piece.box = f.rect;
                DrawBox(r, reference, piece, boxLayer, paint);
            }
        } else if (!shape.empty() && st.backgrounds.empty() && st.boxShadows.empty()) {
            std::vector<Vec2> canvas;
            for (Vec2 p : shape) { canvas.push_back(c.Point(p)); }
            if (st.background.a > 0) { r.DrawPolygon(canvas, paint(st.background), boxLayer, DrawSpace::Canvas); }
        } else {
            if (st.hasBackdrop && st.backdropBlur > 0) { // backdrop-filter: a frosted veil (the backdrop itself is not sampled)
                Node veil;
                veil.style.background = Color{1, 1, 1, 0.14f}, veil.style.radius = st.radius, veil.box = n.box;
                DrawBox(r, reference, veil, std::int16_t(boxLayer), paint);
            }
            DrawBox(r, reference, n, boxLayer, paint);
        }
        if (n.image.IsValid()) { // the content box (inside border and padding)
            const Rect inner{{n.box.min.x + st.border.left + st.padding.left, n.box.min.y + st.border.top + st.padding.top},
                             {n.box.max.x - st.border.right - st.padding.right, n.box.max.y - st.border.bottom - st.padding.bottom}};
            if (inner.max.x > inner.min.x && inner.max.y > inner.min.y) {
                SpriteDraw s;
                s.texture = n.image;
                // object-fit / object-position: the image's rect in the box, then cropped to the box (uv)
                Rect dest = inner;
                const Vec2 box = inner.max - inner.min, nat = n.imageSize;
                if (st.objectFit != 0 && nat.x > 0 && nat.y > 0) {
                    const float contain = std::min(box.x / nat.x, box.y / nat.y), cover = std::max(box.x / nat.x, box.y / nat.y);
                    const float k = st.objectFit == 1 ? contain : st.objectFit == 2 ? cover : st.objectFit == 3 ? 1.0f : std::min(1.0f, contain);
                    const Vec2 size{nat.x * k, nat.y * k};
                    dest.min = {inner.min.x + (box.x - size.x) * st.objectPosition.x, inner.min.y + (box.y - size.y) * st.objectPosition.y};
                    dest.max = dest.min + size;
                }
                Rect shown{{std::max(dest.min.x, inner.min.x), std::max(dest.min.y, inner.min.y)}, {std::min(dest.max.x, inner.max.x), std::min(dest.max.y, inner.max.y)}};
                if (shown.max.x <= shown.min.x || shown.max.y <= shown.min.y) { shown = inner; }
                const Vec2 ds = dest.max - dest.min;
                s.uv = {{(shown.min.x - dest.min.x) / ds.x, (shown.min.y - dest.min.y) / ds.y}, {(shown.max.x - dest.min.x) / ds.x, (shown.max.y - dest.min.y) / ds.y}};
                s.transform.position = c.Point({(shown.min.x + shown.max.x) * 0.5f, (shown.min.y + shown.max.y) * 0.5f});
                s.size = c.Size(shown.max - shown.min);
                s.transform.rotation = c.Angle();
                s.tint = paint(Color::White());
                s.layer = textLayer, s.space = DrawSpace::Canvas;
                r.DrawSprite(s);
            }
        }
        if (n.edit) { DrawField(r, reference, font, id, textLayer, paint); }
        if (!n.lines.empty()) { DrawLines(r, reference, font, n, textLayer, paint); }
        if (n.tag == "li" && st.listStyle != ListStyle::None && n.parent != kNoNode) { // list marker left of the content
            const float fs = st.fontSize, lh = LineHeight(st);
            const float markerW = st.listStyle >= ListStyle::Decimal ? fs * 1.6f : fs * 0.9f; // (inside: the marker starts the content; its room is the text-indent ComputeStyles added)
            const float right = n.box.min.x + st.border.left + st.padding.left + (st.listInside ? markerW - fs * 0.35f : -fs * 0.35f), cy = n.box.min.y + st.border.top + st.padding.top + lh * 0.5f;
            const Color mc = paint(st.color);
            if (st.listStyle >= ListStyle::Decimal) { // counted markers: <ol start>, <li value> reset the count
                auto attr = [&](NodeId k, std::string_view name) -> int {
                    for (const auto& [a, v] : m_nodes[k].attributes) { if (a == name) { return std::atoi(v.c_str()); } }
                    return INT32_MIN;
                };
                const int start = attr(n.parent, "start");
                int index = start != INT32_MIN ? start : 1;
                for (NodeId s : m_nodes[n.parent].children) {
                    if (m_nodes[s].tag != "li" || m_nodes[s].style.display == Display::None) { continue; }
                    if (const int v = attr(s, "value"); v != INT32_MIN) { index = v; }
                    if (s == id) { break; }
                    ++index;
                }
                std::string label;
                if (st.listStyle == ListStyle::LowerAlpha || st.listStyle == ListStyle::UpperAlpha) {
                    for (int k = index; k > 0; k = (k - 1) / 26) { label.insert(label.begin(), char((st.listStyle == ListStyle::LowerAlpha ? 'a' : 'A') + (k - 1) % 26)); }
                } else if ((st.listStyle == ListStyle::LowerRoman || st.listStyle == ListStyle::UpperRoman) && index > 0 && index < 4000) {
                    static constexpr std::pair<int, const char*> kRoman[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
                    for (int k = index; k > 0;) { for (const auto& [v, t] : kRoman) { if (k >= v) { label += t, k -= v; break; } } }
                    if (st.listStyle == ListStyle::UpperRoman) { for (char& ch : label) { ch = char(ch - 'a' + 'A'); } }
                }
                if (label.empty()) { label = std::to_string(index); }
                label += ".";
                const float h = c.Y(fs);
                const float w = (font ? r.MeasureText(*font, label, h) : r.MeasureText(label, h)) * reference.x / std::hypot(m_xfXx.x, m_xfXx.y);
                const Vec2 at = c.Point({right - w, cy - fs * 0.5f});
                if (font) { r.DrawText(*font, label, at, h, mc, textLayer); } else { r.DrawText(label, at, h, mc, textLayer); }
            } else {
                const float d = fs * 0.32f;
                const Vec2 centre = c.Point({right - d * 0.5f, cy});
                if (st.listStyle == ListStyle::Square) { r.DrawRect(centre, c.Size({d, d}), 0.0f, mc, textLayer, DrawSpace::Canvas); }
                else if (st.listStyle == ListStyle::Circle) { r.DrawRing(centre, c.Y(d * 0.5f), c.Y(std::max(1.0f, fs / 20)), mc, textLayer, DrawSpace::Canvas); }
                else { r.DrawCircle(centre, c.Y(d * 0.5f), mc, textLayer, 16, DrawSpace::Canvas); }
            }
        }
        const bool clip = st.overflow != Overflow::Visible;
        if (clip) { // children only inside the padding box
            r.PushClip(c.Clip({{n.box.min.x + st.border.left, n.box.min.y + st.border.top}, {n.box.max.x - st.border.right, n.box.max.y - st.border.bottom}}), DrawSpace::Canvas);
        }
        for (NodeId child : n.children) { DrawNode(r, reference, layer, font, child, paint, depth + 1, zBase); }
        if (clip) { r.PopClip(); }
        if (st.resize != 0 && (st.overflow != Overflow::Visible || n.edit)) { // resize grip: two short diagonals in the corner
            const Vec2 corner{n.box.max.x - st.border.right - 2, n.box.max.y - st.border.bottom - 2};
            const Color gc = paint(Color{st.color.r, st.color.g, st.color.b, 0.5f});
            for (float d : {6.0f, 11.0f}) { r.DrawLine(c.Point({corner.x - d, corner.y}), c.Point({corner.x, corner.y - d}), c.Y(1.5f), gc, std::int16_t(textLayer + 2), DrawSpace::Canvas); }
        }
        if (st.overflow == Overflow::Scroll && n.scrollMax > 0 && st.scrollbarWidth > 0) { // thin scroll bar on the right edge (scrollbar-width / -color)
            const float trackTop = n.box.min.y + st.border.top + 4, trackBottom = n.box.max.y - st.border.bottom - 4;
            const float track = std::max(trackBottom - trackTop, 1.0f), visible = n.box.max.y - n.box.min.y;
            const float thumb = std::max(track * visible / (visible + n.scrollMax), 24.0f);
            const float y0 = trackTop + (track - thumb) * (n.scrollY / n.scrollMax);
            const float x1 = n.box.max.x - st.border.right - 4, bw = st.scrollbarWidth * 1.5f;
            if (st.scrollbarTrack.a > 0) { Fill(r, c, {{x1 - bw, trackTop}, {x1, trackBottom}}, paint(st.scrollbarTrack), std::int16_t(textLayer + 2)); }
            Fill(r, c, {{x1 - bw, y0}, {x1, y0 + thumb}}, paint(st.scrollbarThumb), std::int16_t(textLayer + 2));
        }
    }
    if (!shape.empty()) { r.PopClip(); }
    if (st.hasClipRect) { r.PopClip(); }
    if (st.hasClip) { r.PopClip(); }
    m_xfXx = savedXx, m_xfYy = savedYy, m_xfOffset = savedOffset;
    if (m_blend != savedBlend) { m_blend = savedBlend, r.SetBlendMode(m_blend == 1 ? BlendMode::Additive : m_blend == 2 ? BlendMode::Multiply : BlendMode::Alpha); }
}

void Document::DrawLines(IRenderer2D& r, Vec2 reference, const Font* defaultFont, const Node& n, std::int16_t layer, const Paint& paint) const {
    const ToCanvas c{reference, m_xfXx, m_xfYy, m_xfOffset};
    const Style& st = n.style;
    const Font* own = NodeFont(st);
    const Font* font = own ? own : defaultFont;
    const bool fauxBold = st.fontWeight >= 600 && !own && !st.noSynthesis;
    const float bold = fauxBold ? std::max(1.0f, st.fontSize / 24) : 0.0f;
    const float left = n.box.min.x + st.border.left + st.padding.left, right = n.box.max.x - st.border.right - st.padding.right;
    const float lineHeight = LineHeight(st);
    const float h = c.Y(st.fontSize); // the renderer's text height is in canvas units of y
    const Color color = paint(st.color);
    const auto measureOne = [&](std::string_view s, float height) { return (font ? r.MeasureText(*font, s, height) : r.MeasureText(s, height)) * reference.x / std::hypot(c.xx.x, c.xx.y); };
    const auto measure = [&](std::string_view s) {
        if (!st.smallCaps) { return measureOne(s, h); }
        float w = 0;
        SmallCapsRuns(s, [&](std::string_view run, bool small) { w += measureOne(run, small ? h * kSmallCaps : h); });
        return w;
    };
    const auto put = [&](std::string_view s, float x, float y) {
        // text-shadow: copies behind (blur: a few spread copies at lower alpha - no real blur pass)
        for (auto it = st.textShadows.rbegin(); it != st.textShadows.rend(); ++it) {
            const Color sc = paint(it->color);
            const int taps = it->blur > 0.5f ? 5 : 1;
            const Color tc{sc.r, sc.g, sc.b, taps > 1 ? sc.a * 0.3f : sc.a};
            for (int k = 0; k < taps; ++k) {
                const float dx = k == 1 ? -it->blur * 0.5f : k == 2 ? it->blur * 0.5f : 0.0f, dy = k == 3 ? -it->blur * 0.5f : k == 4 ? it->blur * 0.5f : 0.0f;
                const Vec2 at = c.Point({x + it->x + dx, y + it->y + dy});
                if (font) { r.DrawText(*font, s, at, h, tc, std::int16_t(layer - 1)); } else { r.DrawText(s, at, h, tc, std::int16_t(layer - 1)); }
            }
        }
        for (int pass = 0; pass < (fauxBold ? 2 : 1); ++pass) {
            if (st.smallCaps) { // capitals for the lower-case letters, smaller, on the same baseline
                float pen = x + float(pass) * bold;
                SmallCapsRuns(s, [&](std::string_view run, bool small) {
                    const float scale = small ? kSmallCaps : 1.0f, hh = h * scale;
                    const Vec2 at = c.Point({pen, y + st.fontSize * (1.0f - scale) * 0.8f});
                    if (font) { r.DrawText(*font, run, at, hh, color, layer); } else { r.DrawText(run, at, hh, color, layer); }
                    pen += (font ? r.MeasureText(*font, run, hh) : r.MeasureText(run, hh)) * reference.x / std::hypot(c.xx.x, c.xx.y);
                });
                continue;
            }
            const Vec2 at = c.Point({x + float(pass) * bold, y});
            if (font) { r.DrawText(*font, s, at, h, color, layer); } else { r.DrawText(s, at, h, color, layer); }
        }
    };
    TextAlign align = st.textAlign;
    if (st.rtl) { align = align == TextAlign::Start ? TextAlign::End : align == TextAlign::End ? TextAlign::Start : align; }
    float y = n.box.min.y + st.border.top + st.padding.top;
    for (std::size_t li = 0; li < n.lines.size(); ++li) {
        const std::string& line = n.lines[li];
        const bool spaced = st.letterSpacing != 0 || st.wordSpacing != 0;
        float w = measure(line) + bold;
        if (spaced) { for (std::size_t i = 0; i < line.size(); i = NextChar(line, i)) { w += st.letterSpacing + (line[i] == ' ' ? st.wordSpacing : 0.0f); } }
        const float indent = li == 0 ? st.textIndent : 0.0f;
        float x = align == TextAlign::Center ? (left + right - w) * 0.5f : align == TextAlign::End ? right - w - (st.rtl ? indent : 0.0f) : left + indent;
        const float top = y + (lineHeight - st.fontSize) * 0.5f;
        if (!spaced) { put(line, x, top); }
        else { // letter / word spacing: one draw per character
            float pen = x;
            for (std::size_t i = 0; i < line.size();) {
                const std::size_t next = NextChar(line, i);
                const std::string_view ch = std::string_view(line).substr(i, next - i);
                if (ch != " ") { put(ch, pen, top); }
                pen += measure(ch) + st.letterSpacing + (ch == " " ? st.wordSpacing : 0.0f);
                i = next;
            }
        }
        if (st.decoration) { // underline / overline / line-through as thin bars
            const Color dc = st.decorationColor.a > 0 ? paint(st.decorationColor) : color;
            const float t = st.decorationThickness > 0 ? st.decorationThickness : std::max(1.0f, st.fontSize / 16);
            for (auto [bit, at] : {std::pair{kUnderline, 0.9f}, std::pair{kOverline, 0.04f}, std::pair{kLineThrough, 0.55f}}) {
                float yy = top + st.fontSize * at;
                if (bit == kUnderline && st.underlineOffset >= 0) { yy = top + st.fontSize * 0.8f + st.underlineOffset + t * 0.5f; } // (below the baseline)
                if (st.decoration & bit) { r.DrawRect(c.Point({x + w * 0.5f, yy}), c.Size({w, t}), c.Angle(), dc, layer, DrawSpace::Canvas); }
            }
        }
        y += lineHeight;
    }
}

void Document::DrawField(IRenderer2D& r, Vec2 reference, const Font* font, NodeId id, std::int16_t layer, const Paint& paint) const {
    const ToCanvas c{reference, m_xfXx, m_xfYy, m_xfOffset};
    const float opacity = 1.0f; // (colours go through paint)
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const TextEdit& e = *n.edit;
    const Rect inner{{n.box.min.x + st.border.left + st.padding.left, n.box.min.y + st.border.top + st.padding.top},
                     {n.box.max.x - st.border.right - st.padding.right, n.box.max.y - st.border.bottom - st.padding.bottom}};
    const float h = c.Y(st.fontSize), lineHeight = LineHeight(st);
    const auto width = [&](std::string_view s) { return (font ? r.MeasureText(*font, s, h) : r.MeasureText(s, h)) * reference.x / std::hypot(c.xx.x, c.xx.y); };
    const auto text = [&](std::string_view s, Vec2 at, Color col) {
        const Vec2 p = c.Point({at.x, at.y + (lineHeight - st.fontSize) * 0.5f});
        if (font) { r.DrawText(*font, s, p, h, paint(col), layer); }
        else { r.DrawText(s, p, h, paint(col), layer); }
    };
    // Clip to the content box (with room for the caret at the edges).
    r.PushClip(c.Clip({{inner.min.x - 2, inner.min.y}, {inner.max.x + 2, inner.max.y}}), DrawSpace::Canvas);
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
    const Color selection = st.accentColor.a > 0 ? Color{st.accentColor.r, st.accentColor.g, st.accentColor.b, 0.45f * opacity} : Color{0.25f, 0.5f, 1.0f, 0.45f * opacity};
    const Color caretColor = st.caretColor.a > 0 ? st.caretColor : st.color;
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
            r.DrawRect(c.Point({(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f}), c.Size(box.max - box.min), c.Angle(), paint(selection),
                       std::int16_t(layer - 1), DrawSpace::Canvas);
        }
        if (!line.empty()) { text(line, {left, y}, Color{st.color.r, st.color.g, st.color.b, st.color.a * opacity}); }
        // Caret: solid for half a second after it moved, then blinking (1 s period), only while focused.
        if (n.focused && caret >= lineStart && caret <= lineEnd) {
            const double since = m_time - m_caretTime;
            if (since < 0.5 || std::fmod(since, 1.0) < 0.5) {
                const float x = left + width(line.substr(0, caret - lineStart));
                r.DrawRect(c.Point({x, y + lineHeight * 0.5f}), c.Size({2.0f, st.fontSize * 1.05f}), c.Angle(),
                           paint(caretColor), std::int16_t(layer + 1), DrawSpace::Canvas);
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
