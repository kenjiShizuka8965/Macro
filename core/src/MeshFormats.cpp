#include "macro/core/MeshFormats.hpp"
#include "macro/core/Usd.hpp"
#include "macro/core/Fbx.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace macro::meshfmt {
namespace {

bool Fail(std::string* error, std::string message) {
    if (error) { *error = std::move(message); }
    return false;
}

std::string_view Text(std::span<const std::byte> bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

/// Cuts the next whitespace-separated token from `s`.
std::string_view Token(std::string_view& s) {
    std::size_t a = 0;
    while (a < s.size() && IsSpace(s[a])) { ++a; }
    std::size_t b = a;
    while (b < s.size() && !IsSpace(s[b])) { ++b; }
    const std::string_view t = s.substr(a, b - a);
    s.remove_prefix(b);
    return t;
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && IsSpace(s.front())) { s.remove_prefix(1); }
    while (!s.empty() && IsSpace(s.back())) { s.remove_suffix(1); }
    return s;
}

float Float(std::string_view t, float fallback = 0.0f) {
    if (!t.empty() && t.front() == '+') { t.remove_prefix(1); }
    float v = fallback;
    const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    return r.ec == std::errc() ? v : fallback;
}

bool Int(std::string_view t, long long& v) {
    if (!t.empty() && t.front() == '+') { t.remove_prefix(1); }
    const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    return r.ec == std::errc() && r.ptr == t.data() + t.size();
}

/// Calls `line` for each line of `text` (CR LF or LF).
template <class F> void Lines(std::string_view text, F&& line) {
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t nl = text.find('\n', at);
        if (nl == std::string_view::npos) { nl = text.size(); }
        line(text.substr(at, nl - at));
        at = nl + 1;
    }
}

/// One mesh, one node at the origin: what every format here produces.
void Finish(gltf::Model& out, std::vector<gltf::Primitive> primitives, std::string name) {
    gltf::Mesh mesh;
    mesh.name = name;
    for (gltf::Primitive& p : primitives) {
        if (p.indices.empty()) { continue; }
        for (const Vec3& v : p.positions) { p.bounds.Add(v); }
        mesh.primitives.push_back(std::move(p));
    }
    out.meshes.push_back(std::move(mesh));
    gltf::Node node;
    node.name = std::move(name);
    node.mesh = int(out.meshes.size()) - 1;
    out.nodes.push_back(std::move(node));
    out.roots.push_back(int(out.nodes.size()) - 1);
    gltf::UpdateWorld(out);
}

// ---------------------------------------------------------------------------------------------------- OBJ + MTL

std::string Folder(std::string_view path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash + 1));
}

/// A texture for an MTL map line ("map_Kd -s 1 1 1 wood.png": options skipped, the last token is the file).
int MtlTexture(std::string_view rest, const std::string& folder, const gltf::FileReader& readFile, gltf::Model& out,
               std::unordered_map<std::string, int>& byPath) {
    std::string_view file;
    for (std::string_view t = Token(rest); !t.empty(); t = Token(rest)) { file = t; }
    if (file.empty()) { return -1; }
    std::string path = folder + std::string(file);
    std::replace(path.begin(), path.end(), '\\', '/');
    if (const auto it = byPath.find(path); it != byPath.end()) { return it->second; }
    gltf::Image image;
    image.uri = path;
    if (readFile) {
        if (auto bytes = readFile(path)) { image.bytes = std::move(*bytes); }
    }
    if (image.bytes.empty()) { out.warnings.push_back("texture " + path + " is missing"); }
    out.images.push_back(std::move(image));
    gltf::Texture texture;
    texture.image = int(out.images.size()) - 1;
    out.textures.push_back(texture);
    return byPath[path] = int(out.textures.size()) - 1;
}

void LoadMtl(std::string_view text, const std::string& folder, const gltf::FileReader& readFile, gltf::Model& out,
             std::unordered_map<std::string, int>& materials, std::unordered_map<std::string, int>& textures) {
    gltf::Material* m = nullptr;
    bool hasKe = false;
    Lines(text, [&](std::string_view line) {
        std::string_view rest = line;
        const std::string_view key = Token(rest);
        if (key.empty() || key.front() == '#') { return; }
        if (key == "newmtl") {
            gltf::Material material;
            material.name = std::string(Trim(rest));
            material.metallic = 0.0f, material.roughness = 0.5f; // OBJ materials are dielectric unless Pm says otherwise
            out.materials.push_back(std::move(material));
            materials[out.materials.back().name] = int(out.materials.size()) - 1;
            m = &out.materials.back(), hasKe = false;
            return;
        }
        if (!m) { return; }
        if (key == "Kd") {
            const float r = Float(Token(rest), 1.0f), g = Float(Token(rest), r), b = Float(Token(rest), g);
            m->baseColor = {r, g, b, m->baseColor.w};
        } else if (key == "Ke") {
            const float r = Float(Token(rest)), g = Float(Token(rest), r), b = Float(Token(rest), g);
            m->emissive = {r, g, b}, hasKe = true;
        } else if (key == "d") {
            m->baseColor.w = Float(Token(rest), 1.0f);
        } else if (key == "Tr") {
            m->baseColor.w = 1.0f - Float(Token(rest), 0.0f);
        } else if (key == "Ns") { // Blinn-Phong exponent -> roughness (alpha^2 = 2 / (Ns + 2), roughness = sqrt(alpha))
            const float ns = std::max(Float(Token(rest)), 0.0f);
            m->roughness = std::clamp(std::pow(2.0f / (ns + 2.0f), 0.25f), 0.0f, 1.0f);
        } else if (key == "Pr") {
            m->roughness = std::clamp(Float(Token(rest), 0.5f), 0.0f, 1.0f);
        } else if (key == "Pm") {
            m->metallic = std::clamp(Float(Token(rest)), 0.0f, 1.0f);
        } else if (key == "map_Kd") {
            m->baseColorTexture.texture = MtlTexture(rest, folder, readFile, out, textures);
        } else if (key == "map_Bump" || key == "map_bump" || key == "bump" || key == "norm") {
            m->normalTexture.texture = MtlTexture(rest, folder, readFile, out, textures);
        } else if (key == "map_Ke") {
            m->emissiveTexture.texture = MtlTexture(rest, folder, readFile, out, textures);
            if (!hasKe) { m->emissive = {1, 1, 1}; }
        }
        if (m->baseColor.w < 1.0f) { m->alphaMode = gltf::Material::Alpha::Blend; }
    });
}

struct ObjKey {
    int v, t, n;
    bool operator==(const ObjKey&) const = default;
};
struct ObjKeyHash {
    std::size_t operator()(const ObjKey& k) const noexcept {
        return std::size_t(k.v) * 0x9E3779B97F4A7C15ull ^ std::size_t(k.t) * 0xC2B2AE3D27D4EB4Full ^ std::size_t(k.n) * 0x165667B19E3779F9ull;
    }
};

} // namespace

bool LoadObj(std::span<const std::byte> bytes, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    std::vector<Vec3> positions, normals, colors;
    std::vector<Vec2> uvs;
    std::unordered_map<std::string, int> materials, textures;
    std::vector<gltf::Primitive> primitives;
    std::vector<std::unordered_map<ObjKey, std::uint32_t, ObjKeyHash>> welds;
    std::unordered_map<int, std::size_t> primitiveOf; // material -> primitive (one draw per material, whatever the groups)
    std::size_t current = 0;
    bool anyColor = false, smooth = false; // "s" groups: off by default, so a face without vn is flat
    std::vector<std::vector<bool>> lacksNormal; // per primitive: vertices left for smooth normals afterwards
    auto use = [&](int material) {
        const auto it = primitiveOf.find(material);
        if (it != primitiveOf.end()) { current = it->second; return; }
        primitives.emplace_back().material = material;
        welds.emplace_back(), lacksNormal.emplace_back();
        current = primitiveOf[material] = primitives.size() - 1;
    };
    use(-1);
    std::vector<std::uint32_t> face;
    std::string problem;
    std::size_t lineNo = 0;
    Lines(Text(bytes), [&](std::string_view line) {
        ++lineNo;
        if (!problem.empty()) { return; }
        std::string_view rest = line;
        const std::string_view key = Token(rest);
        if (key.empty() || key.front() == '#') { return; }
        if (key == "v") {
            const float x = Float(Token(rest)), y = Float(Token(rest)), z = Float(Token(rest));
            positions.push_back({x, y, z});
            const std::string_view r = Token(rest);
            if (!r.empty()) { // "v x y z r g b" (a common extension); "v x y z w" has one value: ignored
                const std::string_view g = Token(rest), b = Token(rest);
                if (!b.empty()) { colors.resize(positions.size() - 1, Vec3{1, 1, 1}), colors.push_back({Float(r), Float(g), Float(b)}), anyColor = true; }
            }
        } else if (key == "vt") {
            const float u = Float(Token(rest)), v = Float(Token(rest));
            uvs.push_back({u, 1.0f - v}); // OBJ's v runs up, glTF's down
        } else if (key == "vn") {
            const float x = Float(Token(rest)), y = Float(Token(rest)), z = Float(Token(rest));
            normals.push_back({x, y, z});
        } else if (key == "f") {
            gltf::Primitive& p = primitives[current];
            auto& weld = welds[current];
            face.clear();
            int flatNormal = -1; // a flat face without vn: its normal, made once the corners are known
            std::string_view corners = rest;
            if (!smooth) {
                Vec3 c[3];
                int have = 0, withNormal = 0;
                for (std::string_view t = Token(corners); !t.empty(); t = Token(corners)) {
                    long long vi = 0;
                    const std::size_t slash = t.find('/');
                    if (slash != std::string_view::npos && t.find('/', slash + 1) != std::string_view::npos && t.substr(t.find('/', slash + 1) + 1).size()) { ++withNormal; }
                    if (have < 3 && Int(t.substr(0, slash), vi)) {
                        const long long i = vi > 0 ? vi - 1 : (long long)positions.size() + vi;
                        if (i >= 0 && i < (long long)positions.size()) { c[have++] = positions[std::size_t(i)]; }
                    }
                }
                if (withNormal == 0 && have == 3) {
                    const Vec3 f = Cross(c[1] - c[0], c[2] - c[0]);
                    normals.push_back(f.LengthSquared() > 0 ? f.Normalized() : Vec3{0, 1, 0});
                    flatNormal = int(normals.size()) - 1;
                }
            }
            for (std::string_view t = Token(rest); !t.empty(); t = Token(rest)) {
                long long idx[3] = {0, 0, 0};
                for (int k = 0; k < 3 && !t.empty(); ++k) {
                    const std::size_t slash = t.find('/');
                    const std::string_view part = t.substr(0, slash);
                    if (!part.empty() && !Int(part, idx[k])) { problem = "line " + std::to_string(lineNo) + ": bad face index"; return; }
                    t = slash == std::string_view::npos ? std::string_view() : t.substr(slash + 1);
                }
                const std::size_t counts[3] = {positions.size(), uvs.size(), normals.size()};
                int resolved[3] = {-1, -1, -1};
                for (int k = 0; k < 3; ++k) { // 1-based, negative = from the end
                    if (idx[k] == 0) { continue; }
                    const long long i = idx[k] > 0 ? idx[k] - 1 : (long long)counts[k] + idx[k];
                    if (i < 0 || i >= (long long)counts[k]) { problem = "line " + std::to_string(lineNo) + ": face index out of range"; return; }
                    resolved[k] = int(i);
                }
                if (resolved[0] < 0) { problem = "line " + std::to_string(lineNo) + ": face without a position"; return; }
                if (resolved[2] < 0) { resolved[2] = flatNormal; }
                const ObjKey k{resolved[0], resolved[1], resolved[2]};
                auto [it, fresh] = weld.try_emplace(k, std::uint32_t(p.positions.size()));
                if (fresh) {
                    p.positions.push_back(positions[std::size_t(k.v)]);
                    if (k.t >= 0) { p.uv0.resize(p.positions.size() - 1), p.uv0.push_back(uvs[std::size_t(k.t)]); }
                    if (k.n >= 0) { p.normals.resize(p.positions.size() - 1), p.normals.push_back(normals[std::size_t(k.n)]); }
                    else { lacksNormal[current].resize(p.positions.size(), false), lacksNormal[current].back() = true; }
                    if (anyColor) {
                        const Vec3 c = std::size_t(k.v) < colors.size() ? colors[std::size_t(k.v)] : Vec3{1, 1, 1};
                        p.colors.resize(p.positions.size() - 1, Vec4{1, 1, 1, 1}), p.colors.push_back({c.x, c.y, c.z, 1});
                    }
                }
                face.push_back(it->second);
            }
            for (std::size_t i = 2; i < face.size(); ++i) { p.indices.insert(p.indices.end(), {face[0], face[i - 1], face[i]}); } // fan
        } else if (key == "s") {
            const std::string_view v = Token(rest);
            smooth = !(v.empty() || v == "off" || v == "0");
        } else if (key == "usemtl") {
            const auto it = materials.find(std::string(Trim(rest)));
            if (it == materials.end()) { out.warnings.push_back("material " + std::string(Trim(rest)) + " is not defined"); }
            use(it == materials.end() ? -1 : it->second);
        } else if (key == "mtllib") {
            const std::string name(Trim(rest));
            const auto text = readFile ? readFile(name) : std::nullopt;
            if (!text) { out.warnings.push_back("material library " + name + " is missing"); return; }
            LoadMtl(Text(*text), Folder(name), readFile, out, materials, textures);
        }
        // o / g / s / l / p and the rest: not needed for drawing
    });
    if (!problem.empty()) { return Fail(error, problem); }
    for (std::size_t pi = 0; pi < primitives.size(); ++pi) { // attributes some vertices lacked: pad (a face mixing "1" and "1/2/3")
        gltf::Primitive& p = primitives[pi];
        const std::size_t n = p.positions.size();
        if (!p.uv0.empty()) { p.uv0.resize(n); }
        if (!p.colors.empty()) { p.colors.resize(n, Vec4{1, 1, 1, 1}); }
        if (p.normals.empty()) { continue; } // none at all: the model loader makes smooth ones
        std::vector<bool>& lacks = lacksNormal[pi];
        lacks.resize(n, false);
        p.normals.resize(n, Vec3{});
        std::vector<Vec3> acc(n); // smoothing-group vertices without vn among ones with: area-weighted smooth normals
        for (std::size_t i = 0; i + 2 < p.indices.size(); i += 3) {
            const std::uint32_t a = p.indices[i], b = p.indices[i + 1], c = p.indices[i + 2];
            const Vec3 f = Cross(p.positions[b] - p.positions[a], p.positions[c] - p.positions[a]);
            for (std::uint32_t v : {a, b, c}) { if (lacks[v]) { acc[v] += f; } }
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (lacks[i]) { p.normals[i] = acc[i].LengthSquared() > 0 ? acc[i].Normalized() : Vec3{0, 1, 0}; }
        }
    }
    if (positions.empty()) { return Fail(error, "no vertices (is it an OBJ file?)"); }
    Finish(out, std::move(primitives), "obj");
    return true;
}

// ---------------------------------------------------------------------------------------------------- STL

namespace {
float ReadF32(const std::byte* p) {
    float v;
    std::memcpy(&v, p, 4); // STL is little-endian; every platform the engine targets is too
    return v;
}
Vec3 FacetNormal(Vec3 n, Vec3 a, Vec3 b, Vec3 c) {
    if (n.LengthSquared() > 1e-12f) { return n.Normalized(); }
    const Vec3 f = Cross(b - a, c - a);
    return f.LengthSquared() > 0 ? f.Normalized() : Vec3{0, 0, 1};
}
} // namespace

bool LoadStl(std::span<const std::byte> bytes, gltf::Model& out, std::string* error) {
    gltf::Primitive p;
    auto facet = [&](Vec3 n, Vec3 a, Vec3 b, Vec3 c) {
        n = FacetNormal(n, a, b, c);
        const auto base = std::uint32_t(p.positions.size());
        p.positions.insert(p.positions.end(), {a, b, c});
        p.normals.insert(p.normals.end(), {n, n, n});
        p.indices.insert(p.indices.end(), {base, base + 1, base + 2});
    };
    std::uint32_t count = 0;
    if (bytes.size() >= 84) { std::memcpy(&count, bytes.data() + 80, 4); }
    if (bytes.size() >= 84 && bytes.size() == 84 + std::size_t(count) * 50) { // binary (even when the header says "solid")
        p.positions.reserve(std::size_t(count) * 3), p.normals.reserve(std::size_t(count) * 3), p.indices.reserve(std::size_t(count) * 3);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::byte* f = bytes.data() + 84 + std::size_t(i) * 50;
            auto v = [&](int k) { return Vec3{ReadF32(f + k * 12), ReadF32(f + k * 12 + 4), ReadF32(f + k * 12 + 8)}; };
            facet(v(0), v(1), v(2), v(3));
        }
    } else {
        const std::string_view text = Text(bytes);
        if (Trim(text.substr(0, 6)).substr(0, 5) != "solid") { return Fail(error, "neither binary STL (size mismatch) nor ASCII STL"); }
        Vec3 n{}, v[3];
        int have = 0;
        Lines(text, [&](std::string_view line) {
            std::string_view rest = line;
            const std::string_view key = Token(rest);
            if (key == "facet") {
                Token(rest); // "normal"
                const float x = Float(Token(rest)), y = Float(Token(rest)), z = Float(Token(rest));
                n = {x, y, z}, have = 0;
            } else if (key == "vertex" && have < 3) {
                const float x = Float(Token(rest)), y = Float(Token(rest)), z = Float(Token(rest));
                v[have++] = {x, y, z};
            } else if (key == "endfacet" && have == 3) {
                facet(n, v[0], v[1], v[2]);
            }
        });
    }
    if (p.indices.empty()) { return Fail(error, "no triangles"); }
    std::vector<gltf::Primitive> list;
    list.push_back(std::move(p));
    Finish(out, std::move(list), "stl");
    return true;
}

// ---------------------------------------------------------------------------------------------------- PLY

namespace {
enum class PlyType : std::uint8_t { I8, U8, I16, U16, I32, U32, F32, F64, Bad };
PlyType PlyTypeOf(std::string_view t) {
    if (t == "char" || t == "int8") { return PlyType::I8; }
    if (t == "uchar" || t == "uint8") { return PlyType::U8; }
    if (t == "short" || t == "int16") { return PlyType::I16; }
    if (t == "ushort" || t == "uint16") { return PlyType::U16; }
    if (t == "int" || t == "int32") { return PlyType::I32; }
    if (t == "uint" || t == "uint32") { return PlyType::U32; }
    if (t == "float" || t == "float32") { return PlyType::F32; }
    if (t == "double" || t == "float64") { return PlyType::F64; }
    return PlyType::Bad;
}
std::size_t PlySize(PlyType t) {
    switch (t) {
    case PlyType::I8: case PlyType::U8: return 1;
    case PlyType::I16: case PlyType::U16: return 2;
    case PlyType::F64: return 8;
    default: return 4;
    }
}
struct PlyProperty {
    std::string name;
    PlyType type = PlyType::F32, countType = PlyType::Bad; ///< countType set = a list
};
struct PlyElement {
    std::string name;
    std::size_t count = 0;
    std::vector<PlyProperty> properties;
};

/// Reads PLY values from the body: ASCII tokens or binary of either byte order.
struct PlyReader {
    std::span<const std::byte> body;
    std::size_t at = 0;
    int format = 0; ///< 0 ascii, 1 little endian, 2 big endian
    bool bad = false;
    double Next(PlyType t) {
        if (format == 0) {
            std::string_view s(reinterpret_cast<const char*>(body.data()) + at, body.size() - at);
            const std::size_t before = s.size();
            const std::string_view tok = Token(s);
            at += before - s.size();
            if (tok.empty()) { bad = true; return 0; }
            double v = 0;
            std::string_view num = tok.front() == '+' ? tok.substr(1) : tok;
            if (std::from_chars(num.data(), num.data() + num.size(), v).ec != std::errc()) { bad = true; }
            return v;
        }
        const std::size_t n = PlySize(t);
        if (at + n > body.size()) { bad = true; return 0; }
        unsigned char b[8];
        std::memcpy(b, body.data() + at, n);
        at += n;
        if (format == 2) { std::reverse(b, b + n); }
        switch (t) {
        case PlyType::I8: return double(std::int8_t(b[0]));
        case PlyType::U8: return double(b[0]);
        case PlyType::I16: { std::int16_t v; std::memcpy(&v, b, 2); return v; }
        case PlyType::U16: { std::uint16_t v; std::memcpy(&v, b, 2); return v; }
        case PlyType::I32: { std::int32_t v; std::memcpy(&v, b, 4); return v; }
        case PlyType::U32: { std::uint32_t v; std::memcpy(&v, b, 4); return v; }
        case PlyType::F32: { float v; std::memcpy(&v, b, 4); return v; }
        case PlyType::F64: { double v; std::memcpy(&v, b, 8); return v; }
        default: bad = true; return 0;
        }
    }
};
} // namespace

bool LoadPly(std::span<const std::byte> bytes, gltf::Model& out, std::string* error) {
    const std::string_view text = Text(bytes);
    const std::size_t end = text.find("end_header");
    if (text.substr(0, 3) != "ply" || end == std::string_view::npos) { return Fail(error, "not a PLY file (no ply / end_header)"); }
    std::size_t bodyAt = text.find('\n', end);
    if (bodyAt == std::string_view::npos) { return Fail(error, "nothing after end_header"); }
    ++bodyAt;
    std::vector<PlyElement> elements;
    int format = -1;
    std::string problem;
    Lines(text.substr(0, end), [&](std::string_view line) {
        std::string_view rest = line;
        const std::string_view key = Token(rest);
        if (key == "format") {
            const std::string_view f = Token(rest);
            format = f == "ascii" ? 0 : f == "binary_little_endian" ? 1 : f == "binary_big_endian" ? 2 : -1;
        } else if (key == "element") {
            PlyElement e;
            e.name = std::string(Token(rest));
            long long n = 0;
            if (!Int(Token(rest), n) || n < 0) { problem = "bad element count"; }
            e.count = std::size_t(n);
            elements.push_back(std::move(e));
        } else if (key == "property" && !elements.empty()) {
            PlyProperty p;
            std::string_view t = Token(rest);
            if (t == "list") { p.countType = PlyTypeOf(Token(rest)), t = Token(rest); }
            p.type = PlyTypeOf(t);
            p.name = std::string(Token(rest));
            if (p.type == PlyType::Bad || (p.countType == PlyType::Bad && line.find(" list ") != std::string_view::npos)) { problem = "unknown property type in: " + std::string(Trim(line)); }
            elements.back().properties.push_back(std::move(p));
        }
    });
    if (format < 0) { return Fail(error, "unknown PLY format"); }
    if (!problem.empty()) { return Fail(error, problem); }
    PlyReader r{bytes.subspan(bodyAt), 0, format};
    gltf::Primitive p;
    std::vector<std::uint32_t> poly;
    for (const PlyElement& e : elements) {
        const bool vertex = e.name == "vertex", face = e.name == "face";
        int ix[13]; // x y z, nx ny nz, u v, r g b a, the face list
        std::fill(std::begin(ix), std::end(ix), -1);
        for (std::size_t k = 0; k < e.properties.size(); ++k) {
            const std::string& n = e.properties[k].name;
            static constexpr const char* kNames[][2] = {{"x", ""}, {"y", ""}, {"z", ""}, {"nx", ""}, {"ny", ""}, {"nz", ""}, {"s", "u"}, {"t", "v"},
                                                        {"red", "r"}, {"green", "g"}, {"blue", "b"}, {"alpha", "a"}, {"vertex_indices", "vertex_index"}};
            for (int j = 0; j < 13; ++j) {
                if (n == kNames[j][0] || (kNames[j][1][0] && n == kNames[j][1])) { ix[j] = int(k); }
            }
        }
        if (vertex) {
            if (ix[0] < 0 || ix[1] < 0 || ix[2] < 0) { return Fail(error, "vertex element without x y z"); }
            const bool hasN = ix[3] >= 0 && ix[4] >= 0 && ix[5] >= 0, hasUv = ix[6] >= 0 && ix[7] >= 0, hasC = ix[8] >= 0 && ix[9] >= 0 && ix[10] >= 0;
            const float cScale = hasC && e.properties[std::size_t(ix[8])].type == PlyType::U8 ? 1.0f / 255.0f : 1.0f;
            p.positions.reserve(e.count);
            std::vector<double> v(e.properties.size());
            for (std::size_t i = 0; i < e.count && !r.bad; ++i) {
                for (std::size_t k = 0; k < e.properties.size(); ++k) {
                    const PlyProperty& prop = e.properties[k];
                    if (prop.countType != PlyType::Bad) { // a list on a vertex: skip it
                        const auto n = std::size_t(r.Next(prop.countType));
                        for (std::size_t j = 0; j < n && !r.bad; ++j) { r.Next(prop.type); }
                        continue;
                    }
                    v[k] = r.Next(prop.type);
                }
                auto at = [&](int j) { return float(v[std::size_t(ix[j])]); };
                p.positions.push_back({at(0), at(1), at(2)});
                if (hasN) { p.normals.push_back({at(3), at(4), at(5)}); }
                if (hasUv) { p.uv0.push_back({at(6), 1.0f - at(7)}); }
                if (hasC) { p.colors.push_back({at(8) * cScale, at(9) * cScale, at(10) * cScale, ix[11] >= 0 ? at(11) * cScale : 1.0f}); }
            }
        } else {
            for (std::size_t i = 0; i < e.count && !r.bad; ++i) {
                for (std::size_t k = 0; k < e.properties.size(); ++k) {
                    const PlyProperty& prop = e.properties[k];
                    if (prop.countType == PlyType::Bad) { r.Next(prop.type); continue; }
                    const auto n = std::size_t(r.Next(prop.countType));
                    const bool indices = face && int(k) == ix[12];
                    poly.clear();
                    for (std::size_t j = 0; j < n && !r.bad; ++j) {
                        const double idx = r.Next(prop.type);
                        if (indices) { poly.push_back(std::uint32_t(idx)); }
                    }
                    for (std::size_t j = 2; indices && j < poly.size(); ++j) { p.indices.insert(p.indices.end(), {poly[0], poly[j - 1], poly[j]}); }
                }
            }
        }
        if (r.bad) { return Fail(error, "the body ends early or has a bad value (element " + e.name + ")"); }
    }
    for (std::uint32_t i : p.indices) {
        if (i >= p.positions.size()) { return Fail(error, "a face refers to a missing vertex"); }
    }
    if (p.positions.empty()) { return Fail(error, "no vertices"); }
    if (p.indices.empty()) { // a point cloud
        p.topology = gltf::Primitive::Topology::Points;
        p.indices.resize(p.positions.size());
        for (std::size_t i = 0; i < p.indices.size(); ++i) { p.indices[i] = std::uint32_t(i); }
    }
    std::vector<gltf::Primitive> list;
    list.push_back(std::move(p));
    Finish(out, std::move(list), "ply");
    return true;
}

// ---------------------------------------------------------------------------------------------------- dispatch

bool IsSplatPly(std::span<const std::byte> bytes) {
    const std::string_view text = Text(bytes.first(std::min<std::size_t>(bytes.size(), 64u << 10)));
    const std::string_view header = text.substr(0, text.find("end_header"));
    return header.substr(0, 3) == "ply" && (header.find(" f_dc_0") != std::string_view::npos || header.find(" scale_0") != std::string_view::npos);
}

bool Supported(std::string_view extension) {
    return extension == "obj" || extension == "stl" || extension == "ply" || extension == "usda" || extension == "usdc" || extension == "usdz" || extension == "usd" ||
           extension == "fbx";
}

bool Load(std::span<const std::byte> bytes, std::string_view fileName, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    const std::size_t dot = fileName.find_last_of('.');
    std::string ext(dot == std::string_view::npos ? std::string_view() : fileName.substr(dot + 1));
    for (char& c : ext) { c = char(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    if (ext == "obj") { return LoadObj(bytes, readFile, out, error); }
    if (ext == "stl") { return LoadStl(bytes, out, error); }
    if (ext == "ply") { return LoadPly(bytes, out, error); }
    if (ext == "usda" || ext == "usdc" || ext == "usdz" || ext == "usd") { return usd::Load(bytes, fileName, readFile, out, error); }
    if (ext == "fbx") { return fbx::Load(bytes, readFile, out, error); }
    return Fail(error, "not an OBJ, STL, PLY, USD or FBX file name");
}

} // namespace macro::meshfmt
