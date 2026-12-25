#include "macro/render/Lights2D.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "macro/core/render/Material.hpp"

namespace macro {
namespace {

std::uint64_t Fnv(std::uint64_t h, const void* data, std::size_t bytes) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) { h = (h ^ p[i]) * 1099511628211ull; }
    return h;
}

// Felzenszwalb & Huttenlocher's 1D squared distance transform: f (n values, 0 or "infinity") -> d, in place.
void Edt1D(float* f, int n, int stride, std::vector<float>& d, std::vector<int>& v, std::vector<float>& z) {
    constexpr float kInf = 1e20f;
    d.resize(std::size_t(n)), v.resize(std::size_t(n)), z.resize(std::size_t(n) + 1);
    int k = 0;
    v[0] = 0, z[0] = -kInf, z[1] = kInf;
    for (int q = 1; q < n; ++q) {
        const float fq = f[q * stride];
        float s = 0;
        for (;;) {
            const int p = v[std::size_t(k)];
            s = ((fq + float(q) * float(q)) - (f[p * stride] + float(p) * float(p))) / float(2 * q - 2 * p);
            if (s > z[std::size_t(k)] || k == 0) { break; }
            --k;
        }
        if (s <= z[std::size_t(k)]) { v[0] = q, z[0] = -kInf, z[1] = kInf, k = 0; continue; } // (k == 0: replaces it)
        ++k;
        v[std::size_t(k)] = q, z[std::size_t(k)] = s, z[std::size_t(k) + 1] = kInf;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[std::size_t(k) + 1] < float(q)) { ++k; }
        const int p = v[std::size_t(k)];
        d[std::size_t(q)] = float(q - p) * float(q - p) + f[p * stride];
    }
    for (int q = 0; q < n; ++q) { f[q * stride] = d[std::size_t(q)]; }
}

bool InPolygon(Vec2 p, std::span<const Vec2> poly) {
    bool inside = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec2 a = poly[i], b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) { inside = !inside; }
    }
    return inside;
}

} // namespace

Lights2D::~Lights2D() {
    if (m_fieldTexture.IsValid()) { m_renderer.DestroyTexture(m_fieldTexture); }
    if (m_lightTexture.IsValid()) { m_renderer.DestroyTexture(m_lightTexture); }
    for (ShaderId m : m_materials) { if (m.IsValid()) { m_renderer.DestroyMaterial(m); } }
}

void Lights2D::AddBox(Vec2 center, Vec2 size, float rotation) { m_occluders.push_back({Occluder::Kind::Box, center, size, rotation, 0, 0}); }
void Lights2D::AddCircle(Vec2 center, float radius) { m_occluders.push_back({Occluder::Kind::Circle, center, {radius, radius}, 0, 0, 0}); }
void Lights2D::AddPolygon(std::span<const Vec2> points) {
    if (points.size() < 3) { return; }
    m_occluders.push_back({Occluder::Kind::Polygon, {}, {}, 0, std::uint32_t(m_points.size()), std::uint32_t(points.size())});
    m_points.insert(m_points.end(), points.begin(), points.end());
}

void Lights2D::BuildField(Rect rect, float texel) {
    const Vec2 extent = rect.max - rect.min;
    m_width = std::max(1, int(std::lround(extent.x / texel))), m_height = std::max(1, int(std::lround(extent.y / texel)));
    rect.max = rect.min + Vec2{float(m_width), float(m_height)} * texel; // (exactly whole texels)
    m_rect = rect;
    const std::size_t n = std::size_t(m_width) * std::size_t(m_height);
    constexpr float kInf = 1e20f;
    m_field.assign(n, kInf);
    auto centre = [&](int x, int y) { return Vec2{rect.min.x + (float(x) + 0.5f) * texel, rect.max.y - (float(y) + 0.5f) * texel}; }; // (rows top first)
    for (const Occluder& o : m_occluders) {
        Vec2 lo, hi;
        if (o.kind == Occluder::Kind::Polygon) {
            lo = hi = m_points[o.first];
            for (std::uint32_t i = 0; i < o.count; ++i) { const Vec2 p = m_points[o.first + i]; lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)}, hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)}; }
        } else {
            const float r = o.kind == Occluder::Kind::Circle ? o.size.x : 0.5f * std::sqrt(o.size.x * o.size.x + o.size.y * o.size.y);
            lo = o.center - Vec2{r, r}, hi = o.center + Vec2{r, r};
        }
        const int x0 = std::max(0, int(std::floor((lo.x - rect.min.x) / texel))), x1 = std::min(m_width - 1, int(std::ceil((hi.x - rect.min.x) / texel)));
        const int y0 = std::max(0, int(std::floor((rect.max.y - hi.y) / texel))), y1 = std::min(m_height - 1, int(std::ceil((rect.max.y - lo.y) / texel)));
        const float c = std::cos(-o.rotation), s = std::sin(-o.rotation);
        const std::span<const Vec2> poly(m_points.data() + o.first, o.count);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const Vec2 p = centre(x, y);
                bool inside = false;
                if (o.kind == Occluder::Kind::Box) {
                    const Vec2 d = p - o.center, l{d.x * c - d.y * s, d.x * s + d.y * c};
                    inside = std::fabs(l.x) <= o.size.x * 0.5f && std::fabs(l.y) <= o.size.y * 0.5f;
                } else if (o.kind == Occluder::Kind::Circle) {
                    const Vec2 d = p - o.center;
                    inside = d.x * d.x + d.y * d.y <= o.size.x * o.size.x;
                } else {
                    inside = InPolygon(p, poly);
                }
                if (inside) { m_field[std::size_t(y) * std::size_t(m_width) + std::size_t(x)] = 0.0f; }
            }
        }
    }
    std::vector<float> d;
    std::vector<int> v;
    std::vector<float> z;
    for (int x = 0; x < m_width; ++x) { Edt1D(&m_field[std::size_t(x)], m_height, m_width, d, v, z); }
    for (int y = 0; y < m_height; ++y) { Edt1D(&m_field[std::size_t(y) * std::size_t(m_width)], m_width, 1, d, v, z); }
    // To world units, measured to the occluder's edge (half a texel short of the inside texel's centre). The texture
    // keeps up to kRange texels in 8 bits: farther is "far enough" for the tracing steps.
    constexpr float kRange = 32.0f;
    m_maxDistance = kRange * texel;
    m_field8.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float texels = m_field[i] >= kInf * 0.5f ? kRange : std::max(0.0f, std::sqrt(m_field[i]) - 0.5f);
        m_field[i] = std::min(texels, kRange) * texel;
        m_field8[i] = std::uint8_t(std::lround(std::min(texels / kRange, 1.0f) * 255.0f));
    }
    ++m_rebuilds;
}

ShaderId Lights2D::Material(int count) {
    if (m_materials[count].IsValid()) { return m_materials[count]; }
    m_materials[count] = m_renderer.CreateMaterial([count, steps = m_steps](MaterialContext& m) {
        const Expr p = m.World(), prm = m.Params();
        const Expr head = m.Texel(1, 0, 0), head2 = m.Texel(1, 0, 1); // ambient + range; texel size
        const Expr maxD = head.w(), texel = head2.x();
        auto field = [&](Expr qx, Expr qy) {
            const Expr uv = Combine((qx - prm.x()) * prm.z(), (prm.y() - qy) * prm.w(), 0.0f, 0.0f);
            return m.Texture(0, uv).x() * maxD;
        };
        const Expr px = p.x(), py = p.y();
        const Expr inside = Less(field(px, py), texel * 0.25f); // 1 inside an occluder: lit without shadow
        Expr total = Combine(head.x(), head.y(), head.z(), 0.0f);
        for (int i = 1; i <= count; ++i) {
            const Expr a = m.Texel(1, i, 0), c = m.Texel(1, i, 1); // (x, y, radius, softness: 0 = no shadow), (rgb * intensity)
            const Expr dx = a.x() - px, dy = a.y() - py;
            const Expr dist = Sqrt(dx * dx + dy * dy), inv = 1.0f / Max(dist, 1e-4f);
            const Expr dirX = dx * inv, dirY = dy * inv;
            const Expr fall = Saturate(1.0f - dist / Max(a.z(), 1e-4f));
            Expr shadow = Expr(1.0f), t = texel;
            for (int step = 0; step < steps; ++step) {
                const Expr d = field(px + dirX * t, py + dirY * t);
                shadow = Select(dist - t, Min(shadow, a.w() * d / t), shadow); // (only on the way to the light)
                t = t + Max(d, texel * 0.5f);
            }
            shadow = Saturate(shadow);
            shadow = Select(a.w(), shadow, Expr(1.0f));    // softness 0: no shadow
            shadow = Mix(shadow, Expr(1.0f), inside);
            total = total + Combine(c.x(), c.y(), c.z(), 0.0f) * (fall * fall * shadow);
        }
        return Combine(total.x(), total.y(), total.z(), 1.0f);
    });
    return m_materials[count];
}

void Lights2D::Draw(std::int16_t layer) {
    // The view's world rectangle (the camera may be rotated: its corners' bounds).
    const Vec2 vp = m_renderer.ViewportPixels();
    const Camera2D& cam = m_renderer.GetCamera();
    Rect view{{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()}, {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()}};
    for (const Vec2 corner : {Vec2{0, 0}, Vec2{vp.x, 0}, Vec2{0, vp.y}, vp}) {
        const Vec2 w = cam.ScreenToWorld(corner, vp);
        view.min = {std::min(view.min.x, w.x), std::min(view.min.y, w.y)}, view.max = {std::max(view.max.x, w.x), std::max(view.max.y, w.y)};
    }
    const Vec2 viewCentre = (view.min + view.max) * 0.5f, viewExtent = view.max - view.min;
    // The lights that reach the view, brightest-nearest first, at most kMaxLights.
    auto reach = [&](const Light2D& l) {
        const float dx = std::max({view.min.x - l.position.x, 0.0f, l.position.x - view.max.x});
        const float dy = std::max({view.min.y - l.position.y, 0.0f, l.position.y - view.max.y});
        return dx * dx + dy * dy < l.radius * l.radius;
    };
    std::erase_if(m_lights, [&](const Light2D& l) { return !reach(l) || l.intensity <= 0.0f; });
    if (int(m_lights.size()) > kMaxLights) {
        auto score = [&](const Light2D& l) { const Vec2 d = l.position - viewCentre; return l.intensity * (l.color.r + l.color.g + l.color.b) / (1.0f + std::sqrt(d.x * d.x + d.y * d.y) / l.radius); };
        std::partial_sort(m_lights.begin(), m_lights.begin() + kMaxLights, m_lights.end(), [&](const Light2D& a, const Light2D& b) { return score(a) > score(b); });
        m_lights.resize(kMaxLights);
    }
    float pad = 0.0f;
    for (const Light2D& l : m_lights) { if (l.shadows) { pad = std::max(pad, l.radius); } }
    pad = std::min(pad, std::max(viewExtent.x, viewExtent.y)); // (shadows from beyond one more view away: not kept)
    // The field's rectangle, snapped to its texels so that a moving camera does not make the shadows crawl.
    const float texel = (std::max(viewExtent.x, viewExtent.y) + 2.0f * pad) / float(m_fieldSize);
    Rect rect{view.min - Vec2{pad, pad}, view.max + Vec2{pad, pad}};
    rect.min = {std::floor(rect.min.x / texel) * texel, std::floor(rect.min.y / texel) * texel};
    rect.max = {std::ceil(rect.max.x / texel) * texel, std::ceil(rect.max.y / texel) * texel};
    std::uint64_t hash = 1469598103934665603ull;
    hash = Fnv(hash, &rect, sizeof rect), hash = Fnv(hash, &texel, sizeof texel);
    for (const Occluder& o : m_occluders) {
        hash = Fnv(hash, &o.kind, sizeof o.kind), hash = Fnv(hash, &o.center, sizeof o.center), hash = Fnv(hash, &o.size, sizeof o.size);
        hash = Fnv(hash, &o.rotation, sizeof o.rotation), hash = Fnv(hash, &o.count, sizeof o.count);
    }
    if (!m_points.empty()) { hash = Fnv(hash, m_points.data(), m_points.size() * sizeof(Vec2)); }
    if (hash != m_lastHash || m_field.empty()) {
        m_lastHash = hash;
        BuildField(rect, texel);
        TextureDesc d;
        d.width = m_width, d.height = m_height, d.format = PixelFormat::R8, d.filter = TextureFilter::Linear, d.wrap = TextureWrap::Clamp, d.srgb = false;
        if (!m_fieldTexture.IsValid() || m_fieldTexW != m_width || m_fieldTexH != m_height) {
            if (m_fieldTexture.IsValid()) { m_renderer.DestroyTexture(m_fieldTexture); }
            m_fieldTexture = m_renderer.CreateTexture(d, m_field8.data());
            m_fieldTexW = m_width, m_fieldTexH = m_height;
        } else {
            m_renderer.UpdateTexture(m_fieldTexture, d, m_field8.data());
        }
    }
    // The lights' table: texel (0, 0) ambient + range, (0, 1) texel size; (i, 0) position, radius, softness and
    // (i, 1) colour x intensity for light i = 1..n.
    const float fieldTexel = (m_rect.max.x - m_rect.min.x) / float(std::max(m_width, 1));
    float table[(kMaxLights + 1) * 2 * 4] = {};
    auto set = [&](int x, int y, float a, float b, float c, float e) { float* t = &table[(std::size_t(y) * (kMaxLights + 1) + std::size_t(x)) * 4]; t[0] = a, t[1] = b, t[2] = c, t[3] = e; };
    set(0, 0, m_ambient.r, m_ambient.g, m_ambient.b, m_maxDistance);
    set(0, 1, fieldTexel, 0, 0, 0);
    for (std::size_t i = 0; i < m_lights.size(); ++i) {
        const Light2D& l = m_lights[i];
        set(int(i) + 1, 0, l.position.x, l.position.y, l.radius, l.shadows ? std::max(l.softness, 0.01f) : 0.0f);
        set(int(i) + 1, 1, l.color.r * l.intensity, l.color.g * l.intensity, l.color.b * l.intensity, 0);
    }
    TextureDesc ld;
    ld.width = kMaxLights + 1, ld.height = 2, ld.format = PixelFormat::RGBA16F, ld.filter = TextureFilter::Nearest, ld.srgb = false;
    if (!m_lightTexture.IsValid()) { m_lightTexture = m_renderer.CreateTexture(ld, table); }
    else { m_renderer.UpdateTexture(m_lightTexture, ld, table); }

    MaterialDraw draw;
    draw.material = Material(int(m_lights.size()));
    draw.texture0 = m_fieldTexture, draw.texture1 = m_lightTexture;
    draw.center = viewCentre, draw.size = viewExtent * 1.02f; // (a hair over: no unlit seam at the view's edge)
    draw.params[0] = m_rect.min.x, draw.params[1] = m_rect.max.y;
    draw.params[2] = 1.0f / std::max(m_rect.max.x - m_rect.min.x, 1e-6f), draw.params[3] = 1.0f / std::max(m_rect.max.y - m_rect.min.y, 1e-6f);
    draw.layer = layer, draw.space = DrawSpace::World;
    m_renderer.SetBlendMode(BlendMode::Multiply);
    m_renderer.DrawMaterial(draw);
    m_renderer.SetBlendMode(BlendMode::Alpha);
    m_lights.clear(), m_occluders.clear(), m_points.clear();
}

} // namespace macro
