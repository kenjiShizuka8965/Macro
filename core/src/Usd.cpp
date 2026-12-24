#include "macro/core/Usd.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace macro::usd {
namespace {

// ---------------------------------------------------------------------------------------------------- lexer

enum class Tok : std::uint8_t { End, Ident, String, Asset, Path, Number, Punct };
struct Token {
    Tok kind = Tok::End;
    std::string_view text; ///< without quotes / @ / < >
    char punct = 0;
};

struct Lexer {
    std::string_view s;
    std::size_t at = 0;
    bool bad = false;

    static bool IdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
    static bool IdentChar(char c) { return IdentStart(c) || (c >= '0' && c <= '9') || c == ':' || c == '.'; }
    void Skip() {
        while (at < s.size()) {
            const char c = s[at];
            if (c == '#') { while (at < s.size() && s[at] != '\n') { ++at; } }
            else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++at; }
            else { break; }
        }
    }
    Token Peek() { const std::size_t keep = at; const Token t = Next(); at = keep; return t; }
    Token Next() {
        Skip();
        Token t;
        if (at >= s.size()) { return t; }
        const char c = s[at];
        auto until = [&](std::string_view close, std::size_t from) {
            const std::size_t e = s.find(close, from);
            if (e == std::string_view::npos) { bad = true, at = s.size(); return s.substr(from, 0); }
            at = e + close.size();
            return s.substr(from, e - from);
        };
        if (c == '"' || c == '\'') {
            t.kind = Tok::String;
            const std::string q(s.substr(at, 3) == std::string(3, c) ? 3 : 1, c);
            const std::size_t from = at + q.size();
            if (q.size() == 1) { // single-line, with \ escapes skipped over
                std::size_t e = from;
                while (e < s.size() && s[e] != c) { e += s[e] == '\\' ? 2 : 1; }
                if (e >= s.size()) { bad = true, at = s.size(); return t; }
                t.text = s.substr(from, e - from), at = e + 1;
            } else {
                t.text = until(q, from);
            }
        } else if (c == '@') {
            t.kind = Tok::Asset;
            t.text = s.substr(at, 3) == "@@@" ? until("@@@", at + 3) : until("@", at + 1);
        } else if (c == '<') {
            t.kind = Tok::Path, t.text = until(">", at + 1);
        } else if ((c >= '0' && c <= '9') || ((c == '-' || c == '+' || c == '.') && at + 1 < s.size() && ((s[at + 1] >= '0' && s[at + 1] <= '9') || s[at + 1] == '.'))) {
            t.kind = Tok::Number;
            std::size_t e = at + 1;
            while (e < s.size() && ((s[e] >= '0' && s[e] <= '9') || s[e] == '.' || s[e] == 'e' || s[e] == 'E' || ((s[e] == '-' || s[e] == '+') && (s[e - 1] == 'e' || s[e - 1] == 'E')))) { ++e; }
            t.text = s.substr(at, e - at), at = e;
        } else if (IdentStart(c) || (c == '-' && s.substr(at, 4) == "-inf")) {
            t.kind = Tok::Ident;
            std::size_t e = at + 1;
            while (e < s.size() && IdentChar(s[e])) { ++e; }
            if (s.substr(e, 2) == "[]") { e += 2; } // "float3[]": an array type
            t.text = s.substr(at, e - at), at = e;
        } else {
            t.kind = Tok::Punct, t.punct = c, t.text = s.substr(at, 1), ++at;
        }
        return t;
    }
    bool Accept(char p) {
        const Token t = Peek();
        if (t.kind == Tok::Punct && t.punct == p) { Next(); return true; }
        return false;
    }
};

// ---------------------------------------------------------------------------------------------------- scene description

/// A parsed value, flattened: every number in order, and every string / token / asset / path.
struct Value {
    std::vector<double> nums;
    std::vector<std::string> strs;
};

struct Attr {
    Value value;
    std::string interpolation; ///< primvars: "vertex", "faceVarying", ...
    bool set = false;
};

struct Prim {
    std::string specifier, type, name, path;
    std::unordered_map<std::string, Attr> attrs;
    std::unordered_map<std::string, std::vector<std::string>> connections; ///< "inputs:diffuseColor" -> source paths
    std::vector<Prim> children;
};

struct Parser {
    Lexer lex;
    std::vector<std::string>& warnings;
    bool warnedVariants = false, warnedReferences = false;

    void Warn(std::string w) {
        if (std::find(warnings.begin(), warnings.end(), w) == warnings.end()) { warnings.push_back(std::move(w)); }
    }
    void Skip(char open, char close) { // after `open` was read
        for (int depth = 1; depth > 0 && !lex.bad;) {
            const Token t = lex.Next();
            if (t.kind == Tok::End) { lex.bad = true; return; }
            if (t.kind == Tok::Punct) { depth += t.punct == open ? 1 : t.punct == close ? -1 : 0; }
        }
    }
    void ParseValue(Value& v) {
        const Token t = lex.Next();
        switch (t.kind) {
        case Tok::Number: {
            double d = 0;
            std::string_view n = t.text.front() == '+' ? t.text.substr(1) : t.text;
            std::from_chars(n.data(), n.data() + n.size(), d);
            v.nums.push_back(d);
            break;
        }
        case Tok::String: case Tok::Asset: case Tok::Path: v.strs.emplace_back(t.text); break;
        case Tok::Ident:
            if (t.text == "true") { v.nums.push_back(1); }
            else if (t.text == "false") { v.nums.push_back(0); }
            else if (t.text == "inf" || t.text == "-inf" || t.text == "nan") { v.nums.push_back(0); }
            else if (t.text != "None") { v.strs.emplace_back(t.text); }
            break;
        case Tok::Punct:
            if (t.punct == '(' || t.punct == '[') {
                const char close = t.punct == '(' ? ')' : ']';
                while (!lex.bad && !lex.Accept(close)) {
                    if (lex.Accept(',')) { continue; }
                    if (lex.Peek().kind == Tok::End) { lex.bad = true; return; }
                    ParseValue(v);
                }
            } else if (t.punct == '{') {
                Skip('{', '}');
            } else {
                lex.bad = true;
            }
            break;
        case Tok::End: lex.bad = true; break;
        }
    }
    /// `{ 0: value, 10: value }`: the first sample (no animation yet).
    void ParseTimeSamples(Value& v) {
        if (!lex.Accept('{')) { lex.bad = true; return; }
        bool first = true;
        while (!lex.bad && !lex.Accept('}')) {
            if (lex.Accept(',')) { continue; }
            Value key, sample;
            ParseValue(key);
            if (!lex.Accept(':')) { lex.bad = true; return; }
            ParseValue(sample);
            if (first) { v = std::move(sample), first = false; }
        }
    }
    /// `( key = value ... )` after the opening parenthesis; returns the entries met (list ops: their key).
    std::unordered_map<std::string, Value> ParseMetadata() {
        std::unordered_map<std::string, Value> out;
        while (!lex.bad && !lex.Accept(')')) {
            Token t = lex.Next();
            if (t.kind == Tok::String || (t.kind == Tok::Punct && (t.punct == ';' || t.punct == ','))) { continue; } // doc strings
            if (t.kind != Tok::Ident) { lex.bad = true; break; }
            if (t.text == "prepend" || t.text == "append" || t.text == "add" || t.text == "delete" || t.text == "reorder") { t = lex.Next(); }
            const std::string key(t.text);
            Value v;
            if (lex.Accept('=')) { ParseValue(v); }
            out[key] = std::move(v);
        }
        if ((out.count("references") || out.count("payload") || out.count("subLayers") || out.count("inherits")) && !warnedReferences) {
            Warn("references / payloads / sublayers are not followed"), warnedReferences = true;
        }
        return out;
    }
    void ParseBody(Prim& p) {
        if (!lex.Accept('{')) { lex.bad = true; return; }
        while (!lex.bad && !lex.Accept('}')) {
            Token t = lex.Next();
            if (t.kind == Tok::Punct && t.punct == ';') { continue; }
            if (t.kind != Tok::Ident) { lex.bad = true; return; }
            if (t.text == "def" || t.text == "over" || t.text == "class") {
                Prim& c = p.children.emplace_back();
                c.specifier = std::string(t.text);
                ParsePrim(c, p.path);
                continue;
            }
            if (t.text == "variantSet") {
                lex.Next(); // the name
                if (!lex.Accept('=') || !lex.Accept('{')) { lex.bad = true; return; }
                Skip('{', '}');
                if (!warnedVariants) { Warn("variant sets are not read"), warnedVariants = true; }
                continue;
            }
            if (t.text == "reorder") { lex.Next(); if (lex.Accept('=')) { Value ignored; ParseValue(ignored); } continue; }
            while (t.text == "custom" || t.text == "uniform" || t.text == "varying" || t.text == "prepend" || t.text == "append" || t.text == "add" || t.text == "delete") {
                t = lex.Next();
                if (t.kind != Tok::Ident) { lex.bad = true; return; }
            }
            const bool rel = t.text == "rel";
            const Token name = lex.Next(); // after the type ("float3[]") or "rel"
            if (name.kind != Tok::Ident) { lex.bad = true; return; }
            std::string_view n = name.text;
            Value v;
            bool timeSamples = false, connect = false;
            if (n.size() > 12 && n.substr(n.size() - 12) == ".timeSamples") { n.remove_suffix(12), timeSamples = true; }
            else if (n.size() > 8 && n.substr(n.size() - 8) == ".connect") { n.remove_suffix(8), connect = true; }
            else if (n.size() > 8 && n.substr(n.size() - 8) == ".spline") { n.remove_suffix(7); }
            bool hasValue = false;
            if (lex.Accept('=')) {
                hasValue = true;
                if (timeSamples) { ParseTimeSamples(v); } else { ParseValue(v); }
            }
            std::string interpolation;
            if (lex.Accept('(')) {
                auto meta = ParseMetadata();
                if (auto it = meta.find("interpolation"); it != meta.end() && !it->second.strs.empty()) { interpolation = it->second.strs[0]; }
            }
            const std::string key(n);
            if (connect || rel) {
                p.connections[key] = std::move(v.strs);
                continue;
            }
            Attr& a = p.attrs[key];
            if (hasValue) { a.value = std::move(v), a.set = true; }
            if (!interpolation.empty()) { a.interpolation = std::move(interpolation); }
        }
    }
    void ParsePrim(Prim& p, const std::string& parentPath) {
        Token t = lex.Next();
        if (t.kind == Tok::Ident) { p.type = std::string(t.text), t = lex.Next(); }
        if (t.kind != Tok::String) { lex.bad = true; return; }
        p.name = std::string(t.text);
        p.path = parentPath + "/" + p.name;
        if (lex.Accept('(')) { ParseMetadata(); }
        ParseBody(p);
    }
};

// ---------------------------------------------------------------------------------------------------- to gltf::Model

constexpr float kDeg = 3.14159265358979f / 180.0f;

const Attr* Find(const Prim& p, std::string_view name) {
    const auto it = p.attrs.find(std::string(name));
    return it != p.attrs.end() && it->second.set ? &it->second : nullptr;
}
double Num(const Prim& p, std::string_view name, double fallback) {
    const Attr* a = Find(p, name);
    return a && !a->value.nums.empty() ? a->value.nums[0] : fallback;
}
std::string Str(const Prim& p, std::string_view name) {
    const Attr* a = Find(p, name);
    return a && !a->value.strs.empty() ? a->value.strs[0] : std::string();
}

Mat4 RotationAbout(int axis, float degrees) {
    const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    return Mat4::Rotation(Quat::AxisAngle(axes[axis], degrees * kDeg));
}

/// The prim's local matrix from its xformOpOrder (first op outermost: M = op0 * op1 * ...).
Mat4 LocalMatrix(const Prim& p, std::vector<std::string>& warnings) {
    Mat4 m;
    const Attr* order = Find(p, "xformOpOrder");
    if (!order) { return m; }
    for (std::string op : order->value.strs) {
        bool invert = false;
        if (op.rfind("!invert!", 0) == 0) { op.erase(0, 8), invert = true; }
        if (op == "!resetXformStack!") { warnings.emplace_back("!resetXformStack! is ignored"); continue; }
        const Attr* a = Find(p, op);
        if (!a || op.rfind("xformOp:", 0) != 0) { continue; }
        const std::vector<double>& v = a->value.nums;
        std::string kind = op.substr(8);
        kind = kind.substr(0, kind.find(':'));
        Mat4 t;
        auto n3 = [&](float fallback) { return v.size() >= 3 ? Vec3{float(v[0]), float(v[1]), float(v[2])} : Vec3{fallback, fallback, fallback}; };
        if (kind == "translate") { t = Mat4::Translation(n3(0)); }
        else if (kind == "scale") { t = Mat4::Scale(v.size() == 1 ? Vec3{float(v[0]), float(v[0]), float(v[0])} : n3(1)); }
        else if (kind == "rotateX" || kind == "rotateY" || kind == "rotateZ") { t = RotationAbout(kind[6] - 'X', v.empty() ? 0.0f : float(v[0])); }
        else if (kind.size() == 9 && kind.rfind("rotate", 0) == 0) { // rotateXYZ: X first, so R = Rz * Ry * Rx
            const Vec3 d = n3(0);
            const float deg[3] = {d.x, d.y, d.z};
            for (int k = 0; k < 3; ++k) {
                const int axis = kind[6 + k] - 'X';
                if (axis >= 0 && axis < 3) { t = RotationAbout(axis, deg[axis]) * t; }
            }
        }
        else if (kind == "orient" && v.size() >= 4) { t = Mat4::Rotation(Quat{float(v[1]), float(v[2]), float(v[3]), float(v[0])}.Normalized()); } // (w, x, y, z)
        else if (kind == "transform" && v.size() >= 16) { // row vectors, translation last: the same memory as our column-major
            for (int k = 0; k < 16; ++k) { (&t.m[0][0])[k] = float(v[std::size_t(k)]); }
        }
        else { warnings.emplace_back("xform op " + op + " is not read"); continue; }
        m = m * (invert ? t.Inverse() : t);
    }
    return m;
}

/// One primvar's value for a corner, through its interpolation and optional indices.
struct Primvar {
    const std::vector<double>* vals = nullptr;
    const std::vector<double>* indices = nullptr;
    int comps = 0;
    enum class Mode : std::uint8_t { Constant, Uniform, Vertex, FaceVarying } mode = Mode::Vertex;
    std::size_t count = 0;
    explicit operator bool() const { return vals && count > 0; }
    /// The element index for a corner (-1 when out of range).
    long long Element(std::size_t face, std::size_t corner, std::size_t point) const {
        std::size_t e = mode == Mode::Constant ? 0 : mode == Mode::Uniform ? face : mode == Mode::Vertex ? point : corner;
        if (indices) {
            if (e >= indices->size()) { return -1; }
            e = std::size_t((*indices)[e]);
        }
        return e < count ? (long long)e : -1;
    }
};

Primvar MakePrimvar(const Prim& p, std::initializer_list<std::string_view> names, int comps, std::size_t points, std::size_t corners, std::size_t faces) {
    Primvar pv;
    for (std::string_view name : names) {
        const Attr* a = Find(p, name);
        if (!a || a->value.nums.size() < std::size_t(comps)) { continue; }
        pv.vals = &a->value.nums, pv.comps = comps, pv.count = a->value.nums.size() / std::size_t(comps);
        if (const Attr* ix = Find(p, std::string(name) + ":indices")) { pv.indices = &ix->value.nums; }
        const std::size_t n = pv.indices ? pv.indices->size() : pv.count;
        const std::string& i = a->interpolation;
        pv.mode = i == "faceVarying" ? Primvar::Mode::FaceVarying : i == "uniform" ? Primvar::Mode::Uniform : i == "constant" ? Primvar::Mode::Constant
                : (i == "vertex" || i == "varying") ? Primvar::Mode::Vertex
                : n == points ? Primvar::Mode::Vertex : n == corners ? Primvar::Mode::FaceVarying : n == faces ? Primvar::Mode::Uniform : Primvar::Mode::Constant;
        break;
    }
    return pv;
}

struct Key {
    std::int64_t p, n, t, c;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    std::size_t operator()(const Key& k) const noexcept {
        return std::size_t(k.p) * 0x9E3779B97F4A7C15ull ^ std::size_t(k.n + 1) * 0xC2B2AE3D27D4EB4Full ^ std::size_t(k.t + 1) * 0x165667B19E3779F9ull ^ std::size_t(k.c + 1) * 0x27D4EB2F165667C5ull;
    }
};

struct Converter {
    gltf::Model& out;
    const gltf::FileReader& readFile;
    std::unordered_map<std::string, const Prim*> byPath;
    std::unordered_map<std::string, int> materials, textures;

    void Index(const Prim& p) {
        byPath[p.path] = &p;
        for (const Prim& c : p.children) { Index(c); }
    }
    const Prim* At(std::string path) const {
        path = path.substr(0, path.find('.')); // "/Mat/Shader.outputs:rgb" -> the prim
        const auto it = byPath.find(path);
        return it == byPath.end() ? nullptr : it->second;
    }
    const Prim* Source(const Prim& shader, const std::string& input) const {
        const auto it = shader.connections.find(input);
        return it == shader.connections.end() || it->second.empty() ? nullptr : At(it->second[0]);
    }
    int Texture(const Prim* reader) {
        if (!reader || Str(*reader, "info:id") != "UsdUVTexture") { return -1; }
        std::string file = Str(*reader, "inputs:file");
        if (file.empty()) { return -1; }
        if (file.rfind("./", 0) == 0) { file.erase(0, 2); }
        if (const auto it = textures.find(file); it != textures.end()) { return it->second; }
        gltf::Image image;
        image.uri = file;
        if (readFile) { if (auto bytes = readFile(file)) { image.bytes = std::move(*bytes); } }
        if (image.bytes.empty()) { out.warnings.push_back("texture " + file + " is missing"); }
        out.images.push_back(std::move(image));
        gltf::Texture t;
        t.image = int(out.images.size()) - 1;
        out.textures.push_back(t);
        return textures[file] = int(out.textures.size()) - 1;
    }
    int Material(const std::vector<std::string>& binding) {
        if (binding.empty()) { return -1; }
        const std::string& path = binding[0];
        if (const auto it = materials.find(path); it != materials.end()) { return it->second; }
        const Prim* m = At(path);
        int index = -1;
        if (m) {
            const Prim* surface = Source(*m, "outputs:surface");
            if (!surface) { for (const Prim& c : m->children) { if (Str(c, "info:id") == "UsdPreviewSurface") { surface = &c; break; } } }
            gltf::Material g;
            g.name = m->name;
            g.metallic = 0.0f, g.roughness = 0.5f; // UsdPreviewSurface defaults
            if (surface) {
                const Prim& s = *surface;
                if (const Attr* c = Find(s, "inputs:diffuseColor"); c && c->value.nums.size() >= 3) { g.baseColor = {float(c->value.nums[0]), float(c->value.nums[1]), float(c->value.nums[2]), 1}; }
                else { g.baseColor = {0.18f, 0.18f, 0.18f, 1}; }
                if (const Attr* c = Find(s, "inputs:emissiveColor"); c && c->value.nums.size() >= 3) { g.emissive = {float(c->value.nums[0]), float(c->value.nums[1]), float(c->value.nums[2])}; }
                g.metallic = float(Num(s, "inputs:metallic", 0.0)), g.roughness = float(Num(s, "inputs:roughness", 0.5));
                g.baseColor.w = float(Num(s, "inputs:opacity", 1.0));
                if (const double cut = Num(s, "inputs:opacityThreshold", 0.0); cut > 0) { g.alphaMode = gltf::Material::Alpha::Mask, g.alphaCutoff = float(cut); }
                else if (g.baseColor.w < 1.0f) { g.alphaMode = gltf::Material::Alpha::Blend; }
                if (const int t = Texture(Source(s, "inputs:diffuseColor")); t >= 0) { g.baseColorTexture.texture = t, g.baseColor = {1, 1, 1, g.baseColor.w}; }
                if (const int t = Texture(Source(s, "inputs:normal")); t >= 0) { g.normalTexture.texture = t; }
                if (const int t = Texture(Source(s, "inputs:occlusion")); t >= 0) { g.occlusionTexture.texture = t; }
                if (const int t = Texture(Source(s, "inputs:emissiveColor")); t >= 0) { g.emissiveTexture.texture = t, g.emissive = {1, 1, 1}; }
                if (Source(s, "inputs:metallic") || Source(s, "inputs:roughness")) { out.warnings.push_back("metallic / roughness textures are not read (the factors are used)"); }
            } else {
                out.warnings.push_back("material " + path + " has no UsdPreviewSurface");
            }
            out.materials.push_back(std::move(g));
            index = int(out.materials.size()) - 1;
        } else {
            out.warnings.push_back("material " + path + " is not in the file");
        }
        return materials[path] = index;
    }
    static std::vector<std::string> Binding(const Prim& p) {
        const auto it = p.connections.find("material:binding");
        return it == p.connections.end() ? std::vector<std::string>() : it->second;
    }

    bool Mesh(const Prim& p, int& meshIndex, std::string& error) {
        const Attr* pts = Find(p, "points");
        const Attr* cnt = Find(p, "faceVertexCounts");
        const Attr* idx = Find(p, "faceVertexIndices");
        if (!pts || !cnt || !idx) { return true; } // an empty mesh
        const std::vector<double>& P = pts->value.nums;
        const std::vector<double>& C = cnt->value.nums;
        const std::vector<double>& I = idx->value.nums;
        const std::size_t points = P.size() / 3, faces = C.size(), corners = I.size();
        std::size_t sum = 0;
        for (double c : C) { sum += c > 0 ? std::size_t(c) : 0; }
        if (sum != corners) { error = p.path + ": faceVertexCounts do not add up to faceVertexIndices"; return false; }
        for (double i : I) { if (i < 0 || std::size_t(i) >= points) { error = p.path + ": a face index is out of range"; return false; } }
        const Primvar normals = MakePrimvar(p, {"normals", "primvars:normals"}, 3, points, corners, faces);
        const Primvar uvs = MakePrimvar(p, {"primvars:st", "primvars:st0", "primvars:UVMap", "primvars:uv", "primvars:map1"}, 2, points, corners, faces);
        Primvar colors = MakePrimvar(p, {"primvars:displayColor"}, 3, points, corners, faces);
        const Primvar opacity = MakePrimvar(p, {"primvars:displayOpacity"}, 1, points, corners, faces);
        const bool leftHanded = Str(p, "orientation") == "leftHanded";
        // Materials per face: the mesh's binding, then GeomSubsets' (materialBind family).
        const int meshMaterial = Material(Binding(p));
        std::vector<int> faceMaterial(faces, meshMaterial);
        for (const Prim& s : p.children) {
            if (s.type != "GeomSubset") { continue; }
            const int m = Material(Binding(s));
            if (const Attr* fi = Find(s, "indices"); fi && m >= 0) {
                for (double f : fi->value.nums) { if (f >= 0 && std::size_t(f) < faces) { faceMaterial[std::size_t(f)] = m; } }
            }
        }
        gltf::Mesh mesh;
        mesh.name = p.name;
        std::unordered_map<int, std::size_t> primOf;
        std::vector<std::unordered_map<Key, std::uint32_t, KeyHash>> welds;
        std::vector<std::uint32_t> poly;
        std::size_t corner = 0;
        for (std::size_t f = 0; f < faces; ++f) {
            const std::size_t n = C[f] > 0 ? std::size_t(C[f]) : 0;
            const int material = faceMaterial[f];
            auto [pit, fresh] = primOf.try_emplace(material, mesh.primitives.size());
            if (fresh) { mesh.primitives.emplace_back().material = material, welds.emplace_back(); }
            gltf::Primitive& prim = mesh.primitives[pit->second];
            auto& weld = welds[pit->second];
            const bool useColor = material < 0 && colors;
            poly.clear();
            for (std::size_t k = 0; k < n; ++k, ++corner) {
                const std::size_t pt = std::size_t(I[corner]);
                const Key key{(std::int64_t)pt, normals ? normals.Element(f, corner, pt) : -1, uvs ? uvs.Element(f, corner, pt) : -1,
                              useColor ? colors.Element(f, corner, pt) + ((opacity ? opacity.Element(f, corner, pt) + 1 : 0) << 32) : -1};
                auto [it, added] = weld.try_emplace(key, std::uint32_t(prim.positions.size()));
                if (added) {
                    prim.positions.push_back({float(P[pt * 3]), float(P[pt * 3 + 1]), float(P[pt * 3 + 2])});
                    if (normals) {
                        const auto e = std::size_t(std::max<long long>(key.n, 0)) * 3;
                        Vec3 nv = key.n >= 0 ? Vec3{float((*normals.vals)[e]), float((*normals.vals)[e + 1]), float((*normals.vals)[e + 2])} : Vec3{0, 1, 0};
                        prim.normals.push_back(nv.LengthSquared() > 0 ? nv.Normalized() : Vec3{0, 1, 0});
                    }
                    if (uvs) {
                        const auto e = std::size_t(std::max<long long>(key.t, 0)) * 2;
                        prim.uv0.push_back(key.t >= 0 ? Vec2{float((*uvs.vals)[e]), 1.0f - float((*uvs.vals)[e + 1])} : Vec2{}); // USD's t runs up
                    }
                    if (useColor) {
                        const long long ce = colors.Element(f, corner, pt);
                        const auto e = std::size_t(std::max<long long>(ce, 0)) * 3;
                        const long long oe = opacity ? opacity.Element(f, corner, pt) : -1;
                        prim.colors.push_back({float((*colors.vals)[e]), float((*colors.vals)[e + 1]), float((*colors.vals)[e + 2]), oe >= 0 ? float((*opacity.vals)[std::size_t(oe)]) : 1.0f});
                    }
                }
                poly.push_back(it->second);
            }
            for (std::size_t k = 2; k < poly.size(); ++k) { // fan; left-handed faces wind the other way
                if (leftHanded) { prim.indices.insert(prim.indices.end(), {poly[0], poly[k], poly[k - 1]}); }
                else { prim.indices.insert(prim.indices.end(), {poly[0], poly[k - 1], poly[k]}); }
            }
        }
        for (gltf::Primitive& prim : mesh.primitives) {
            if (!prim.colors.empty()) { prim.colors.resize(prim.positions.size(), Vec4{1, 1, 1, 1}); }
            for (const Vec3& v : prim.positions) { prim.bounds.Add(v); }
        }
        std::erase_if(mesh.primitives, [](const gltf::Primitive& prim) { return prim.indices.empty(); });
        if (mesh.primitives.empty()) { return true; }
        out.meshes.push_back(std::move(mesh));
        meshIndex = int(out.meshes.size()) - 1;
        return true;
    }

    /// A node for each drawable / grouping prim (not materials, shaders, classes or invisible / guide prims).
    int Node(const Prim& p, int parent, std::string& error) {
        if (p.specifier == "class" || p.type == "Material" || p.type == "Shader" || p.type == "NodeGraph" || p.type == "GeomSubset") { return -1; }
        if (Str(p, "visibility") == "invisible") { return -1; }
        if (const std::string purpose = Str(p, "purpose"); purpose == "guide" || purpose == "proxy") { return -1; }
        gltf::Node n;
        n.name = p.name;
        n.parent = parent;
        gltf::SetMatrix(n, LocalMatrix(p, out.warnings));
        if (p.type == "Mesh") {
            int mesh = -1;
            if (!Mesh(p, mesh, error)) { return -2; }
            n.mesh = mesh;
        } else if (!p.type.empty() && p.type != "Xform" && p.type != "Scope" && p.type != "SkelRoot") {
            out.warnings.push_back(p.type + " prims are not read");
        }
        out.nodes.push_back(std::move(n));
        const int self = int(out.nodes.size()) - 1;
        for (const Prim& c : p.children) {
            const int child = Node(c, self, error);
            if (child == -2) { return -2; }
            if (child >= 0) { out.nodes[std::size_t(self)].children.push_back(child); }
        }
        return self;
    }
};

bool Fail(std::string* error, std::string message) {
    if (error) { *error = std::move(message); }
    return false;
}

bool LoadText(std::string_view text, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    if (text.substr(0, 5) != "#usda") { return Fail(error, "not a USDA file (no #usda header)"); }
    Parser parser{Lexer{text}, out.warnings};
    Prim root;
    std::unordered_map<std::string, Value> stage;
    if (parser.lex.Accept('(')) { stage = parser.ParseMetadata(); }
    while (!parser.lex.bad) {
        const Token t = parser.lex.Next();
        if (t.kind == Tok::End) { break; }
        if (t.kind != Tok::Ident || (t.text != "def" && t.text != "over" && t.text != "class")) { parser.lex.bad = true; break; }
        Prim& p = root.children.emplace_back();
        p.specifier = std::string(t.text);
        parser.ParsePrim(p, "");
    }
    if (parser.lex.bad) { return Fail(error, "syntax error near byte " + std::to_string(parser.lex.at)); }
    Converter conv{out, readFile, {}, {}, {}};
    conv.Index(root);
    // Stage: Z-up turned to glTF's Y-up and metersPerUnit (USD's fallback is centimetres) applied by one root node.
    const auto up = stage.find("upAxis");
    const bool zUp = up != stage.end() && !up->second.strs.empty() && up->second.strs[0] == "Z";
    const auto mpu = stage.find("metersPerUnit");
    const float meters = mpu != stage.end() && !mpu->second.nums.empty() ? float(mpu->second.nums[0]) : 0.01f;
    int top = -1;
    if (zUp || meters != 1.0f) {
        gltf::Node n;
        n.name = "stage";
        n.rotation = zUp ? Quat::AxisAngle({1, 0, 0}, -90.0f * kDeg) : Quat{};
        n.scale = {meters, meters, meters};
        out.nodes.push_back(std::move(n));
        top = 0;
        out.roots.push_back(0);
    }
    std::string problem;
    for (const Prim& p : root.children) {
        const int n = conv.Node(p, top, problem);
        if (n == -2) { return Fail(error, problem); }
        if (n < 0) { continue; }
        if (top >= 0) { out.nodes[std::size_t(top)].children.push_back(n); } else { out.roots.push_back(n); }
    }
    std::sort(out.warnings.begin(), out.warnings.end());
    out.warnings.erase(std::unique(out.warnings.begin(), out.warnings.end()), out.warnings.end());
    if (out.meshes.empty()) { return Fail(error, "no meshes in the file"); }
    gltf::UpdateWorld(out);
    return true;
}

// ---------------------------------------------------------------------------------------------------- USDZ (zip)

std::uint32_t U32(const std::byte* p) { return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24; }
std::uint16_t U16(const std::byte* p) { return std::uint16_t(std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8); }

bool LoadZip(std::span<const std::byte> bytes, gltf::Model& out, std::string* error) {
    if (bytes.size() < 22) { return Fail(error, "not a USDZ (zip) file"); }
    std::size_t eocd = std::string_view::npos;
    for (std::size_t i = bytes.size() - 22 + 1; i-- > 0 && bytes.size() - i <= 22 + 65535;) {
        if (U32(bytes.data() + i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd == std::string_view::npos) { return Fail(error, "not a USDZ (zip) file: no end of central directory"); }
    const std::size_t entries = U16(bytes.data() + eocd + 10);
    std::size_t at = U32(bytes.data() + eocd + 16);
    std::unordered_map<std::string, std::span<const std::byte>> files;
    std::string layer;
    for (std::size_t e = 0; e < entries; ++e) {
        if (at + 46 > bytes.size() || U32(bytes.data() + at) != 0x02014b50u) { return Fail(error, "USDZ: broken central directory"); }
        const std::byte* c = bytes.data() + at;
        const std::uint16_t method = U16(c + 10), nameLen = U16(c + 28), extraLen = U16(c + 30), commentLen = U16(c + 32);
        const std::uint32_t size = U32(c + 20), local = U32(c + 42);
        if (at + 46 + nameLen > bytes.size()) { return Fail(error, "USDZ: broken central directory"); }
        const std::string name(reinterpret_cast<const char*>(c + 46), nameLen);
        at += 46 + std::size_t(nameLen) + extraLen + commentLen;
        if (std::size_t(local) + 30 > bytes.size() || U32(bytes.data() + local) != 0x04034b50u) { return Fail(error, "USDZ: broken entry " + name); }
        const std::size_t data = std::size_t(local) + 30 + U16(bytes.data() + local + 26) + U16(bytes.data() + local + 28);
        if (data + size > bytes.size()) { return Fail(error, "USDZ: entry " + name + " runs past the end"); }
        if (method != 0) { out.warnings.push_back("USDZ entry " + name + " is compressed (the format requires stored files): skipped"); continue; }
        files[name] = bytes.subspan(data, size);
        const std::size_t dot = name.find_last_of('.');
        const std::string ext = dot == std::string::npos ? "" : name.substr(dot + 1);
        if (layer.empty() && (ext == "usda" || ext == "usdc" || ext == "usd")) { layer = name; } // the first layer is the root
    }
    if (layer.empty()) { return Fail(error, "USDZ: no .usda / .usdc layer inside"); }
    const std::string folder = layer.substr(0, layer.find_last_of('/') + 1);
    const gltf::FileReader inside = [&](std::string_view rel) -> std::optional<ByteBuffer> {
        for (const std::string& name : {folder + std::string(rel), std::string(rel)}) {
            if (const auto it = files.find(name); it != files.end()) { return ByteBuffer(it->second.begin(), it->second.end()); }
        }
        return std::nullopt;
    };
    return Load(files[layer], layer, inside, out, error);
}

} // namespace

bool Load(std::span<const std::byte> bytes, std::string_view fileName, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const std::size_t dot = fileName.find_last_of('.');
    std::string ext(dot == std::string_view::npos ? std::string_view() : fileName.substr(dot + 1));
    for (char& c : ext) { c = char(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    if (ext == "usdz" || text.substr(0, 2) == "PK") { return LoadZip(bytes, out, error); }
    if (text.substr(0, 8) == "PXR-USDC") { return Fail(error, "binary USD (crate) files are not read yet: save it as .usda"); }
    return LoadText(text, readFile, out, error);
}

} // namespace macro::usd
