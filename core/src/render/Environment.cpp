#include "macro/core/render/Environment.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {
namespace {


float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

/// Box-filtered resize of an RGBA float picture (each output texel averages the source texels it covers).
std::vector<float> Resize(std::span<const float> src, int sw, int sh, int dw, int dh) {
    std::vector<float> out(std::size_t(dw) * std::size_t(dh) * 4, 0.0f);
    for (int y = 0; y < dh; ++y) {
        const int y0 = y * sh / dh, y1 = std::max(y0 + 1, (y + 1) * sh / dh);
        for (int x = 0; x < dw; ++x) {
            const int x0 = x * sw / dw, x1 = std::max(x0 + 1, (x + 1) * sw / dw);
            float acc[4] = {0, 0, 0, 0};
            for (int yy = y0; yy < y1; ++yy) {
                for (int xx = x0; xx < x1; ++xx) {
                    const float* p = &src[(std::size_t(yy) * std::size_t(sw) + std::size_t(xx)) * 4];
                    for (int c = 0; c < 4; ++c) { acc[c] += p[c]; }
                }
            }
            const float n = 1.0f / float((y1 - y0) * (x1 - x0));
            float* o = &out[(std::size_t(y) * std::size_t(dw) + std::size_t(x)) * 4];
            for (int c = 0; c < 4; ++c) { o[c] = acc[c] * n; }
        }
    }
    return out;
}

/// One prefiltered level from the previous (sharper) one: each output direction gathers the source texels near it,
/// weighted by a Phong lobe of exponent `p` (the roughness step's extra blur) and their solid angle.
std::vector<float> Prefilter(const std::vector<float>& src, int sw, int sh, int dw, int dh, float p) {
    std::vector<float> out(std::size_t(dw) * std::size_t(dh) * 4, 0.0f);
    const float texel = kPi / float(sh);
    const float sigma = std::sqrt(1.0f / std::max(p, 1e-3f)); // lobe width (radians), roughly
    const int rows = std::clamp(int(std::ceil(3.0f * sigma / texel)), 1, sh / 2);
    std::vector<Vec3> dirs(std::size_t(sw) * std::size_t(sh));
    std::vector<float> area(static_cast<std::size_t>(sh));
    for (int y = 0; y < sh; ++y) {
        area[std::size_t(y)] = std::sin((float(y) + 0.5f) / float(sh) * kPi);
        for (int x = 0; x < sw; ++x) { dirs[std::size_t(y) * std::size_t(sw) + std::size_t(x)] = EquirectDirection({(float(x) + 0.5f) / float(sw), (float(y) + 0.5f) / float(sh)}); }
    }
    for (int y = 0; y < dh; ++y) {
        const float v = (float(y) + 0.5f) / float(dh);
        const int cy = int(v * float(sh));
        const float s = std::max(std::sin(v * kPi), 1e-3f);
        const int cols = std::min(sw / 2, int(std::ceil(float(rows) / s)));
        for (int x = 0; x < dw; ++x) {
            const float u = (float(x) + 0.5f) / float(dw);
            const Vec3 n = EquirectDirection({u, v});
            const int cx = int(u * float(sw));
            float acc[4] = {0, 0, 0, 0}, total = 0.0f;
            for (int yy = std::max(cy - rows, 0); yy <= std::min(cy + rows, sh - 1); ++yy) {
                for (int dx = -cols; dx <= cols; ++dx) {
                    const int xx = ((cx + dx) % sw + sw) % sw;
                    const std::size_t i = std::size_t(yy) * std::size_t(sw) + std::size_t(xx);
                    const float d = Dot(n, dirs[i]);
                    if (d <= 0.0f) { continue; }
                    const float w = std::pow(d, p) * area[std::size_t(yy)];
                    for (int c = 0; c < 4; ++c) { acc[c] += src[i * 4 + std::size_t(c)] * w; }
                    total += w;
                }
            }
            float* o = &out[(std::size_t(y) * std::size_t(dw) + std::size_t(x)) * 4];
            for (int c = 0; c < 4; ++c) { o[c] = total > 0 ? acc[c] / total : 0.0f; }
        }
    }
    return out;
}

float PhongExponent(float roughness) { // GGX alpha = r^2 -> Phong n ~ 2 / alpha^2 - 2
    const float a = std::max(roughness * roughness, 1e-3f);
    return std::max(2.0f / (a * a) - 2.0f, 0.5f);
}

} // namespace

Vec2 EquirectUv(Vec3 d) { return {0.5f + std::atan2(d.x, -d.z) / kTau, std::acos(std::clamp(d.y, -1.0f, 1.0f)) / kPi}; }

Vec3 EquirectDirection(Vec2 uv) {
    const float phi = (uv.x - 0.5f) * kTau, theta = uv.y * kPi;
    return {std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)};
}

EnvironmentBake BakeEnvironment(std::span<const float> rgba, int width, int height, int maxBackgroundWidth) {
    EnvironmentBake b;
    if (width < 2 || height < 1 || rgba.size() < std::size_t(width) * std::size_t(height) * 4) { return b; }
    if (width > maxBackgroundWidth) {
        b.width = maxBackgroundWidth, b.height = std::max(1, height * maxBackgroundWidth / width);
        b.background = Resize(rgba, width, height, b.width, b.height);
    } else {
        b.width = width, b.height = height, b.background.assign(rgba.begin(), rgba.begin() + std::ptrdiff_t(std::size_t(width) * std::size_t(height) * 4));
    }
    // Reflection atlas: 256 x 128 at roughness 0, halving to 8 x 4 at roughness 1 (6 levels).
    const int base = 256;
    b.atlasWidth = base, b.levels = 6;
    for (int i = 0; i < b.levels; ++i) { b.atlasHeight += (base >> i) / 2; }
    b.atlas.assign(std::size_t(b.atlasWidth) * std::size_t(b.atlasHeight) * 4, 0.0f);
    std::vector<float> level = Resize(b.background, b.width, b.height, base, base / 2);
    int top = 0;
    float previousVariance = 0.0f;
    for (int i = 0; i < b.levels; ++i) {
        const int w = base >> i, h = w / 2;
        if (i > 0) {
            const float r = float(i) / float(b.levels - 1);
            const float variance = 1.0f / PhongExponent(r); // lobes add up like variances
            const float extra = std::max(variance - previousVariance, 1e-5f);
            level = Prefilter(level, w * 2, h * 2, w, h, 1.0f / extra);
            previousVariance = variance;
        }
        for (int y = 0; y < h; ++y) {
            std::copy_n(&level[std::size_t(y) * std::size_t(w) * 4], std::size_t(w) * 4, &b.atlas[(std::size_t(top + y) * std::size_t(b.atlasWidth)) * 4]);
        }
        top += h;
    }
    b.smallWidth = 64, b.smallHeight = 32;
    b.small = Resize(b.background, b.width, b.height, b.smallWidth, b.smallHeight);
    return b;
}

std::array<Vec3, 9> ProjectIrradiance(const EnvironmentBake& b, float yaw) {
    std::array<Vec3, 9> sh{};
    if (b.small.empty()) { return sh; }
    const float c = std::cos(yaw), s = std::sin(yaw);
    const float dOmega = (kTau / float(b.smallWidth)) * (kPi / float(b.smallHeight));
    for (int y = 0; y < b.smallHeight; ++y) {
        for (int x = 0; x < b.smallWidth; ++x) {
            const Vec3 d0 = EquirectDirection({(float(x) + 0.5f) / float(b.smallWidth), (float(y) + 0.5f) / float(b.smallHeight)});
            const Vec3 d{d0.x * c + d0.z * s, d0.y, -d0.x * s + d0.z * c}; // the sky turned by yaw: this texel now lies at d
            const float* p = &b.small[(std::size_t(y) * std::size_t(b.smallWidth) + std::size_t(x)) * 4];
            const Vec3 L{p[0], p[1], p[2]};
            const float w = dOmega * std::sin((float(y) + 0.5f) / float(b.smallHeight) * kPi);
            const float basis[9] = {0.282095f, 0.488603f * d.y, 0.488603f * d.z, 0.488603f * d.x, 1.092548f * d.x * d.y,
                                    1.092548f * d.y * d.z, 0.315392f * (3.0f * d.z * d.z - 1.0f), 1.092548f * d.x * d.z, 0.546274f * (d.x * d.x - d.y * d.y)};
            for (int i = 0; i < 9; ++i) { sh[std::size_t(i)] += L * (basis[i] * w); }
        }
    }
    // Cosine convolution (pi, 2pi/3, pi/4 per band), then / pi: the radiance a white Lambert surface reflects.
    const float band[9] = {1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f};
    for (int i = 0; i < 9; ++i) { sh[std::size_t(i)] = sh[std::size_t(i)] * band[i]; }
    return sh;
}

Vec3 EvaluateSh(const std::array<Vec3, 9>& sh, Vec3 d) {
    const float basis[9] = {0.282095f, 0.488603f * d.y, 0.488603f * d.z, 0.488603f * d.x, 1.092548f * d.x * d.y,
                            1.092548f * d.y * d.z, 0.315392f * (3.0f * d.z * d.z - 1.0f), 1.092548f * d.x * d.z, 0.546274f * (d.x * d.x - d.y * d.y)};
    Vec3 r{};
    for (int i = 0; i < 9; ++i) { r += sh[std::size_t(i)] * basis[i]; }
    return {std::max(r.x, 0.0f), std::max(r.y, 0.0f), std::max(r.z, 0.0f)};
}

std::vector<float> EquirectFromCubemap(const std::array<std::span<const float>, 6>& faces, int faceSize, int width) {
    const int height = std::max(width / 2, 1);
    std::vector<float> out(std::size_t(width) * std::size_t(height) * 4, 0.0f);
    for (const auto& f : faces) { if (f.size() < std::size_t(faceSize) * std::size_t(faceSize) * 4) { return out; } }
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const Vec3 d = EquirectDirection({(float(x) + 0.5f) / float(width), (float(y) + 0.5f) / float(height)});
            const float ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
            int face;
            float sc, tc, ma;
            // The cubemap face selection of the GL / Vulkan specs (s, t from -1 to 1, t down the face).
            if (ax >= ay && ax >= az) { face = d.x > 0 ? 0 : 1, ma = ax, sc = d.x > 0 ? -d.z : d.z, tc = -d.y; }
            else if (ay >= az) { face = d.y > 0 ? 2 : 3, ma = ay, sc = d.x, tc = d.y > 0 ? d.z : -d.z; }
            else { face = d.z > 0 ? 4 : 5, ma = az, sc = d.z > 0 ? d.x : -d.x, tc = -d.y; }
            const float s = (sc / ma + 1.0f) * 0.5f, t = (tc / ma + 1.0f) * 0.5f;
            const int fx = std::clamp(int(s * float(faceSize)), 0, faceSize - 1), fy = std::clamp(int(t * float(faceSize)), 0, faceSize - 1);
            const float* p = &faces[std::size_t(face)][(std::size_t(fy) * std::size_t(faceSize) + std::size_t(fx)) * 4];
            std::copy_n(p, 4, &out[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4]);
        }
    }
    return out;
}

std::vector<float> GradientSky(Color zenith, Color horizon, Color ground, int width, Vec3 sunDirection, float sunIntensity) {
    const int height = std::max(width / 2, 1);
    std::vector<float> out(std::size_t(width) * std::size_t(height) * 4);
    auto lin = [](Color c) { return Vec3{SrgbToLinear(c.r), SrgbToLinear(c.g), SrgbToLinear(c.b)}; };
    const Vec3 z = lin(zenith), h = lin(horizon), g = lin(ground);
    const bool sun = sunDirection.LengthSquared() > 0;
    const Vec3 sd = sun ? sunDirection.Normalized() : Vec3{};
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const Vec3 d = EquirectDirection({(float(x) + 0.5f) / float(width), (float(y) + 0.5f) / float(height)});
            Vec3 c = d.y >= 0 ? h + (z - h) * std::pow(d.y, 0.5f) : h + (g - h) * std::min(-d.y * 4.0f, 1.0f);
            if (sun) {
                const float a = Dot(d, sd);
                c += Vec3{1.0f, 0.95f, 0.85f} * (sunIntensity * std::pow(std::max(a, 0.0f), 2000.0f) + 0.3f * std::pow(std::max(a, 0.0f), 16.0f));
            }
            float* o = &out[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4];
            o[0] = c.x, o[1] = c.y, o[2] = c.z, o[3] = 1.0f;
        }
    }
    return out;
}

std::vector<float> LinearFromSrgb(const ImageRgba8& image) {
    float table[256];
    for (int i = 0; i < 256; ++i) { table[i] = SrgbToLinear(float(i) / 255.0f); }
    std::vector<float> out(image.rgba.size());
    for (std::size_t i = 0; i < image.rgba.size(); ++i) { out[i] = (i % 4 == 3) ? float(image.rgba[i]) / 255.0f : table[image.rgba[i]]; }
    return out;
}

// ---------------------------------------------------------------------------------------------------- SkyManager

SkyManager::~SkyManager() {
    for (Sky& s : m_skies) { Release(s); }
}

SkyManager::Sky* SkyManager::Find(const std::string& name) {
    for (Sky& s : m_skies) { if (s.name == name) { return &s; } }
    return nullptr;
}

void SkyManager::Release(Sky& s) {
    if (s.background.IsValid()) { m_renderer.DestroyTexture(s.background), s.background = {}; }
    if (s.reflections.IsValid()) { m_renderer.DestroyTexture(s.reflections), s.reflections = {}; }
}

void SkyManager::Upload(Sky& s) {
    TextureDesc d;
    d.format = PixelFormat::RGBA16F, d.filter = TextureFilter::Linear, d.wrap = TextureWrap::Repeat, d.srgb = false;
    d.width = s.bake.width, d.height = s.bake.height;
    s.background = m_renderer.CreateTexture(d, s.bake.background.data());
    d.width = s.bake.atlasWidth, d.height = s.bake.atlasHeight, d.wrap = TextureWrap::Clamp;
    s.reflections = m_renderer.CreateTexture(d, s.bake.atlas.data());
    s.bake.background.clear(), s.bake.background.shrink_to_fit(); // (on the GPU now; the small copy stays for lighting)
    s.bake.atlas.clear(), s.bake.atlas.shrink_to_fit();
}

void SkyManager::RefreshSh(Sky& s) {
    if (s.atmosphere || s.shRotation == m_rotation) { return; }
    s.sh = ProjectIrradiance(s.bake, m_rotation), s.shRotation = m_rotation;
}

bool SkyManager::AddEquirect(const std::string& name, std::span<const float> rgba, int width, int height) {
    EnvironmentBake bake = BakeEnvironment(rgba, width, height);
    if (bake.background.empty()) { return false; }
    Remove(name);
    Sky& s = m_skies.emplace_back();
    s.name = name, s.bake = std::move(bake);
    Upload(s);
    m_shDirty = true;
    return true;
}

bool SkyManager::AddImage(const std::string& name, const ImageRgba8& image) {
    const std::vector<float> lin = LinearFromSrgb(image);
    return AddEquirect(name, lin, image.width, image.height);
}

bool SkyManager::AddFile(const std::string& name, std::span<const std::byte> file, const IMediaCodecs& codecs, std::string* error) {
    const auto image = codecs.DecodeImageHdr(file, error);
    return image && AddEquirect(name, image->rgba, image->width, image->height);
}

bool SkyManager::AddCubemap(const std::string& name, const std::array<std::span<const float>, 6>& faces, int faceSize) {
    const int width = std::clamp(faceSize * 4, 64, 4096);
    const std::vector<float> eq = EquirectFromCubemap(faces, faceSize, width);
    return AddEquirect(name, eq, width, width / 2);
}

void SkyManager::AddGradient(const std::string& name, Color zenith, Color horizon, Color ground, Vec3 sunDirection) {
    const std::vector<float> eq = GradientSky(zenith, horizon, ground, 512, sunDirection);
    AddEquirect(name, eq, 512, 256);
}

void SkyManager::AddAtmosphere(const std::string& name, const View3D::Atmosphere& atmosphere) {
    Remove(name);
    Sky& s = m_skies.emplace_back();
    s.name = name, s.atmosphere = true, s.atmosphereSettings = atmosphere;
    s.atmosphereSettings.enabled = true;
}

void SkyManager::Remove(const std::string& name) {
    for (std::size_t i = 0; i < m_skies.size(); ++i) {
        if (m_skies[i].name != name) { continue; }
        Release(m_skies[i]);
        m_skies.erase(m_skies.begin() + std::ptrdiff_t(i));
        if (m_current == name) { m_current.clear(); }
        if (m_previous == name) { m_previous.clear(), m_fade = 1.0f; }
        return;
    }
}

std::vector<std::string> SkyManager::Names() const {
    std::vector<std::string> names;
    for (const Sky& s : m_skies) { names.push_back(s.name); }
    return names;
}

bool SkyManager::Show(const std::string& name, float fadeSeconds) {
    Sky* next = Find(name);
    if (!next) { return false; }
    if (name == m_current) { return true; }
    const Sky* now = Find(m_current);
    const bool fade = fadeSeconds > 0.0f && now && !now->atmosphere && !next->atmosphere;
    m_previous = fade ? m_current : std::string();
    m_current = name;
    m_fade = fade ? 0.0f : 1.0f, m_fadeTime = std::max(fadeSeconds, 1e-3f);
    m_shDirty = true;
    return true;
}

void SkyManager::Update(float dt) {
    if (m_fade < 1.0f) {
        m_fade = std::min(m_fade + dt / m_fadeTime, 1.0f), m_shDirty = true;
        if (m_fade >= 1.0f) { m_previous.clear(); }
    }
}

void SkyManager::Apply() {
    Sky* cur = Find(m_current);
    if (!cur) { return; }
    if (cur->atmosphere) {
        View3D::Atmosphere a = cur->atmosphereSettings;
        a.ambient = true;
        m_renderer.SetAtmosphere(a);
        return;
    }
    Sky* prev = m_fade < 1.0f ? Find(m_previous) : nullptr;
    if (m_shDirty || cur->shRotation != m_rotation || (prev && prev->shRotation != m_rotation)) {
        RefreshSh(*cur);
        if (prev) { RefreshSh(*prev); }
        const float t = prev ? m_fade : 1.0f;
        for (int i = 0; i < 9; ++i) { m_sh[std::size_t(i)] = prev ? prev->sh[std::size_t(i)] * (1.0f - t) + cur->sh[std::size_t(i)] * t : cur->sh[std::size_t(i)]; }
        m_shDirty = false;
    }
    View3D::Environment e;
    e.enabled = true, e.levels = cur->bake.levels, e.intensity = m_intensity, e.rotation = m_rotation, e.drawBackground = m_background;
    // While fading: draw the previous sky with the new one showing through by m_fade.
    const Sky& first = prev ? *prev : *cur;
    e.background = first.background, e.reflections = first.reflections;
    if (prev) { e.nextBackground = cur->background, e.nextReflections = cur->reflections, e.blend = m_fade; }
    for (int i = 0; i < 9; ++i) {
        const Vec3 c = m_sh[std::size_t(i)] * m_intensity;
        e.irradiance[i][0] = c.x, e.irradiance[i][1] = c.y, e.irradiance[i][2] = c.z;
    }
    m_renderer.SetEnvironment(e);
    // Renderers without image lighting: the hemisphere colours from the irradiance (sRGB-ish: Color is gamma here).
    auto colour = [](Vec3 v) { return Color{std::pow(std::min(v.x, 1.0f), 1.0f / 2.2f), std::pow(std::min(v.y, 1.0f), 1.0f / 2.2f), std::pow(std::min(v.z, 1.0f), 1.0f / 2.2f), 1.0f}; };
    m_renderer.SetAmbient(colour(EvaluateSh(m_sh, {0, 1, 0}) * m_intensity), colour(EvaluateSh(m_sh, {0, -1, 0}) * m_intensity));
}

} // namespace macro
