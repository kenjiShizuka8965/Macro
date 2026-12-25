#include "macro/core/Accessibility.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro::access {
namespace {

float ToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float ToSrgb(float l) { l = std::clamp(l, 0.0f, 1.0f); return l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f; }

// Machado, Oliveira & Fernandes 2009, severity 1.0 (linear RGB)
constexpr Matrix3 kProtan = {0.152286f, 1.052583f, -0.204868f, 0.114503f, 0.786281f, 0.099216f, -0.003882f, -0.048116f, 1.051998f};
constexpr Matrix3 kDeutan = {0.367322f, 0.860646f, -0.227968f, 0.280085f, 0.672501f, 0.047413f, -0.011820f, 0.042940f, 0.968881f};
constexpr Matrix3 kTritan = {1.255528f, -0.076749f, -0.178779f, -0.078411f, 0.930809f, 0.147602f, 0.004733f, 0.691367f, 0.303900f};
constexpr Matrix3 kAchromat = {0.2126f, 0.7152f, 0.0722f, 0.2126f, 0.7152f, 0.0722f, 0.2126f, 0.7152f, 0.0722f};
constexpr Matrix3 kIdentity = {1, 0, 0, 0, 1, 0, 0, 0, 1};

Matrix3 Mul(const Matrix3& a, const Matrix3& b) {
    Matrix3 r{};
    for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) { for (int k = 0; k < 3; ++k) { r[std::size_t(i * 3 + j)] += a[std::size_t(i * 3 + k)] * b[std::size_t(k * 3 + j)]; } } }
    return r;
}
Color Apply(const Matrix3& m, Color c) {
    const float r = ToLinear(c.r), g = ToLinear(c.g), b = ToLinear(c.b);
    return {ToSrgb(m[0] * r + m[1] * g + m[2] * b), ToSrgb(m[3] * r + m[4] * g + m[5] * b), ToSrgb(m[6] * r + m[7] * g + m[8] * b), c.a};
}
void ApplyImage(const Matrix3& m, ImageRgba8& image) {
    std::array<float, 256> lin{};
    for (int i = 0; i < 256; ++i) { lin[std::size_t(i)] = ToLinear(float(i) / 255.0f); }
    for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        const float r = lin[image.rgba[i]], g = lin[image.rgba[i + 1]], b = lin[image.rgba[i + 2]];
        image.rgba[i] = std::uint8_t(ToSrgb(m[0] * r + m[1] * g + m[2] * b) * 255.0f + 0.5f);
        image.rgba[i + 1] = std::uint8_t(ToSrgb(m[3] * r + m[4] * g + m[5] * b) * 255.0f + 0.5f);
        image.rgba[i + 2] = std::uint8_t(ToSrgb(m[6] * r + m[7] * g + m[8] * b) * 255.0f + 0.5f);
    }
}

} // namespace

const char* ColorVisionName(ColorVision v) {
    static const char* kNames[] = {"normal", "protanopia", "deuteranopia", "tritanopia", "achromatopsia"};
    return kNames[int(v)];
}

Matrix3 SimulationMatrix(ColorVision v, float severity) {
    const Matrix3* full = v == ColorVision::Protan ? &kProtan : v == ColorVision::Deutan ? &kDeutan : v == ColorVision::Tritan ? &kTritan : v == ColorVision::Achromat ? &kAchromat : &kIdentity;
    const float s = std::clamp(severity, 0.0f, 1.0f);
    Matrix3 m{};
    for (std::size_t i = 0; i < 9; ++i) { m[i] = kIdentity[i] + ((*full)[i] - kIdentity[i]) * s; }
    return m;
}

Matrix3 CorrectionMatrix(ColorVision v, float severity) {
    if (v == ColorVision::Normal) { return kIdentity; }
    // corrected = c + shift * (c - sim c) = (I + shift (I - S)) c
    const Matrix3 s = SimulationMatrix(v, severity);
    Matrix3 lost{};
    for (std::size_t i = 0; i < 9; ++i) { lost[i] = kIdentity[i] - s[i]; }
    const Matrix3 shift = v == ColorVision::Tritan ? Matrix3{1, 0, 0.7f, 0, 1, 0.7f, 0, 0, 0}         // blue detail into red / green
                        : v == ColorVision::Achromat ? Matrix3{0, 0, 0, 0, 0, 0, 0, 0, 0}             // (no hue to recover)
                                                     : Matrix3{0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1};       // red-green detail into green / blue
    const Matrix3 add = Mul(shift, lost);
    Matrix3 m{};
    for (std::size_t i = 0; i < 9; ++i) { m[i] = kIdentity[i] + add[i]; }
    return m;
}

Color Simulate(Color c, ColorVision v, float severity) { return Apply(SimulationMatrix(v, severity), c); }
Color Daltonize(Color c, ColorVision v, float severity) { return Apply(CorrectionMatrix(v, severity), c); }
void SimulateImage(ImageRgba8& image, ColorVision v, float severity) { ApplyImage(SimulationMatrix(v, severity), image); }
void DaltonizeImage(ImageRgba8& image, ColorVision v, float severity) { ApplyImage(CorrectionMatrix(v, severity), image); }

std::string FilterGlsl(ColorVision v, float severity, bool correct) {
    const Matrix3 m = correct ? CorrectionMatrix(v, severity) : SimulationMatrix(v, severity);
    char buf[1024];
    // (GLSL mat3 takes columns)
    std::snprintf(buf, sizeof buf,
                  "vec3 macroToLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)); }\n"
                  "vec3 macroToSrgb(vec3 l) { l = clamp(l, 0.0, 1.0); return mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, l)); }\n"
                  "vec3 macroColorFilter(vec3 srgb) {\n"
                  "    const mat3 m = mat3(%.6f, %.6f, %.6f, %.6f, %.6f, %.6f, %.6f, %.6f, %.6f);\n"
                  "    return macroToSrgb(m * macroToLinear(srgb));\n"
                  "}\n",
                  double(m[0]), double(m[3]), double(m[6]), double(m[1]), double(m[4]), double(m[7]), double(m[2]), double(m[5]), double(m[8]));
    return buf;
}

std::span<const Color> SafePalette() {
    static const std::array<Color, 8> kOkabeIto = {Color::FromRGBA8(0, 0, 0), Color::FromRGBA8(230, 159, 0), Color::FromRGBA8(86, 180, 233), Color::FromRGBA8(0, 158, 115),
                                                   Color::FromRGBA8(240, 228, 66), Color::FromRGBA8(0, 114, 178), Color::FromRGBA8(213, 94, 0), Color::FromRGBA8(204, 121, 167)};
    return kOkabeIto;
}

float RelativeLuminance(Color c) { return 0.2126f * ToLinear(c.r) + 0.7152f * ToLinear(c.g) + 0.0722f * ToLinear(c.b); }

float ContrastRatio(Color a, Color b) {
    const float la = RelativeLuminance(a), lb = RelativeLuminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}

Color EnsureContrast(Color fg, Color bg, float minRatio) {
    if (ContrastRatio(fg, bg) >= minRatio) { return fg; }
    // towards white or black - whichever end can reach the ratio (lighter on dark backgrounds)
    const bool lighten = ContrastRatio(Color{1, 1, 1, 1}, bg) >= ContrastRatio(Color{0, 0, 0, 1}, bg);
    const Color end = lighten ? Color{1, 1, 1, fg.a} : Color{0, 0, 0, fg.a};
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 24; ++i) {
        const float mid = 0.5f * (lo + hi);
        (ContrastRatio(Color::Lerp(fg, end, mid), bg) >= minRatio ? hi : lo) = mid;
    }
    return Color::Lerp(fg, end, hi);
}

} // namespace macro::access
