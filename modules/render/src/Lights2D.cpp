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
    if (m_texture.IsValid()) { m_renderer.DestroyTexture(m_texture); }
    for (TextureId t : {m_giField, m_giEmission, m_giOutput}) { if (t.IsValid()) { m_renderer.DestroyTexture(t); } }
    if (m_giMaterial.IsValid()) { m_renderer.DestroyMaterial(m_giMaterial); }
    for (auto& set : m_materials) { for (ShaderId m : set) { if (m.IsValid()) { m_renderer.DestroyMaterial(m); } } }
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

// The packed texture (RGBA8, data): rows 0-2 the header, then the field (distance in R, rows top first).
//   (0, 0): texture width, height (16 bits each: RG, BA)       (0, 1): ambient RGB   (0, 2): light scale (RG, 16 bits / 256)
//   (i, 0): light i's x, y over the field ((v + 1) / 3: off the field too)   (i, 1): radius / (4 x long side) (RG),
//   softness / 64 (B: 0 = no shadow), height / (4 x long side) (A, 8 bits)   (i, 2): colour x intensity / scale
// Params of both draws: field left, field top, texel size (world), rotation (sprites).
constexpr int kHeaderRows = 3;

ShaderId Lights2D::Material(int count, bool sprite) {
    ShaderId& slot = m_materials[sprite ? 1 : 0][count];
    if (slot.IsValid()) { return slot; }
    slot = m_renderer.CreateMaterial([count, sprite, steps = m_steps](MaterialContext& m) {
        const int table = sprite ? 2 : 0; // (the overlay reads it as input 0, the sprites as input 2)
        const Expr p = m.World(), prm = m.Params();
        auto u16 = [](Expr hi, Expr lo) { return (hi * (255.0f * 256.0f) + lo * 255.0f) * (1.0f / 65535.0f); };
        const Expr h0 = m.Texel(table, 0, 0), h1 = m.Texel(table, 0, 1), h2 = m.Texel(table, 0, 2);
        const Expr texW = u16(h0.x(), h0.y()) * 65535.0f, texH = u16(h0.z(), h0.w()) * 65535.0f;
        const Expr texel = prm.z();
        const Expr fieldW = texel * texW, fieldH = texel * (texH - float(kHeaderRows)), longSide = Max(fieldW, fieldH);
        const Expr maxD = texel * 32.0f, lightScale = u16(h2.x(), h2.y()) * 256.0f;
        auto field = [&](Expr qx, Expr qy) {
            const Expr row = Max((prm.y() - qy) / texel + float(kHeaderRows), Expr(float(kHeaderRows) + 0.5f));
            const Expr uv = Combine((qx - prm.x()) / texel / texW, row / texH, 0.0f, 0.0f);
            return m.Texture(table, uv).x() * maxD;
        };
        const Expr px = p.x(), py = p.y();
        const Expr inside = Less(field(px, py), texel * 0.25f);
        Expr normal = Expr(0.0f), base = Expr(1.0f);
        if (sprite) { // the normal map, turned with the sprite
            base = m.Texture(0, m.Uv()) * m.Colour();
            const Expr nm = m.Texture(1, m.Uv()) * 2.0f - 1.0f;
            const Expr c = Cos(prm.w()), s = Sin(prm.w());
            normal = Combine(nm.x() * c - nm.y() * s, nm.x() * s + nm.y() * c, nm.z(), 0.0f);
        }
        Expr total = Combine(h1.x(), h1.y(), h1.z(), 0.0f);
        for (int i = 1; i <= count; ++i) {
            const Expr a = m.Texel(table, i, 0), b = m.Texel(table, i, 1), c = m.Texel(table, i, 2);
            const Expr lx = prm.x() + (u16(a.x(), a.y()) * 3.0f - 1.0f) * fieldW, ly = prm.y() - (u16(a.z(), a.w()) * 3.0f - 1.0f) * fieldH;
            const Expr radius = u16(b.x(), b.y()) * 4.0f * longSide, softness = b.z() * 64.0f;
            const Expr dx = lx - px, dy = ly - py;
            const Expr dist = Sqrt(dx * dx + dy * dy), inv = 1.0f / Max(dist, 1e-4f);
            const Expr dirX = dx * inv, dirY = dy * inv;
            const Expr fall = Saturate(1.0f - dist / Max(radius, 1e-4f));
            Expr shadow = Expr(1.0f), t = texel;
            for (int step = 0; step < steps; ++step) {
                const Expr d = field(px + dirX * t, py + dirY * t);
                shadow = Select(dist - t, Min(shadow, softness * d / t), shadow);
                t = t + Max(d, texel * 0.5f);
            }
            shadow = Select(softness, Saturate(shadow), Expr(1.0f));
            if (!sprite) { shadow = Mix(shadow, Expr(1.0f), inside); }
            Expr facing = Expr(1.0f);
            if (sprite) {
                const Expr hz = Select(b.w(), b.w() * 4.0f * longSide, radius * 0.25f);
                const Expr l3 = Sqrt(dx * dx + dy * dy + hz * hz);
                facing = Saturate((normal.x() * dx + normal.y() * dy + normal.z() * hz) / Max(l3, 1e-4f));
            }
            total = total + Combine(c.x(), c.y(), c.z(), 0.0f) * (lightScale * fall * fall * shadow * facing);
        }
        if (sprite) { return Combine(base.x() * total.x(), base.y() * total.y(), base.z() * total.z(), base.w()); }
        return Combine(total.x(), total.y(), total.z(), 1.0f);
    });
    return slot;
}

void Lights2D::DrawGlobalIllumination(std::int16_t layer, Vec2 viewCentre, Vec2 viewExtent, float fieldTexel) {
    // The field of every surface (occluders + the lights' discs, built above) and what they give off.
    const int W = m_width, H = m_height;
    m_emission.assign(std::size_t(W) * std::size_t(H) * 4, 0.0f);
    for (const Light2D& l : m_lights) {
        const float r = std::max(l.size, 1e-3f);
        const int x0 = std::max(0, int((l.position.x - r - m_rect.min.x) / fieldTexel)), x1 = std::min(W - 1, int((l.position.x + r - m_rect.min.x) / fieldTexel));
        const int y0 = std::max(0, int((m_rect.max.y - l.position.y - r) / fieldTexel)), y1 = std::min(H - 1, int((m_rect.max.y - l.position.y + r) / fieldTexel));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float wx = m_rect.min.x + (float(x) + 0.5f) * fieldTexel - l.position.x, wy = m_rect.max.y - (float(y) + 0.5f) * fieldTexel - l.position.y;
                if (wx * wx + wy * wy > (r + fieldTexel) * (r + fieldTexel)) { continue; } // (a texel's margin: tiny discs still glow)
                float* e = &m_emission[(std::size_t(y) * std::size_t(W) + std::size_t(x)) * 4];
                e[0] += l.color.r * l.intensity, e[1] += l.color.g * l.intensity, e[2] += l.color.b * l.intensity, e[3] = 1.0f;
            }
        }
    }
    int cascades = 1; // until the cascades' reach ((4^n - 1) / 3 texels) spans the field's diagonal
    const float diagonal = std::sqrt(float(W) * float(W) + float(H) * float(H));
    while (cascades < 8 && (std::pow(4.0f, float(cascades)) - 1.0f) / 3.0f < diagonal) { ++cascades; }
    const int step = 1 << cascades;
    const int PW = (W + step - 1) / step * step, PH = (H + step - 1) / step * step;
    TextureDesc fd;
    fd.width = W, fd.height = H, fd.format = PixelFormat::R8, fd.filter = TextureFilter::Linear, fd.srgb = false;
    TextureDesc ed = fd;
    ed.format = PixelFormat::RGBA16F, ed.filter = TextureFilter::Nearest;
    if (m_giW != W || m_giH != H) {
        for (TextureId* t : {&m_giField, &m_giEmission}) { if (t->IsValid()) { m_renderer.DestroyTexture(*t); } }
        m_giField = m_renderer.CreateTexture(fd, m_field8.data()), m_giEmission = m_renderer.CreateTexture(ed, m_emission.data());
        m_giW = W, m_giH = H;
    } else {
        m_renderer.UpdateTexture(m_giField, fd, m_field8.data()), m_renderer.UpdateTexture(m_giEmission, ed, m_emission.data());
    }
    if (m_giOutW != PW / 2 || m_giOutH != PH / 2) {
        if (m_giOutput.IsValid()) { m_renderer.DestroyTexture(m_giOutput); }
        TextureDesc od;
        od.width = PW / 2, od.height = PH / 2, od.format = PixelFormat::RGBA16F, od.filter = TextureFilter::Linear, od.srgb = false;
        const std::vector<float> black(std::size_t(od.width) * std::size_t(od.height) * 4, 0.0f);
        m_giOutput = m_renderer.CreateTexture(od, black.data());
        m_giOutW = PW / 2, m_giOutH = PH / 2;
    }
    Radiance2DJob job;
    job.field = m_giField, job.emission = m_giEmission, job.output = m_giOutput;
    job.width = W, job.height = H, job.paddedWidth = PW, job.paddedHeight = PH, job.cascades = cascades, job.range = 32.0f;
    m_renderer.ComputeRadiance2D(job);
    if (!m_giMaterial.IsValid()) { // ambient (the draw's colour) + the irradiance at this point; multiplies the frame below
        m_giMaterial = m_renderer.CreateMaterial([](MaterialContext& m) {
            const Expr p = m.World(), prm = m.Params();
            const Expr packed = prm.w(), pw = Floor(packed / 2048.0f), ph = packed - pw * 2048.0f;
            // bilinear over the probes, leaving out the ones inside surfaces (alpha 0)
            const Expr tx = (p.x() - prm.x()) / prm.z() * 0.5f - 0.5f, ty = (prm.y() - p.y()) / prm.z() * 0.5f - 0.5f;
            const Expr x0 = Floor(tx), y0 = Floor(ty), fx = tx - x0, fy = ty - y0;
            Expr e = Expr(0.0f), weight = Expr(1e-4f);
            for (int j = 0; j < 4; ++j) {
                const Expr qx = Clamp(x0 + float(j & 1), Expr(0.0f), pw * 0.5f - 1.0f), qy = Clamp(y0 + float(j >> 1), Expr(0.0f), ph * 0.5f - 1.0f);
                const Expr t = m.Kernel().Texel(0, Combine(qx, qy, 0.0f, 0.0f));
                const Expr w = ((j & 1) ? fx : 1.0f - fx) * ((j >> 1) ? fy : 1.0f - fy) * t.w() + 1e-5f * t.w();
                e = e + t * w, weight = weight + w;
            }
            e = e / weight;
            const Expr a = m.Colour();
            return Combine(a.x() + e.x(), a.y() + e.y(), a.z() + e.z(), 1.0f);
        });
    }
    MaterialDraw draw;
    draw.material = m_giMaterial, draw.texture0 = m_giOutput, draw.color = m_ambient;
    draw.center = viewCentre, draw.size = viewExtent * 1.02f;
    draw.params[0] = m_rect.min.x, draw.params[1] = m_rect.max.y, draw.params[2] = fieldTexel, draw.params[3] = float(PW) * 2048.0f + float(PH);
    draw.layer = layer, draw.space = DrawSpace::World;
    m_renderer.SetBlendMode(BlendMode::Multiply);
    m_renderer.DrawMaterial(draw);
    m_renderer.SetBlendMode(BlendMode::Alpha);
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
    const bool gi = GlobalIllumination();
    const std::size_t realOccluders = m_occluders.size();
    if (gi) { // light from up to half a view beyond the edges; the lights are surfaces too (glowing discs)
        pad = 0.5f * std::max(viewExtent.x, viewExtent.y);
        for (const Light2D& l : m_lights) { AddCircle(l.position, std::max(l.size, 1e-3f)); }
    }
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
    }
    // The packed texture: header + light table rows, then the field (rebuilt above only when something moved).
    const int texW = std::max(m_width, kMaxLights + 1), texH = m_height + kHeaderRows;
    m_texels.assign(std::size_t(texW) * std::size_t(texH) * 4, 0);
    for (int y = 0; y < m_height; ++y) {
        for (int x = 0; x < m_width; ++x) { m_texels[((std::size_t(y) + kHeaderRows) * std::size_t(texW) + std::size_t(x)) * 4] = m_field8[std::size_t(y) * std::size_t(m_width) + std::size_t(x)]; }
    }
    auto put = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        std::uint8_t* t = &m_texels[(std::size_t(y) * std::size_t(texW) + std::size_t(x)) * 4];
        t[0] = r, t[1] = g, t[2] = b, t[3] = a;
    };
    auto q16 = [](float v) { const auto q = std::uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); return std::pair{std::uint8_t(q >> 8), std::uint8_t(q & 255u)}; };
    auto q8 = [](float v) { return std::uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    const float fieldTexel = (m_rect.max.x - m_rect.min.x) / float(std::max(m_width, 1));
    const float fieldW = m_rect.max.x - m_rect.min.x, fieldH = m_rect.max.y - m_rect.min.y, longSide = std::max(fieldW, fieldH);
    float scale = 1e-3f;
    for (const Light2D& l : m_lights) { scale = std::max({scale, l.color.r * l.intensity, l.color.g * l.intensity, l.color.b * l.intensity}); }
    scale = std::min(scale, 255.0f);
    {
        const auto [wh, wl] = q16(float(texW) / 65535.0f);
        const auto [hh, hl] = q16(float(texH) / 65535.0f);
        put(0, 0, wh, wl, hh, hl);
        put(0, 1, q8(m_ambient.r), q8(m_ambient.g), q8(m_ambient.b), 255);
        const auto [sh, sl] = q16(scale / 256.0f);
        put(0, 2, sh, sl, 0, 0);
    }
    for (std::size_t i = 0; i < m_lights.size(); ++i) {
        const Light2D& l = m_lights[i];
        const auto [xh, xl] = q16(((l.position.x - m_rect.min.x) / fieldW + 1.0f) / 3.0f);
        const auto [yh, yl] = q16(((m_rect.max.y - l.position.y) / fieldH + 1.0f) / 3.0f);
        const auto [rh, rl] = q16(l.radius / (4.0f * longSide));
        const int x = int(i) + 1;
        put(x, 0, xh, xl, yh, yl);
        put(x, 1, rh, rl, l.shadows ? std::max<std::uint8_t>(1, q8(l.softness / 64.0f)) : 0, q8(l.height / (4.0f * longSide)));
        put(x, 2, q8(l.color.r * l.intensity / scale), q8(l.color.g * l.intensity / scale), q8(l.color.b * l.intensity / scale), 255);
    }
    TextureDesc d;
    d.width = texW, d.height = texH, d.format = PixelFormat::RGBA8, d.filter = TextureFilter::Linear, d.wrap = TextureWrap::Clamp, d.srgb = false;
    if (!m_texture.IsValid() || m_texW != texW || m_texH != texH) {
        if (m_texture.IsValid()) { m_renderer.DestroyTexture(m_texture); }
        m_texture = m_renderer.CreateTexture(d, m_texels.data());
        m_texW = texW, m_texH = texH;
    } else {
        m_renderer.UpdateTexture(m_texture, d, m_texels.data());
    }
    if (gi) {
        DrawGlobalIllumination(layer, viewCentre, viewExtent, fieldTexel);
        m_occluders.resize(realOccluders);
    }
    const int count = int(m_lights.size());
    if (gi && m_lit.empty()) { m_lights.clear(), m_occluders.clear(), m_points.clear(); return; }
    MaterialDraw draw;
    draw.material = Material(count, false);
    draw.texture0 = m_texture;
    draw.center = viewCentre, draw.size = viewExtent * 1.02f; // (a hair over: no unlit seam at the view's edge)
    draw.params[0] = m_rect.min.x, draw.params[1] = m_rect.max.y, draw.params[2] = fieldTexel, draw.params[3] = 0.0f;
    draw.layer = layer, draw.space = DrawSpace::World;
    if (!gi) {
        m_renderer.SetBlendMode(BlendMode::Multiply);
        m_renderer.DrawMaterial(draw);
        m_renderer.SetBlendMode(BlendMode::Alpha);
    }
    for (const NormalMappedSprite2D& sp : m_lit) { // (same layer, after the light: not multiplied by it again)
        MaterialDraw ds;
        ds.material = Material(count, true);
        ds.texture0 = sp.texture, ds.texture1 = sp.normalMap, ds.texture2 = m_texture, ds.uv = sp.uv;
        ds.center = sp.center, ds.size = sp.size, ds.rotation = sp.rotation, ds.color = sp.tint;
        ds.params[0] = m_rect.min.x, ds.params[1] = m_rect.max.y, ds.params[2] = fieldTexel, ds.params[3] = sp.rotation;
        ds.layer = layer, ds.space = DrawSpace::World;
        m_renderer.DrawMaterial(ds);
    }
    m_lit.clear();
    m_lights.clear(), m_occluders.clear(), m_points.clear();
}

} // namespace macro
