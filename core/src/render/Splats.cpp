#include "macro/core/render/Splats.hpp"

#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>

#include "macro/core/Cpu.hpp"
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

namespace {

constexpr float kShC0 = 0.28209479177387814f; // spherical harmonics band 0 constant

bool Fail(std::string* error, const char* why) {
    if (error) { *error = why; }
    return false;
}

float Sigmoid(float x) { return 1.0f / (1.0f + std::exp(-x)); }

/// One "property <type> <name>" of the PLY vertex element.
struct PlyProperty {
    std::string name;
    int type = 0; // 1 uchar, 2 float, 3 double, 4 int/uint, 5 short/ushort, 6 char
    std::size_t offset = 0;
};

int PlyTypeSize(int type) { return type == 1 || type == 6 ? 1 : type == 3 ? 8 : type == 5 ? 2 : 4; }

float ReadPly(const std::byte* p, int type) {
    switch (type) {
        case 1: return float(std::uint8_t(*p)) / 255.0f;
        case 6: return float(std::int8_t(*p));
        case 2: { float f; std::memcpy(&f, p, 4); return f; }
        case 3: { double d; std::memcpy(&d, p, 8); return float(d); }
        case 5: { std::int16_t s; std::memcpy(&s, p, 2); return float(s); }
        default: { std::int32_t i; std::memcpy(&i, p, 4); return float(i); }
    }
}

bool ParsePly(std::span<const std::byte> file, GaussianCloud& out, std::string* error) {
    const std::string_view text(reinterpret_cast<const char*>(file.data()), std::min<std::size_t>(file.size(), 65536));
    const std::size_t headerEnd = text.find("end_header\n");
    if (text.substr(0, 3) != "ply" || headerEnd == std::string_view::npos) { return Fail(error, "not a PLY file"); }
    if (text.find("format binary_little_endian") == std::string_view::npos) { return Fail(error, "only binary little-endian PLY is supported"); }
    std::size_t count = 0, stride = 0;
    std::vector<PlyProperty> props;
    bool inVertex = false;
    std::size_t pos = 0;
    while (pos < headerEnd) {
        const std::size_t eol = text.find('\n', pos);
        const std::string_view line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.starts_with("element ")) {
            inVertex = line.starts_with("element vertex ");
            if (inVertex) { count = std::size_t(std::strtoull(std::string(line.substr(15)).c_str(), nullptr, 10)); }
            else if (count) { break; } // later elements (faces) are ignored: the vertex block comes first
        } else if (inVertex && line.starts_with("property ")) {
            const std::string_view rest = line.substr(9);
            const std::size_t space = rest.find(' ');
            const std::string_view type = rest.substr(0, space);
            PlyProperty p;
            p.name = std::string(rest.substr(space + 1));
            p.type = type == "uchar" || type == "uint8" ? 1 : type == "float" || type == "float32" ? 2 : type == "double" || type == "float64" ? 3
                   : type == "short" || type == "ushort" || type == "int16" || type == "uint16" ? 5 : type == "char" || type == "int8" ? 6 : 4;
            p.offset = stride;
            stride += std::size_t(PlyTypeSize(p.type));
            props.push_back(std::move(p));
        }
    }
    const std::size_t body = headerEnd + 11;
    if (count == 0 || stride == 0) { return Fail(error, "PLY without vertices"); }
    if (count > 50'000'000 || std::uint64_t(file.size()) < std::uint64_t(body) + std::uint64_t(count) * std::uint64_t(stride)) { return Fail(error, "PLY truncated or too large"); }
    auto find = [&](const std::string& name) -> const PlyProperty* {
        for (const PlyProperty& p : props) {
            if (p.name == name) { return &p; }
        }
        return nullptr;
    };
    const PlyProperty *x = find("x"), *y = find("y"), *z = find("z");
    if (!x || !y || !z) { return Fail(error, "PLY without x y z"); }
    const PlyProperty* dc[3] = {find("f_dc_0"), find("f_dc_1"), find("f_dc_2")};
    const PlyProperty* rgb[3] = {find("red"), find("green"), find("blue")};
    const PlyProperty* opacity = find("opacity");
    const PlyProperty* scale[3] = {find("scale_0"), find("scale_1"), find("scale_2")};
    const PlyProperty* rot[4] = {find("rot_0"), find("rot_1"), find("rot_2"), find("rot_3")};
    std::vector<const PlyProperty*> rest;
    for (int i = 0; const PlyProperty* p = find("f_rest_" + std::to_string(i)); ++i) { rest.push_back(p); }
    const std::size_t perChannel = rest.size() / 3; // f_rest is channel-major: all R coefficients, then G, then B
    out.shDegree = perChannel >= 15 ? 3 : perChannel >= 8 ? 2 : perChannel >= 3 ? 1 : 0;
    const std::size_t coeffs = std::size_t((out.shDegree + 1) * (out.shDegree + 1) - 1);

    out.positions.resize(count), out.scales.resize(count), out.rotations.resize(count), out.opacities.resize(count), out.colors.resize(count);
    out.sh.assign(count * coeffs * 3, 0.0f);
    const std::byte* base = file.data() + body;
    for (std::size_t i = 0; i < count; ++i) {
        const std::byte* v = base + i * stride;
        auto get = [&](const PlyProperty* p, float fallback) { return p ? ReadPly(v + p->offset, p->type) : fallback; };
        out.positions[i] = {get(x, 0), get(y, 0), get(z, 0)};
        if (dc[0]) {
            out.colors[i] = {0.5f + kShC0 * get(dc[0], 0), 0.5f + kShC0 * get(dc[1], 0), 0.5f + kShC0 * get(dc[2], 0)};
        } else {
            out.colors[i] = {get(rgb[0], 1), get(rgb[1], 1), get(rgb[2], 1)}; // a plain coloured point cloud
        }
        out.opacities[i] = opacity ? Sigmoid(get(opacity, 0)) : 1.0f;
        out.scales[i] = scale[0] ? Vec3{std::exp(get(scale[0], -4)), std::exp(get(scale[1], -4)), std::exp(get(scale[2], -4))} : Vec3{0.01f, 0.01f, 0.01f};
        Quat q = rot[0] ? Quat{get(rot[1], 0), get(rot[2], 0), get(rot[3], 0), get(rot[0], 1)} : Quat{}; // PLY stores w first
        const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        q = len > 0 ? Quat{q.x / len, q.y / len, q.z / len, q.w / len} : Quat{};
        out.rotations[i] = q;
        float* sh = out.sh.data() + i * coeffs * 3;
        for (std::size_t k = 0; k < coeffs; ++k) {
            for (std::size_t c = 0; c < 3; ++c) { sh[k * 3 + c] = get(rest[c * perChannel + k], 0); }
        }
    }
    return true;
}

/// antimatter15's .splat: 32 bytes per splat - position (3 floats), scale (3 floats, linear), RGBA (4 bytes,
/// alpha = opacity), rotation (4 bytes: (q * 128) + 128, w x y z).
bool ParseSplat(std::span<const std::byte> file, GaussianCloud& out, std::string* error) {
    if (file.empty() || file.size() % 32 != 0) { return Fail(error, ".splat size is not a multiple of 32 bytes"); }
    const std::size_t count = file.size() / 32;
    out.shDegree = 0;
    out.positions.resize(count), out.scales.resize(count), out.rotations.resize(count), out.opacities.resize(count), out.colors.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::byte* s = file.data() + i * 32;
        float f[6];
        std::memcpy(f, s, 24);
        const auto u = [&](int k) { return float(std::uint8_t(s[24 + k])); };
        out.positions[i] = {f[0], f[1], f[2]};
        out.scales[i] = {f[3], f[4], f[5]};
        out.colors[i] = {u(0) / 255.0f, u(1) / 255.0f, u(2) / 255.0f};
        out.opacities[i] = u(3) / 255.0f;
        Quat q{(u(5) - 128) / 128.0f, (u(6) - 128) / 128.0f, (u(7) - 128) / 128.0f, (u(4) - 128) / 128.0f};
        const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        out.rotations[i] = len > 0 ? Quat{q.x / len, q.y / len, q.z / len, q.w / len} : Quat{};
    }
    return true;
}

float HalfToFloat(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h >> 15) << 31, exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff;
    float value;
    if (exponent == 0) { value = std::ldexp(float(mantissa), -24); }                      // zero / subnormal
    else if (exponent == 31) { value = mantissa ? NAN : INFINITY; }
    else { value = std::ldexp(float(mantissa | 0x400), int(exponent) - 25); }
    return sign ? -value : value;
}

/// Niantic's SPZ, versions 1-3, after the gzip layer: a 16-byte header (magic "NGSP", version, count, SH degree,
/// fractional bits, flags, reserved), then per attribute for all splats: positions (v1: 3 halfs; v2+: 3 x 24-bit
/// fixed point), alphas, colours (SH band 0), log scales, rotations (v1-2: x y z bytes, w derived; v3: "smallest
/// three" in 32 bits), higher SH bands (bytes centred on 128). Layout and constants as in nianticlabs/spz (MIT).
/// SPZ is stored right-up-back (y up), which is our convention: no axis conversion.
bool ParseSpz(std::span<const std::byte> data, GaussianCloud& out, std::string* error) {
    if (data.size() < 16) { return Fail(error, "SPZ shorter than its header"); }
    auto u32 = [&](std::size_t at) {
        std::uint32_t v;
        std::memcpy(&v, data.data() + at, 4);
        return v;
    };
    const auto byte = [&](std::size_t at) { return std::uint8_t(data[at]); };
    if (u32(0) != 0x5053474e) { return Fail(error, "not an SPZ file (no NGSP magic)"); }
    const std::uint32_t version = u32(4), count = u32(8);
    const int shDegree = byte(12), fractionalBits = byte(13);
    if (version >= 4) { return Fail(error, "SPZ v4 (zstd streams) is not supported yet"); }
    if (version < 1) { return Fail(error, "unknown SPZ version"); }
    if (shDegree > 3) { return Fail(error, "SPZ spherical harmonics degree above 3"); }
    if (count == 0 || count > 50'000'000) { return Fail(error, "SPZ splat count is 0 or too large"); }
    const std::size_t n = count, positionBytes = version == 1 ? 6 : 9, rotationBytes = version >= 3 ? 4 : 3;
    const std::size_t coeffs = std::size_t((shDegree + 1) * (shDegree + 1) - 1);
    const std::size_t need = 16 + n * (positionBytes + 1 + 3 + 3 + rotationBytes + coeffs * 3);
    if (data.size() < need) { return Fail(error, "SPZ truncated"); }

    out.shDegree = shDegree;
    out.positions.resize(n), out.scales.resize(n), out.rotations.resize(n), out.opacities.resize(n), out.colors.resize(n);
    out.sh.assign(n * coeffs * 3, 0.0f);
    std::size_t at = 16;
    const float fixedScale = 1.0f / float(1u << std::min(fractionalBits, 30));
    for (std::size_t i = 0; i < n; ++i) {
        float p[3];
        for (int a = 0; a < 3; ++a) {
            const std::size_t o = at + (i * 3 + std::size_t(a)) * (positionBytes / 3);
            if (version == 1) {
                p[a] = HalfToFloat(std::uint16_t(byte(o) | byte(o + 1) << 8));
            } else {
                std::uint32_t fixed = std::uint32_t(byte(o)) | std::uint32_t(byte(o + 1)) << 8 | std::uint32_t(byte(o + 2)) << 16;
                if (fixed & 0x800000) { fixed |= 0xff000000u; } // sign extension
                p[a] = float(std::int32_t(fixed)) * fixedScale;
            }
        }
        out.positions[i] = {p[0], p[1], p[2]};
    }
    at += n * positionBytes;
    for (std::size_t i = 0; i < n; ++i) { out.opacities[i] = byte(at + i) / 255.0f; } // stored after the sigmoid
    at += n;
    constexpr float kColorScale = 0.15f; // spz's colour quantisation: byte/255 = 0.5 + 0.15 * band-0 coefficient
    for (std::size_t i = 0; i < n; ++i) {
        float c[3];
        for (int k = 0; k < 3; ++k) { c[k] = 0.5f + kShC0 * ((byte(at + i * 3 + std::size_t(k)) / 255.0f - 0.5f) / kColorScale); }
        out.colors[i] = {c[0], c[1], c[2]};
    }
    at += n * 3;
    for (std::size_t i = 0; i < n; ++i) {
        float s[3];
        for (int k = 0; k < 3; ++k) { s[k] = std::exp(byte(at + i * 3 + std::size_t(k)) / 16.0f - 10.0f); }
        out.scales[i] = {s[0], s[1], s[2]};
    }
    at += n * 3;
    for (std::size_t i = 0; i < n; ++i) {
        float q[4] = {0, 0, 0, 1}; // x y z w
        const std::size_t o = at + i * rotationBytes;
        if (version >= 3) { // 2 bits: index of the largest; then 3 x (sign bit + 9-bit magnitude of |q| / sqrt(1/2))
            std::uint32_t packed = std::uint32_t(byte(o)) | std::uint32_t(byte(o + 1)) << 8 | std::uint32_t(byte(o + 2)) << 16 | std::uint32_t(byte(o + 3)) << 24;
            const int largest = int(packed >> 30);
            float sum = 0;
            for (int k = 3; k >= 0; --k) {
                if (k == largest) { continue; }
                const float magnitude = 0.70710678f * float(packed & 511u) / 511.0f;
                q[k] = (packed >> 9) & 1u ? -magnitude : magnitude;
                sum += q[k] * q[k];
                packed >>= 10;
            }
            q[largest] = std::sqrt(std::max(0.0f, 1.0f - sum));
        } else {
            float sum = 0;
            for (int k = 0; k < 3; ++k) { q[k] = byte(o + std::size_t(k)) / 127.5f - 1.0f, sum += q[k] * q[k]; }
            q[3] = std::sqrt(std::max(0.0f, 1.0f - sum));
        }
        const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        out.rotations[i] = len > 0 ? Quat{q[0] / len, q[1] / len, q[2] / len, q[3] / len} : Quat{};
    }
    at += n * rotationBytes;
    for (std::size_t i = 0; i < n * coeffs * 3; ++i) { out.sh[i] = (float(byte(at + i)) - 128.0f) / 128.0f; } // same layout as ours
    return true;
}

bool IsGzip(std::span<const std::byte> file) { return file.size() > 2 && std::uint8_t(file[0]) == 0x1f && std::uint8_t(file[1]) == 0x8b; }

} // namespace

std::optional<GaussianCloud> LoadGaussianCloud(std::span<const std::byte> file, std::string_view format, const IMediaCodecs& codecs, std::string* error) {
    if (format != "spz" || !IsGzip(file)) { return LoadGaussianCloud(file, format, error); }
    // Uncompressed it is ~3-4x the file; 64 bytes per splat at most (SH 3) bounds it for 50M splats.
    std::optional<ByteBuffer> payload = codecs.Decompress(file, "gzip", std::size_t(4) << 30, error);
    if (!payload) { return std::nullopt; }
    return LoadGaussianCloud(*payload, "spz", error);
}

void GaussianCloud::FinishBounds() {
    bounds = {}, coreBounds = {};
    for (const Vec3& p : positions) { bounds.Add(p); }
    if (positions.empty()) { return; }
    // Percentiles per axis from a sample (exact enough for framing, cheap for millions of splats).
    const std::size_t step = std::max<std::size_t>(1, positions.size() / 65536);
    std::vector<float> axis[3];
    for (std::size_t i = 0; i < positions.size(); i += step) {
        axis[0].push_back(positions[i].x), axis[1].push_back(positions[i].y), axis[2].push_back(positions[i].z);
    }
    float lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        auto& v = axis[a];
        const std::size_t l = v.size() * 2 / 100, h = std::min(v.size() - 1, v.size() * 98 / 100);
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(l), v.end()), lo[a] = v[l];
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(h), v.end()), hi[a] = v[h];
    }
    coreBounds = {{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}};
}

std::optional<GaussianCloud> LoadGaussianCloud(std::span<const std::byte> file, std::string_view format, std::string* error) {
    GaussianCloud cloud;
    const bool ok = format == "ply"     ? ParsePly(file, cloud, error)
                  : format == "splat"   ? ParseSplat(file, cloud, error)
                  : format != "spz"     ? Fail(error, "unknown splat format")
                  : IsGzip(file)        ? Fail(error, "gzip-compressed SPZ: use the LoadGaussianCloud overload that takes IMediaCodecs")
                                        : ParseSpz(file, cloud, error);
    if (!ok) { return std::nullopt; }
    cloud.FinishBounds();
    return cloud;
}

namespace {
/// View depth and the in-view test for every splat (branch-free, so each copy vectorises for its instruction set).
inline void DepthAndCullBody(const Vec3* p, std::size_t n, const float* m, const float* r, bool cull, float* depth, std::uint8_t* keep) {
    for (std::size_t i = 0; i < n; ++i) {
        const float x = p[i].x, y = p[i].y, z = p[i].z;
        depth[i] = -(r[0] * x + r[1] * y + r[2] * z + r[3]);
        const float cx = m[0] * x + m[4] * y + m[8] * z + m[12], cy = m[1] * x + m[5] * y + m[9] * z + m[13];
        const float cw = m[3] * x + m[7] * y + m[11] * z + m[15], limit = 1.5f * cw;
        const bool in = cw > 0.0f && cx >= -limit && cx <= limit && cy >= -limit && cy <= limit;
        keep[i] = std::uint8_t(!cull || in);
    }
}
void DepthAndCullBase(const Vec3* p, std::size_t n, const float* m, const float* r, bool cull, float* depth, std::uint8_t* keep) {
    DepthAndCullBody(p, n, m, r, cull, depth, keep);
}
MACRO_SIMD_TARGET_AVX2 void DepthAndCullAvx2(const Vec3* p, std::size_t n, const float* m, const float* r, bool cull, float* depth, std::uint8_t* keep) {
    DepthAndCullBody(p, n, m, r, cull, depth, keep);
}

void SortSplats(std::span<const Vec3> positions, const Mat4& modelView, const Mat4* projection, std::vector<std::uint32_t>& order) {
    // View depth = -(row 2 of modelView . p): larger is farther. Quantise to 16 bits over the range in view.
    const float r0 = modelView.m[0][2], r1 = modelView.m[1][2], r2 = modelView.m[2][2], r3 = modelView.m[3][2];
    const Mat4 clip = projection ? *projection * modelView : Mat4::Identity();
    // Pass 1 (the hot loop, SIMD-dispatched): depth and in-view flag per splat. Pass 2: keep those in view.
    const std::size_t total = positions.size();
    std::vector<float> all(total), depth;
    std::vector<std::uint8_t> inView(total);
    std::vector<std::uint32_t> kept;
    kept.reserve(total), depth.reserve(total);
    const float r[4] = {r0, r1, r2, r3};
    static const auto depthAndCull = ChosenSimd() >= SimdLevel::Avx2 ? DepthAndCullAvx2 : DepthAndCullBase;
    depthAndCull(positions.data(), total, &clip.m[0][0], r, projection != nullptr, all.data(), inView.data());
    float lo = 1e30f, hi = -1e30f;
    for (std::size_t i = 0; i < total; ++i) {
        if (!inView[i]) { continue; }
        const float d = all[i];
        kept.push_back(std::uint32_t(i)), depth.push_back(d);
        lo = std::min(lo, d), hi = std::max(hi, d);
    }
    const std::size_t n = kept.size();
    order.resize(n);
    if (n == 0) { return; }
    const float scale = hi > lo ? 65535.0f / (hi - lo) : 0.0f;
    std::vector<std::uint32_t> counts(65536 + 1, 0);
    std::vector<std::uint16_t> keys(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto k = std::uint16_t(65535.0f - (depth[i] - lo) * scale); // far first: invert
        keys[i] = k, ++counts[std::size_t(k) + 1];
    }
    for (std::size_t k = 1; k < counts.size(); ++k) { counts[k] += counts[k - 1]; }
    for (std::size_t i = 0; i < n; ++i) { order[counts[keys[i]]++] = kept[i]; }
}
} // namespace

void SortSplatsBackToFront(std::span<const Vec3> positions, const Mat4& modelView, std::vector<std::uint32_t>& order) {
    SortSplats(positions, modelView, nullptr, order);
}
void SortSplatsBackToFront(std::span<const Vec3> positions, const Mat4& modelView, const Mat4& projection, std::vector<std::uint32_t>& order) {
    SortSplats(positions, modelView, &projection, order);
}

} // namespace macro
