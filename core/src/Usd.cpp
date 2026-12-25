#include "macro/core/Usd.hpp"
#include "macro/core/render/Shapes.hpp"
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
    std::vector<std::pair<double, Value>> samples; ///< time samples (time codes), in order; `value` = the default or the first
    std::string interpolation; ///< primvars: "vertex", "faceVarying", ...
    int elementSize = 1;       ///< primvars: values per element (skel:jointIndices / jointWeights: influences per point)
    bool set = false;
};

struct Prim {
    std::string specifier, type, name, path;
    std::unordered_map<std::string, Attr> attrs;
    std::unordered_map<std::string, std::vector<std::string>> connections; ///< "inputs:diffuseColor" -> source paths
    std::vector<Prim> children;
    // Composition arcs (resolved by Compose, then cleared):
    std::vector<std::pair<std::string, std::string>> references; ///< (asset, prim path); references and payloads alike; asset "" = this layer
    std::vector<std::string> inherits, specializes; ///< class prims of this layer (inherits: stronger than variants; specializes: weakest)
    std::vector<std::pair<std::string, std::string>> variantSelection; ///< (set, chosen variant)
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, Prim>>>> variantSets; ///< set -> (variant, its opinions)
};

struct Parser {
    Lexer lex;
    std::vector<std::string>& warnings;
    bool warnedReferences = false;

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
    /// `{ 0: value, 10: value }`.
    void ParseTimeSamples(std::vector<std::pair<double, Value>>& samples) {
        if (!lex.Accept('{')) { lex.bad = true; return; }
        while (!lex.bad && !lex.Accept('}')) {
            if (lex.Accept(',')) { continue; }
            Value key, sample;
            ParseValue(key);
            if (!lex.Accept(':')) { lex.bad = true; return; }
            ParseValue(sample);
            samples.emplace_back(key.nums.empty() ? 0.0 : key.nums[0], std::move(sample));
        }
        std::stable_sort(samples.begin(), samples.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    /// `( key = value ... )` after the opening parenthesis; returns the entries met (list ops: their key).
    /// `@asset@</path> (offset = 1)` or a list of them (references, payload, subLayers): (asset, path) pairs.
    void ParseArcs(std::vector<std::pair<std::string, std::string>>& arcs) {
        const bool list = lex.Accept('[');
        do {
            const Token t = lex.Peek();
            if (t.kind == Tok::Asset) { lex.Next(), arcs.emplace_back(std::string(t.text), std::string()); }
            else if (t.kind == Tok::Path) { lex.Next(); if (!arcs.empty() && arcs.back().second.empty() && !arcs.back().first.empty()) { arcs.back().second = std::string(t.text); } else { arcs.emplace_back(std::string(), std::string(t.text)); } }
            else if (t.kind == Tok::Punct && t.punct == '(') { lex.Next(), Skip('(', ')'); }
            else if (t.kind == Tok::Punct && t.punct == ',') { lex.Next(); }
            else if (t.kind == Tok::Ident && t.text == "None") { lex.Next(); }
            else { break; }
        } while (!lex.bad && (list || lex.Peek().kind == Tok::Path || (lex.Peek().kind == Tok::Punct && lex.Peek().punct == '(')));
        if (list && !lex.Accept(']')) { lex.bad = true; }
    }
    /// `( key = value ... )` after the opening parenthesis; returns the entries met (list ops: their key). Composition
    /// arcs go to `arcs` (references / payload / subLayers) and `variants` (the selection dictionary).
    std::unordered_map<std::string, Value> ParseMetadata(std::vector<std::pair<std::string, std::string>>* arcs = nullptr,
                                                         std::vector<std::pair<std::string, std::string>>* variants = nullptr, Prim* classes = nullptr) {
        std::unordered_map<std::string, Value> out;
        while (!lex.bad && !lex.Accept(')')) {
            Token t = lex.Next();
            if (t.kind == Tok::String || (t.kind == Tok::Punct && (t.punct == ';' || t.punct == ','))) { continue; } // doc strings
            if (t.kind != Tok::Ident) { lex.bad = true; break; }
            const bool deleted = t.text == "delete";
            if (t.text == "prepend" || t.text == "append" || t.text == "add" || t.text == "delete" || t.text == "reorder") { t = lex.Next(); }
            const std::string key(t.text);
            Value v;
            if (!lex.Accept('=')) { out[key]; continue; }
            if (key == "inherits" || key == "specializes") {
                std::vector<std::pair<std::string, std::string>> found;
                ParseArcs(found);
                if (classes && !deleted) { for (const auto& f : found) { (key == "inherits" ? classes->inherits : classes->specializes).push_back(f.second); } }
                continue;
            }
            if (key == "references" || key == "payload" || key == "subLayers") {
                std::vector<std::pair<std::string, std::string>> found;
                ParseArcs(found);
                if (arcs && !deleted) { arcs->insert(arcs->end(), found.begin(), found.end()); }
                continue;
            }
            if (key == "variants" && lex.Accept('{')) { // { string set = "variant" ... }
                while (!lex.bad && !lex.Accept('}')) {
                    Token a = lex.Next();
                    if (a.kind == Tok::Punct && (a.punct == ';' || a.punct == ',')) { continue; }
                    if (a.kind == Tok::Ident) { a = lex.Next(); } // (the "string" type)
                    if (a.kind != Tok::Ident && a.kind != Tok::String) { lex.bad = true; break; }
                    const std::string set(a.text);
                    if (!lex.Accept('=')) { lex.bad = true; break; }
                    const Token b = lex.Next();
                    if (variants && b.kind == Tok::String) { variants->emplace_back(set, std::string(b.text)); }
                }
                continue;
            }
            ParseValue(v);
            out[key] = std::move(v);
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
            if (t.text == "variantSet") { // variantSet "set" = { "variant" (metadata) { body } ... }
                const Token name = lex.Next();
                if (name.kind != Tok::String || !lex.Accept('=') || !lex.Accept('{')) { lex.bad = true; return; }
                auto& set = p.variantSets.emplace_back(std::string(name.text), std::vector<std::pair<std::string, Prim>>()).second;
                while (!lex.bad && !lex.Accept('}')) {
                    const Token v = lex.Next();
                    if (v.kind != Tok::String) { lex.bad = true; return; }
                    Prim body;
                    body.path = p.path, body.name = p.name;
                    if (lex.Accept('(')) { ParseMetadata(&body.references, &body.variantSelection); }
                    ParseBody(body);
                    set.emplace_back(std::string(v.text), std::move(body));
                }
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
            std::vector<std::pair<double, Value>> samples;
            if (lex.Accept('=')) {
                hasValue = true;
                if (timeSamples) { ParseTimeSamples(samples); } else { ParseValue(v); }
            }
            std::string interpolation;
            int elementSize = 0;
            if (lex.Accept('(')) {
                auto meta = ParseMetadata();
                if (auto it = meta.find("interpolation"); it != meta.end() && !it->second.strs.empty()) { interpolation = it->second.strs[0]; }
                if (auto it = meta.find("elementSize"); it != meta.end() && !it->second.nums.empty()) { elementSize = int(it->second.nums[0]); }
            }
            const std::string key(n);
            if (connect || rel) {
                p.connections[key] = std::move(v.strs);
                continue;
            }
            Attr& a = p.attrs[key];
            if (timeSamples && !samples.empty()) {
                if (!a.set) { a.value = samples.front().second, a.set = true; }
                a.samples = std::move(samples);
            } else if (hasValue && !timeSamples) { a.value = std::move(v), a.set = true; }
            if (!interpolation.empty()) { a.interpolation = std::move(interpolation); }
            if (elementSize > 0) { a.elementSize = elementSize; }
        }
    }
    void ParsePrim(Prim& p, const std::string& parentPath) {
        Token t = lex.Next();
        if (t.kind == Tok::Ident) { p.type = std::string(t.text), t = lex.Next(); }
        if (t.kind != Tok::String) { lex.bad = true; return; }
        p.name = std::string(t.text);
        p.path = parentPath + "/" + p.name;
        if (lex.Accept('(')) { ParseMetadata(&p.references, &p.variantSelection, &p); }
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
/// An attribute's value at time code `t`: linear between its samples (held before the first / after the last).
std::vector<double> SampleAt(const Attr& a, double t) {
    if (a.samples.empty()) { return a.value.nums; }
    if (t <= a.samples.front().first) { return a.samples.front().second.nums; }
    if (t >= a.samples.back().first) { return a.samples.back().second.nums; }
    std::size_t i = 1;
    while (a.samples[i].first < t) { ++i; }
    const auto& [t0, v0] = a.samples[i - 1];
    const auto& [t1, v1] = a.samples[i];
    const double f = (t - t0) / std::max(t1 - t0, 1e-9);
    std::vector<double> out = v0.nums;
    for (std::size_t k = 0; k < out.size() && k < v1.nums.size(); ++k) { out[k] += (v1.nums[k] - out[k]) * f; }
    return out;
}

/// The time codes at which any of the prim's transform ops has a sample (sorted, unique).
std::vector<double> XformTimes(const Prim& p) {
    std::vector<double> times;
    const auto it = p.attrs.find("xformOpOrder");
    if (it == p.attrs.end()) { return times; }
    for (std::string op : it->second.value.strs) {
        if (op.rfind("!invert!", 0) == 0) { op.erase(0, 8); }
        const auto a = p.attrs.find(op);
        if (a != p.attrs.end() && a->second.samples.size() > 1) { for (const auto& s : a->second.samples) { times.push_back(s.first); } }
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());
    return times;
}

Mat4 LocalMatrix(const Prim& p, std::vector<std::string>& warnings, double time = 0.0, bool atTime = false) {
    Mat4 m;
    const Attr* order = Find(p, "xformOpOrder");
    if (!order) { return m; }
    for (std::string op : order->value.strs) {
        bool invert = false;
        if (op.rfind("!invert!", 0) == 0) { op.erase(0, 8), invert = true; }
        if (op == "!resetXformStack!") { warnings.emplace_back("!resetXformStack! is ignored"); continue; }
        const Attr* a = Find(p, op);
        if (!a || op.rfind("xformOp:", 0) != 0) { continue; }
        const std::vector<double> v = atTime ? SampleAt(*a, time) : a->value.nums;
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

Mat4 MatrixAt(const std::vector<double>& v, std::size_t i) { // row vectors, translation last: our column-major memory
    Mat4 m;
    if (v.size() >= (i + 1) * 16) { for (int k = 0; k < 16; ++k) { (&m.m[0][0])[k] = float(v[i * 16 + std::size_t(k)]); } }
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
            const double i = (*indices)[e];
            if (!(i >= 0.0 && i < double(count))) { return -1; } // (negative / huge / NaN: no undefined cast)
            e = std::size_t(i);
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
    double timeCodesPerSecond = 24.0;
    gltf::Animation animation; ///< every animated transform of the stage, as one clip
    // UsdSkel: the skeleton and animation bound where the traversal is (skel:skeleton / skel:animationSource are
    // inherited down the tree), the skeletons met, and the meshes to bind once every skeleton has its joint nodes.
    std::string boundSkeleton, boundAnimation;
    struct Skeleton { std::vector<std::string> joints; std::vector<int> nodes; std::vector<Mat4> bind; };
    std::unordered_map<std::string, Skeleton> skeletons;
    struct PendingSkin { int node; std::string skeleton; Mat4 geomBind; };
    std::vector<PendingSkin> pendingSkins;

    static std::vector<std::string> JointNames(const Prim& skel) {
        const auto it = skel.attrs.find("joints");
        return it == skel.attrs.end() ? std::vector<std::string>() : it->second.value.strs;
    }
    /// Joint nodes (children of the skeleton's node) in rest pose, and the animation's keys on them.
    void BuildSkeleton(const Prim& p, int skelNode) {
        Skeleton sk;
        sk.joints = JointNames(p);
        const Attr* bind = Find(p, "bindTransforms");
        const Attr* rest = Find(p, "restTransforms");
        std::unordered_map<std::string, int> byName;
        for (std::size_t j = 0; j < sk.joints.size(); ++j) {
            const std::string& name = sk.joints[j];
            const std::size_t slash = name.find_last_of('/');
            const auto parent = slash == std::string::npos ? byName.end() : byName.find(name.substr(0, slash));
            const int parentNode = parent == byName.end() ? skelNode : parent->second;
            const Mat4 bindJ = bind ? MatrixAt(bind->value.nums, j) : Mat4{};
            Mat4 local = rest && rest->value.nums.size() >= (j + 1) * 16 ? MatrixAt(rest->value.nums, j) : bindJ;
            if (!(rest && rest->value.nums.size() >= (j + 1) * 16) && parent != byName.end()) { // rest from binds: inverse(parent bind) * bind
                local = (bind ? MatrixAt(bind->value.nums, std::size_t(std::find(sk.joints.begin(), sk.joints.end(), name.substr(0, slash)) - sk.joints.begin())) : Mat4{}).Inverse() * bindJ;
            }
            gltf::Node n;
            n.name = name.substr(slash == std::string::npos ? 0 : slash + 1);
            n.parent = parentNode;
            gltf::SetMatrix(n, local);
            out.nodes.push_back(std::move(n));
            const int self = int(out.nodes.size()) - 1;
            out.nodes[std::size_t(parentNode)].children.push_back(self);
            byName[name] = self, sk.nodes.push_back(self), sk.bind.push_back(bindJ);
        }
        std::string animPath = boundAnimation;
        if (const auto it = p.connections.find("skel:animationSource"); it != p.connections.end() && !it->second.empty()) { animPath = it->second[0]; }
        if (const auto a = byPath.find(animPath); a != byPath.end() && a->second->type == "SkelAnimation") { Animate(*a->second, sk); }
        skeletons[p.path] = std::move(sk);
    }
    /// SkelAnimation: per joint translation / rotation / scale arrays (time-sampled or constant).
    void Animate(const Prim& anim, const Skeleton& sk) {
        const std::vector<std::string> names = JointNames(anim);
        std::vector<int> nodeOf(names.size(), -1);
        for (std::size_t j = 0; j < names.size(); ++j) {
            const auto it = std::find(sk.joints.begin(), sk.joints.end(), names[j]);
            if (it != sk.joints.end()) { nodeOf[j] = sk.nodes[std::size_t(it - sk.joints.begin())]; }
        }
        const std::pair<const char*, gltf::AnimationChannel::Path> channels[] = {{"translations", gltf::AnimationChannel::Path::Translation},
                                                                                 {"rotations", gltf::AnimationChannel::Path::Rotation}, {"scales", gltf::AnimationChannel::Path::Scale}};
        for (const auto& [attrName, path] : channels) {
            const Attr* a = Find(anim, attrName);
            if (!a) { continue; }
            const int comps = path == gltf::AnimationChannel::Path::Rotation ? 4 : 3;
            auto element = [&](const std::vector<double>& v, std::size_t j, float* outv) {
                for (int c = 0; c < comps; ++c) { outv[c] = v.size() >= (j + 1) * std::size_t(comps) ? float(v[j * std::size_t(comps) + std::size_t(c)]) : 0.0f; }
                if (comps == 4) { const float w = outv[0]; outv[0] = outv[1], outv[1] = outv[2], outv[2] = outv[3], outv[3] = w; } // (w, x, y, z) -> x, y, z, w
            };
            for (std::size_t j = 0; j < names.size(); ++j) {
                if (nodeOf[j] < 0) { continue; }
                gltf::Node& n = out.nodes[std::size_t(nodeOf[j])];
                float v[4];
                element(a->value.nums, j, v); // the default / first sample: the pose shown without playing
                if (path == gltf::AnimationChannel::Path::Translation) { n.translation = {v[0], v[1], v[2]}; }
                else if (path == gltf::AnimationChannel::Path::Rotation) { n.rotation = Quat{v[0], v[1], v[2], v[3]}.Normalized(); }
                else { n.scale = {v[0], v[1], v[2]}; }
                if (a->samples.size() < 2) { continue; }
                gltf::AnimationSampler smp;
                smp.components = comps;
                for (const auto& [t, val] : a->samples) {
                    const float seconds = float(t / std::max(timeCodesPerSecond, 1e-6));
                    smp.times.push_back(seconds);
                    element(val.nums, j, v);
                    smp.values.insert(smp.values.end(), v, v + comps);
                    animation.duration = std::max(animation.duration, seconds);
                }
                animation.samplers.push_back(std::move(smp));
                animation.channels.push_back({nodeOf[j], int(animation.samplers.size()) - 1, path});
            }
        }
    }
    /// The bound SkelAnimation's blendShapeWeights on this mesh node (as a morph weights channel, in the mesh's order).
    void AnimateBlendShapes(int node) {
        gltf::Node& n = out.nodes[std::size_t(node)];
        const gltf::Mesh& mesh = out.meshes[std::size_t(n.mesh)];
        n.weights = mesh.weights;
        if (mesh.targetNames.empty()) { return; }
        const auto a = byPath.find(boundAnimation);
        if (a == byPath.end()) { return; }
        const Attr* names = Find(*a->second, "blendShapes");
        const Attr* w = Find(*a->second, "blendShapeWeights");
        if (!names || !w) { return; }
        std::vector<int> slot(names->value.strs.size(), -1); // animation entry -> the mesh's target
        for (std::size_t i = 0; i < slot.size(); ++i) {
            const auto it = std::find(mesh.targetNames.begin(), mesh.targetNames.end(), names->value.strs[i]);
            if (it != mesh.targetNames.end()) { slot[i] = int(it - mesh.targetNames.begin()); }
        }
        auto weightsOf = [&](const std::vector<double>& v) {
            std::vector<float> out(mesh.targetNames.size(), 0.0f);
            for (std::size_t i = 0; i < slot.size() && i < v.size(); ++i) { if (slot[i] >= 0) { out[std::size_t(slot[i])] = float(v[i]); } }
            return out;
        };
        n.weights = weightsOf(w->value.nums);
        if (w->samples.size() < 2) { return; }
        gltf::AnimationSampler smp;
        smp.components = int(mesh.targetNames.size());
        for (const auto& [t, v] : w->samples) {
            const float seconds = float(t / std::max(timeCodesPerSecond, 1e-6));
            smp.times.push_back(seconds);
            const std::vector<float> ws = weightsOf(v.nums);
            smp.values.insert(smp.values.end(), ws.begin(), ws.end());
            animation.duration = std::max(animation.duration, seconds);
        }
        animation.samplers.push_back(std::move(smp));
        animation.channels.push_back({node, int(animation.samplers.size()) - 1, gltf::AnimationChannel::Path::Weights});
    }

    /// Per point: the 4 strongest (joint, weight) influences, joints mapped through the mesh's own joint order.
    bool SkinWeights(const Prim& mesh, std::size_t points, std::vector<std::array<std::uint16_t, 4>>& joints, std::vector<Vec4>& weights) {
        const Attr* ji = Find(mesh, "primvars:skel:jointIndices");
        const Attr* jw = Find(mesh, "primvars:skel:jointWeights");
        const auto skel = byPath.find(boundSkeleton);
        if (!ji || !jw || skel == byPath.end()) { return false; }
        const std::vector<std::string> skelJoints = JointNames(*skel->second);
        std::vector<int> remap; // mesh joint index -> skeleton joint index (skel:joints: a subset in its own order)
        if (const Attr* mj = Find(mesh, "skel:joints"); mj && !mj->value.strs.empty()) {
            for (const std::string& n : mj->value.strs) {
                const auto it = std::find(skelJoints.begin(), skelJoints.end(), n);
                remap.push_back(it == skelJoints.end() ? 0 : int(it - skelJoints.begin()));
            }
        }
        if (ji->elementSize > 64 || points > (std::size_t(1) << 26)) { return false; } // (hostile sizes: no overflowing index maths)
        const std::size_t size = std::size_t(std::max(ji->elementSize, 1));
        const bool constant = ji->interpolation == "constant" || ji->value.nums.size() == size;
        joints.assign(points, {0, 0, 0, 0}), weights.assign(points, Vec4{1, 0, 0, 0});
        for (std::size_t pt = 0; pt < points; ++pt) {
            const std::size_t base = (constant ? 0 : pt) * size;
            if (base + size > ji->value.nums.size() || base + size > jw->value.nums.size()) { break; }
            std::vector<std::pair<float, int>> inf;
            for (std::size_t k = 0; k < size; ++k) {
                const double raw = ji->value.nums[base + k];
                int j = raw >= 0.0 && raw < 65536.0 ? int(raw) : 0; // (NaN / huge values: no undefined conversion)
                if (!remap.empty()) { j = j >= 0 && std::size_t(j) < remap.size() ? remap[std::size_t(j)] : 0; }
                inf.emplace_back(float(jw->value.nums[base + k]), j);
            }
            std::partial_sort(inf.begin(), inf.begin() + std::ptrdiff_t(std::min<std::size_t>(4, inf.size())), inf.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            float sum = 0.0f;
            for (std::size_t k = 0; k < std::min<std::size_t>(4, inf.size()); ++k) { sum += inf[k].first; }
            Vec4 w{0, 0, 0, 0};
            for (std::size_t k = 0; k < std::min<std::size_t>(4, inf.size()); ++k) { joints[pt][k] = std::uint16_t(std::max(inf[k].second, 0)); (&w.x)[k] = sum > 0 ? inf[k].first / sum : (k == 0 ? 1.0f : 0.0f); }
            weights[pt] = w;
        }
        return true;
    }

    /// Transform op time samples -> TRS keys for node `node` (the local matrix decomposed at every sampled time).
    void AnimateXform(const Prim& p, int node) {
        const std::vector<double> times = XformTimes(p);
        if (times.size() < 2) { return; }
        gltf::AnimationSampler tr, ro, sc;
        tr.components = 3, ro.components = 4, sc.components = 3;
        for (const double t : times) {
            gltf::Node key;
            gltf::SetMatrix(key, LocalMatrix(p, out.warnings, t, true));
            const float seconds = float(t / std::max(timeCodesPerSecond, 1e-6));
            for (gltf::AnimationSampler* s : {&tr, &ro, &sc}) { s->times.push_back(seconds); }
            tr.values.insert(tr.values.end(), {key.translation.x, key.translation.y, key.translation.z});
            ro.values.insert(ro.values.end(), {key.rotation.x, key.rotation.y, key.rotation.z, key.rotation.w});
            sc.values.insert(sc.values.end(), {key.scale.x, key.scale.y, key.scale.z});
            animation.duration = std::max(animation.duration, seconds);
        }
        const std::pair<gltf::AnimationSampler*, gltf::AnimationChannel::Path> parts[] = {
            {&tr, gltf::AnimationChannel::Path::Translation}, {&ro, gltf::AnimationChannel::Path::Rotation}, {&sc, gltf::AnimationChannel::Path::Scale}};
        for (const auto& [s, path] : parts) {
            animation.samplers.push_back(std::move(*s));
            animation.channels.push_back({node, int(animation.samplers.size()) - 1, path});
        }
    }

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
        for (double c : C) { sum += c > 0 && c < 4294967296.0 ? std::size_t(c) : (c > 0 ? std::size_t(1) << 40 : 0); } // (NaN / huge: no undefined casts)
        if (sum != corners) { error = p.path + ": faceVertexCounts do not add up to faceVertexIndices"; return false; }
        for (double i : I) { if (!(i >= 0 && i < double(points))) { error = p.path + ": a face index is out of range"; return false; } }
        const Primvar normals = MakePrimvar(p, {"normals", "primvars:normals"}, 3, points, corners, faces);
        const Primvar uvs = MakePrimvar(p, {"primvars:st", "primvars:st0", "primvars:UVMap", "primvars:uv", "primvars:map1"}, 2, points, corners, faces);
        Primvar colors = MakePrimvar(p, {"primvars:displayColor"}, 3, points, corners, faces);
        const Primvar opacity = MakePrimvar(p, {"primvars:displayOpacity"}, 1, points, corners, faces);
        const bool leftHanded = Str(p, "orientation") == "leftHanded";
        std::vector<std::array<std::uint16_t, 4>> skinJoints;
        std::vector<Vec4> skinWeights;
        const bool skinned = !boundSkeleton.empty() && SkinWeights(p, points, skinJoints, skinWeights);
        // UsdSkel blend shapes: per point position (and normal) offsets of each target, sparse through pointIndices.
        std::vector<std::vector<Vec3>> shapePos, shapeNrm;
        std::vector<std::string> shapeNames;
        if (const Attr* names = Find(p, "skel:blendShapes"); names && p.connections.count("skel:blendShapeTargets")) {
            const auto& targets = p.connections.at("skel:blendShapeTargets");
            for (std::size_t k = 0; k < names->value.strs.size() && k < targets.size(); ++k) {
                const auto bs = byPath.find(targets[k]);
                if (bs == byPath.end()) { continue; }
                const Attr* off = Find(*bs->second, "offsets");
                const Attr* nof = Find(*bs->second, "normalOffsets");
                const Attr* pix = Find(*bs->second, "pointIndices");
                if (!off) { continue; }
                std::vector<Vec3> dp(points), dn(nof ? points : 0);
                const std::size_t n = off->value.nums.size() / 3;
                for (std::size_t i = 0; i < n; ++i) {
                    const double want = pix && i < pix->value.nums.size() ? pix->value.nums[i] : double(i);
                    if (!(want >= 0.0 && want < double(points))) { continue; }
                    const std::size_t pt = std::size_t(want);
                    if (pt >= points) { continue; }
                    dp[pt] = {float(off->value.nums[i * 3]), float(off->value.nums[i * 3 + 1]), float(off->value.nums[i * 3 + 2])};
                    if (nof && nof->value.nums.size() >= (i + 1) * 3) { dn[pt] = {float(nof->value.nums[i * 3]), float(nof->value.nums[i * 3 + 1]), float(nof->value.nums[i * 3 + 2])}; }
                }
                shapePos.push_back(std::move(dp)), shapeNrm.push_back(std::move(dn)), shapeNames.push_back(names->value.strs[k]);
            }
        }
        // Materials per face: the mesh's binding, then GeomSubsets' (materialBind family).
        const int meshMaterial = Material(Binding(p));
        std::vector<int> faceMaterial(faces, meshMaterial);
        for (const Prim& s : p.children) {
            if (s.type != "GeomSubset") { continue; }
            const int m = Material(Binding(s));
            if (const Attr* fi = Find(s, "indices"); fi && m >= 0) {
                for (double f : fi->value.nums) { if (f >= 0 && f < double(faces)) { faceMaterial[std::size_t(f)] = m; } }
            }
        }
        gltf::Mesh mesh;
        mesh.name = p.name;
        std::unordered_map<int, std::size_t> primOf;
        std::vector<std::unordered_map<Key, std::uint32_t, KeyHash>> welds;
        std::vector<std::uint32_t> poly;
        std::size_t corner = 0;
        for (std::size_t f = 0; f < faces; ++f) {
            const std::size_t n = C[f] > 0 && C[f] < 4294967296.0 ? std::size_t(C[f]) : 0;
            const int material = faceMaterial[f];
            auto [pit, fresh] = primOf.try_emplace(material, mesh.primitives.size());
            if (fresh) { mesh.primitives.emplace_back().material = material, welds.emplace_back(), mesh.primitives.back().targets.resize(shapePos.size()); }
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
                    if (skinned) { prim.joints.push_back(skinJoints[pt]), prim.weights.push_back(skinWeights[pt]); }
                    for (std::size_t k = 0; k < shapePos.size(); ++k) {
                        prim.targets[k].positions.push_back(shapePos[k][pt]);
                        if (!shapeNrm[k].empty()) { prim.targets[k].normals.push_back(shapeNrm[k][pt]); }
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
        mesh.targetNames = shapeNames, mesh.weights.assign(shapeNames.size(), 0.0f);
        out.meshes.push_back(std::move(mesh));
        meshIndex = int(out.meshes.size()) - 1;
        return true;
    }

    /// UsdGeom's implicit shapes (Cube, Sphere, Cylinder, Cone, Capsule, Plane) as meshes, with their axis.
    int Gprim(const Prim& p) {
        const char axis = Str(p, "axis").empty() ? (p.type == "Plane" ? 'Z' : 'Z') : Str(p, "axis")[0];
        MeshData shape;
        const float h = float(Num(p, "height", p.type == "Capsule" ? 1.0 : 2.0)), r = float(Num(p, "radius", p.type == "Capsule" ? 0.5 : 1.0));
        if (p.type == "Cube") { const float sz = float(Num(p, "size", 2.0)); shape = shapes::Box({sz, sz, sz}); }
        else if (p.type == "Sphere") { shape = shapes::UvSphere(r, 32, 16); }
        else if (p.type == "Cylinder") { shape = shapes::Cylinder({.radiusTop = r, .radiusBottom = r, .height = h}); }
        else if (p.type == "Cone") { shape = shapes::Cone(r, h); }
        else if (p.type == "Capsule") { shape = shapes::Capsule({.radius = r, .height = h + 2.0f * r}); } // (USD's height: the cylinder part)
        else { shape = shapes::Plane({float(Num(p, "width", 2.0)), float(Num(p, "length", 2.0))}); }
        // Our shapes run along +Y (planes face +Y); USD's along `axis` (Z by default; planes face it).
        if (p.type != "Cube" && p.type != "Sphere" && axis != 'Y') {
            const Quat turn = axis == 'Z' ? Quat::AxisAngle({1, 0, 0}, 90.0f * kDeg) : Quat::AxisAngle({0, 0, 1}, -90.0f * kDeg);
            shape = shapes::Transformed(std::move(shape), Mat4::Rotation(turn));
        }
        gltf::Primitive prim;
        prim.material = Material(Binding(p));
        const Attr* dc = Find(p, "primvars:displayColor");
        for (const Vertex3D& v : shape.vertices) {
            prim.positions.push_back(v.position), prim.normals.push_back(v.normal), prim.uv0.push_back(v.uv);
            if (prim.material < 0 && dc && dc->value.nums.size() >= 3) { prim.colors.push_back({float(dc->value.nums[0]), float(dc->value.nums[1]), float(dc->value.nums[2]), 1.0f}); }
            prim.bounds.Add(v.position);
        }
        prim.indices = std::move(shape.indices);
        gltf::Mesh mesh;
        mesh.name = p.name;
        mesh.primitives.push_back(std::move(prim));
        out.meshes.push_back(std::move(mesh));
        return int(out.meshes.size()) - 1;
    }

    /// UsdGeomPointInstancer: each prototype's meshes become nodes under the instancer, each drawn at every instance
    /// (Node::instances: instance transform x the mesh's place inside its prototype).
    bool Instancer(const Prim& p, int self, std::string& error) {
        const auto protos = p.connections.find("prototypes");
        const Attr* idx = Find(p, "protoIndices");
        const Attr* pos = Find(p, "positions");
        if (protos == p.connections.end() || !idx || !pos) { return true; }
        const Attr* ori = Find(p, "orientations");
        const Attr* scl = Find(p, "scales");
        const std::size_t count = std::min(idx->value.nums.size(), pos->value.nums.size() / 3);
        for (std::size_t k = 0; k < protos->second.size(); ++k) {
            const auto proto = byPath.find(protos->second[k]);
            if (proto == byPath.end()) { out.warnings.push_back("prototype " + protos->second[k] + " is not in the stage"); continue; }
            std::vector<Mat4> placements;
            for (std::size_t i = 0; i < count; ++i) {
                if (std::size_t(idx->value.nums[i]) != k) { continue; }
                const std::vector<double>& P = pos->value.nums;
                Mat4 m = Mat4::Translation({float(P[i * 3]), float(P[i * 3 + 1]), float(P[i * 3 + 2])});
                if (ori && ori->value.nums.size() >= (i + 1) * 4) {
                    const std::vector<double>& q = ori->value.nums; // (w, x, y, z)
                    m = m * Mat4::Rotation(Quat{float(q[i * 4 + 1]), float(q[i * 4 + 2]), float(q[i * 4 + 3]), float(q[i * 4])}.Normalized());
                }
                if (scl && scl->value.nums.size() >= (i + 1) * 3) { m = m * Mat4::Scale({float(scl->value.nums[i * 3]), float(scl->value.nums[i * 3 + 1]), float(scl->value.nums[i * 3 + 2])}); }
                placements.push_back(m);
            }
            if (placements.empty()) { continue; }
            // The prototype as usual (a detached subtree), then one instanced node per mesh in it, placed by the path
            // of local transforms from the prototype's root down to that mesh.
            const int root = Node(*proto->second, -1, error);
            if (root == -2) { return false; }
            if (root < 0) { continue; }
            std::vector<std::pair<int, Mat4>> stack{{root, Mat4{}}};
            while (!stack.empty()) {
                const auto [ni, parentM] = stack.back();
                stack.pop_back();
                const gltf::Node& n = out.nodes[std::size_t(ni)];
                const Mat4 local = parentM * Mat4::Translation(n.translation) * Mat4::Rotation(n.rotation) * Mat4::Scale(n.scale);
                if (n.mesh >= 0) {
                    gltf::Node inst;
                    inst.name = n.name, inst.mesh = n.mesh, inst.parent = self;
                    for (const Mat4& placement : placements) { inst.instances.push_back(placement * local); }
                    out.nodes.push_back(std::move(inst));
                    out.nodes[std::size_t(self)].children.push_back(int(out.nodes.size()) - 1);
                }
                for (int c : out.nodes[std::size_t(ni)].children) { stack.emplace_back(c, local); }
            }
        }
        return true;
    }

    /// A node for each drawable / grouping prim (not materials, shaders, classes or invisible / guide prims).
    int Node(const Prim& p, int parent, std::string& error) {
        if (p.specifier == "class" || p.type == "Material" || p.type == "Shader" || p.type == "NodeGraph" || p.type == "GeomSubset") { return -1; }
        if (Str(p, "visibility") == "invisible") { return -1; }
        if (const std::string purpose = Str(p, "purpose"); purpose == "guide" || purpose == "proxy") { return -1; }
        struct Restore { std::string& ref; std::string saved; ~Restore() { ref = saved; } };
        const Restore keepSkel{boundSkeleton, boundSkeleton}, keepAnim{boundAnimation, boundAnimation};
        if (const auto it = p.connections.find("skel:skeleton"); it != p.connections.end() && !it->second.empty()) { boundSkeleton = it->second[0]; }
        if (const auto it = p.connections.find("skel:animationSource"); it != p.connections.end() && !it->second.empty()) { boundAnimation = it->second[0]; }
        gltf::Node n;
        n.name = p.name;
        n.parent = parent;
        gltf::SetMatrix(n, LocalMatrix(p, out.warnings));
        bool skinnedMesh = false;
        static constexpr std::string_view kLights[] = {"DistantLight", "SphereLight", "DiskLight", "RectLight", "CylinderLight"};
        if (p.type == "Mesh") {
            int mesh = -1;
            if (!Mesh(p, mesh, error)) { return -2; }
            n.mesh = mesh;
            skinnedMesh = mesh >= 0 && !out.meshes[std::size_t(mesh)].primitives.empty() && !out.meshes[std::size_t(mesh)].primitives[0].joints.empty();
        } else if (p.type == "Skeleton" || p.type == "SkelAnimation") {
            // (the skeleton's joints are made below, once its node exists; animations are read through it)
        } else if (p.type == "Cube" || p.type == "Sphere" || p.type == "Cylinder" || p.type == "Cone" || p.type == "Capsule" || p.type == "Plane") {
            n.mesh = Gprim(p);
        } else if (std::find(std::begin(kLights), std::end(kLights), p.type) != std::end(kLights)) {
            gltf::Light l;
            l.name = p.name;
            const Attr* c = Find(p, "inputs:color");
            if (!c) { c = Find(p, "color"); }
            if (c && c->value.nums.size() >= 3) { l.color = {float(c->value.nums[0]), float(c->value.nums[1]), float(c->value.nums[2])}; }
            const double intensity = Num(p, "inputs:intensity", Num(p, "intensity", 1.0)) * std::exp2(Num(p, "inputs:exposure", Num(p, "exposure", 0.0)));
            if (p.type == "DistantLight") { l.type = gltf::Light::Type::Directional, l.intensity = float(intensity); }
            else {
                // Area lights as points: their radiance times their area (a disk / sphere of `radius`, a rect of width x height).
                const double r = Num(p, "inputs:radius", Num(p, "radius", 0.5));
                const double area = p.type == "RectLight" ? Num(p, "inputs:width", 1.0) * Num(p, "inputs:height", 1.0) : 3.14159265 * r * r;
                l.intensity = float(intensity * area);
                const double cone = Num(p, "inputs:shaping:cone:angle", Num(p, "shaping:cone:angle", 180.0));
                if (cone < 90.0) {
                    l.type = gltf::Light::Type::Spot, l.outerCone = float(cone) * kDeg;
                    l.innerCone = l.outerCone * (1.0f - std::clamp(float(Num(p, "inputs:shaping:cone:softness", 0.0)), 0.0f, 1.0f));
                }
            }
            out.lights.push_back(l);
            n.light = int(out.lights.size()) - 1;
        } else if (p.type == "Camera") {
            gltf::Camera cam;
            cam.name = p.name;
            cam.perspective = Str(p, "projection") != "orthographic";
            const double focal = Num(p, "focalLength", 50.0), aperture = Num(p, "verticalAperture", 15.2908);
            cam.yfov = float(2.0 * std::atan(aperture / (2.0 * std::max(focal, 1e-6))));
            cam.ymag = float(aperture * 0.05), cam.xmag = float(Num(p, "horizontalAperture", 20.955) * 0.05); // (orthographic: apertures in tenths of a unit)
            if (const Attr* clip = Find(p, "clippingRange"); clip && clip->value.nums.size() >= 2) { cam.znear = float(clip->value.nums[0]), cam.zfar = float(clip->value.nums[1]); }
            out.cameras.push_back(cam);
            n.camera = int(out.cameras.size()) - 1;
        } else if (p.type == "DomeLight") {
            out.warnings.push_back("DomeLight: use SkyManager with its texture for image-based light");
        } else if (!p.type.empty() && p.type != "Xform" && p.type != "Scope" && p.type != "SkelRoot" && p.type != "Skeleton" && p.type != "SkelAnimation") {
            out.warnings.push_back(p.type + " prims are not read");
        }
        out.nodes.push_back(std::move(n));
        const int self = int(out.nodes.size()) - 1;
        AnimateXform(p, self);
        if (p.type == "Skeleton") { BuildSkeleton(p, self); }
        if (skinnedMesh) {
            const Attr* gb = Find(p, "primvars:skel:geomBindTransform");
            pendingSkins.push_back({self, boundSkeleton, gb ? MatrixAt(gb->value.nums, 0) : Mat4{}});
        }
        if (out.nodes[std::size_t(self)].mesh >= 0) { AnimateBlendShapes(self); }
        if (p.type == "PointInstancer") { return Instancer(p, self, error) ? self : -2; } // (its prototypes are drawn only through it)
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

/// A parsed stage (text or crate) to the model: Z-up turned to glTF's Y-up and metersPerUnit (USD's fallback is
/// centimetres) applied by one root node.
bool Convert(const Prim& root, const std::unordered_map<std::string, Value>& stage, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    Converter conv{out, readFile, {}, {}, {}};
    conv.Index(root);
    if (const auto it = stage.find("timeCodesPerSecond"); it != stage.end() && !it->second.nums.empty()) { conv.timeCodesPerSecond = it->second.nums[0]; }
    else if (const auto f = stage.find("framesPerSecond"); f != stage.end() && !f->second.nums.empty()) { conv.timeCodesPerSecond = f->second.nums[0]; }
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
    for (const auto& ps : conv.pendingSkins) { // inverse bind = inverse(joint bind) * geomBindTransform
        const auto sk = conv.skeletons.find(ps.skeleton);
        if (sk == conv.skeletons.end()) { out.warnings.push_back("skeleton " + ps.skeleton + " is not in the stage"); continue; }
        gltf::Skin skin;
        skin.name = ps.skeleton;
        skin.joints = sk->second.nodes;
        for (const Mat4& b : sk->second.bind) { skin.inverseBind.push_back(b.Inverse() * ps.geomBind); }
        out.skins.push_back(std::move(skin));
        out.nodes[std::size_t(ps.node)].skin = int(out.skins.size()) - 1;
    }
    if (!conv.animation.channels.empty()) { conv.animation.name = "usd", out.animations.push_back(std::move(conv.animation)); }
    std::sort(out.warnings.begin(), out.warnings.end());
    out.warnings.erase(std::unique(out.warnings.begin(), out.warnings.end()), out.warnings.end());
    if (out.meshes.empty()) { return Fail(error, "no meshes in the file"); }
    gltf::UpdateWorld(out);
    return true;
}


/// One parsed layer: its prims, the stage metadata, and its sublayers (asset paths, strongest first).
struct Layer {
    Prim root;
    std::unordered_map<std::string, Value> stage;
    std::vector<std::pair<std::string, std::string>> subLayers;
};

bool ParseText(std::string_view text, std::vector<std::string>& warnings, Layer& layer, std::string* error) {
    if (text.substr(0, 5) != "#usda") { return Fail(error, "not a USDA file (no #usda header)"); }
    Parser parser{Lexer{text}, warnings};
    if (parser.lex.Accept('(')) { layer.stage = parser.ParseMetadata(&layer.subLayers); }
    while (!parser.lex.bad) {
        const Token t = parser.lex.Next();
        if (t.kind == Tok::End) { break; }
        if (t.kind != Tok::Ident || (t.text != "def" && t.text != "over" && t.text != "class")) { parser.lex.bad = true; break; }
        Prim& p = layer.root.children.emplace_back();
        p.specifier = std::string(t.text);
        parser.ParsePrim(p, "");
    }
    if (parser.lex.bad) { return Fail(error, "syntax error near byte " + std::to_string(parser.lex.at)); }
    return true;
}

// ---------------------------------------------------------------------------------------------------- USDC (crate)
// The binary layer format, read from its published layout (sections TOKENS / STRINGS / FIELDS / FIELDSETS / PATHS /
// SPECS; LZ4 blocks; delta-coded integers) into the same Prim tree the text parser builds.

/// One LZ4 block (the raw block format, no frame).
bool Lz4Block(const std::uint8_t* src, std::size_t n, std::vector<std::uint8_t>& out) {
    std::size_t i = 0;
    while (i < n) {
        const std::uint8_t token = src[i++];
        std::size_t lit = token >> 4;
        if (lit == 15) { std::uint8_t b; do { if (i >= n) { return false; } b = src[i++], lit += b; } while (b == 255); }
        if (i + lit > n) { return false; }
        out.insert(out.end(), src + i, src + i + lit);
        i += lit;
        if (i >= n) { break; } // (the last sequence has literals only)
        if (i + 2 > n) { return false; }
        const std::size_t offset = std::size_t(src[i]) | std::size_t(src[i + 1]) << 8;
        i += 2;
        std::size_t len = (token & 15u) + 4;
        if ((token & 15u) == 15) { std::uint8_t b; do { if (i >= n) { return false; } b = src[i++], len += b; } while (b == 255); }
        if (offset == 0 || offset > out.size() || out.size() + len > (std::size_t(1) << 31)) { return false; }
        const std::size_t from = out.size() - offset;
        for (std::size_t k = 0; k < len; ++k) { out.push_back(out[from + k]); } // (overlapping copies repeat)
    }
    return true;
}

/// TfFastCompression: a chunk count byte, then one LZ4 block (0) or that many size-prefixed blocks.
bool FastDecompress(const std::uint8_t* src, std::size_t n, std::vector<std::uint8_t>& out) {
    out.clear();
    if (n == 0) { return false; }
    const unsigned chunks = src[0];
    if (chunks == 0) { return Lz4Block(src + 1, n - 1, out); }
    std::size_t at = 1;
    for (unsigned c = 0; c < chunks; ++c) {
        if (at + 4 > n) { return false; }
        std::int32_t size;
        std::memcpy(&size, src + at, 4);
        at += 4;
        if (size < 0 || at + std::size_t(size) > n || !Lz4Block(src + at, std::size_t(size), out)) { return false; }
        at += std::size_t(size);
    }
    return true;
}

struct CrateReader {
    std::span<const std::byte> data;
    std::size_t at = 0;
    bool bad = false;
    int versionMinor = 0; ///< version 0.versionMinor

    template <class T> T Get() {
        T v{};
        if (at + sizeof(T) > data.size()) { bad = true; return v; }
        std::memcpy(&v, data.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    /// Delta-coded integers (common value, 2-bit codes, small / medium / large deltas) inside an LZ4 buffer.
    template <class Int> std::vector<Int> Ints(std::size_t count) {
        std::vector<Int> out(count);
        const auto size = Get<std::uint64_t>();
        if (bad || size > data.size() - at) { bad = true; return out; }
        std::vector<std::uint8_t> raw;
        if (count == 0) { at += size; return out; }
        if (!FastDecompress(reinterpret_cast<const std::uint8_t*>(data.data() + at), std::size_t(size), raw)) { bad = true; return out; }
        at += std::size_t(size);
        using S = std::make_signed_t<Int>;
        const std::size_t codes = (count * 2 + 7) / 8;
        if (raw.size() < sizeof(S) + codes) { bad = true; return out; }
        S common;
        std::memcpy(&common, raw.data(), sizeof(S));
        const std::uint8_t* code = raw.data() + sizeof(S);
        std::size_t v = sizeof(S) + codes;
        S prev = 0;
        auto read = [&](std::size_t bytes) -> S {
            if (v + bytes > raw.size()) { bad = true; return 0; }
            std::int64_t x = 0;
            if (bytes == 1) { std::int8_t t; std::memcpy(&t, &raw[v], 1); x = t; }
            else if (bytes == 2) { std::int16_t t; std::memcpy(&t, &raw[v], 2); x = t; }
            else if (bytes == 4) { std::int32_t t; std::memcpy(&t, &raw[v], 4); x = t; }
            else { std::memcpy(&x, &raw[v], 8); }
            v += bytes;
            return S(x);
        };
        constexpr bool wide = sizeof(Int) == 8;
        for (std::size_t i = 0; i < count && !bad; ++i) {
            using U = std::make_unsigned_t<S>; // (deltas wrap like the file's writer: no signed overflow on hostile data)
            const auto add = [&](S d) { prev = S(U(prev) + U(d)); };
            switch ((code[i / 4] >> ((i % 4) * 2)) & 3) {
            case 0: add(common); break;
            case 1: add(read(wide ? 2 : 1)); break;
            case 2: add(read(wide ? 4 : 2)); break;
            default: add(read(wide ? 8 : 4)); break;
            }
            out[i] = Int(prev);
        }
        return out;
    }
};

float HalfToFloat(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16, exp = (h >> 10) & 31u, man = h & 1023u;
    std::uint32_t bits;
    if (exp == 0) {
        if (man == 0) { bits = sign; }
        else { int e = -1; std::uint32_t m = man; do { ++e, m <<= 1; } while ((m & 1024u) == 0); bits = sign | std::uint32_t(127 - 15 - e) << 23 | (m & 1023u) << 13; }
    } else if (exp == 31) { bits = sign | 0x7F800000u | man << 13; }
    else { bits = sign | (exp + 112u) << 23 | man << 13; }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

struct Crate {
    CrateReader r;
    std::vector<std::string> tokens, paths;
    std::vector<std::uint32_t> strings, fieldSets;
    struct Field { std::uint32_t token; std::uint64_t rep; };
    std::vector<Field> fields;
    struct Spec { std::uint32_t path, fieldSet, type; };
    std::vector<Spec> specs;

    std::string Token(std::uint64_t i) const { return i < tokens.size() ? tokens[std::size_t(i)] : std::string(); }

    /// Elements of a scalar type as doubles (bool / ints / half / float / double / vectors / quats / matrices).
    static int Components(int type) {
        switch (type) {
        case 13: return 4; case 14: return 9; case 15: return 16;
        case 16: case 17: case 18: return 4;
        case 19: case 20: case 21: case 22: return 2;
        case 23: case 24: case 25: case 26: return 3;
        case 27: case 28: case 29: case 30: return 4;
        default: return 1;
        }
    }
    static int ScalarBytes(int type) {
        switch (type) {
        case 1: case 2: return 1;
        case 7: case 18: case 21: case 25: case 29: return 2;
        case 5: case 6: case 9: case 13: case 14: case 15: case 16: case 19: case 23: case 27: return 8;
        default: return 4;
        }
    }
    double Scalar(int type, const std::byte* p) const {
        switch (type) {
        case 1: case 2: return double(std::uint8_t(p[0]));
        case 3: case 22: case 26: case 30: { std::int32_t v; std::memcpy(&v, p, 4); return v; }
        case 4: { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
        case 5: { std::int64_t v; std::memcpy(&v, p, 8); return double(v); }
        case 6: { std::uint64_t v; std::memcpy(&v, p, 8); return double(v); }
        case 7: case 18: case 21: case 25: case 29: { std::uint16_t v; std::memcpy(&v, p, 2); return HalfToFloat(v); }
        case 8: case 17: case 20: case 24: case 28: { float v; std::memcpy(&v, p, 4); return v; }
        default: { double v; std::memcpy(&v, p, 8); return v; }
        }
    }
    /// Quaternions are stored imaginary first (i, j, k, real): turned to the text format's (real, i, j, k).
    static void QuatOrder(std::vector<double>& v, std::size_t from) {
        for (std::size_t i = from; i + 3 < v.size(); i += 4) { const double w = v[i + 3]; v[i + 3] = v[i + 2], v[i + 2] = v[i + 1], v[i + 1] = v[i], v[i] = w; }
    }

    /// Unpacks a value rep into the parser's Value (numbers flattened, strings / tokens / assets / paths as text).
    bool Unpack(std::uint64_t rep, Value& out, int depth = 0) {
        if (depth > 4) { return false; }
        const bool array = rep >> 63 & 1, inlined = rep >> 62 & 1, compressed = rep >> 61 & 1;
        const int type = int(rep >> 48 & 0xFF);
        const std::uint64_t payload = rep & ((std::uint64_t(1) << 48) - 1);
        const auto low = std::uint32_t(payload);
        auto text = [&](int t, std::uint32_t v) {
            if (t == 10) { out.strs.push_back(v < strings.size() ? Token(strings[v]) : std::string()); } // string -> token index
            else if (t == 11 || t == 12) { out.strs.push_back(Token(v)); }
        };
        if (type == 10 || type == 11 || type == 12) {
            if (!array) { text(type, low); return true; }
        }
        if (!array && (inlined || type == 42 || type == 44)) {
            switch (type) {
            case 1: case 2: out.nums.push_back(low & 0xFF); return true;
            case 3: out.nums.push_back(std::int32_t(low)); return true;
            case 4: out.nums.push_back(low); return true;
            case 5: out.nums.push_back(std::int32_t(low)); return true;
            case 6: out.nums.push_back(low); return true;
            case 7: out.nums.push_back(HalfToFloat(std::uint16_t(low))); return true;
            case 8: case 9: { float f; std::memcpy(&f, &low, 4); out.nums.push_back(f); return true; }
            case 13: case 14: case 15: { // a diagonal of int8s
                const int n = type == 13 ? 2 : type == 14 ? 3 : 4;
                std::int8_t d[4];
                std::memcpy(d, &low, 4);
                for (int i = 0; i < n; ++i) { for (int j = 0; j < n; ++j) { out.nums.push_back(i == j ? double(d[i]) : 0.0); } }
                return true;
            }
            case 42: out.strs.push_back(low == 0 ? "def" : low == 1 ? "over" : "class"); return true; // specifier
            case 44: out.strs.push_back(low == 0 ? "varying" : "uniform"); return true;
            default:
                if (type >= 16 && type <= 30) { // vectors / quats of int8s
                    std::int8_t c[4];
                    std::memcpy(c, &low, 4);
                    const std::size_t from = out.nums.size();
                    for (int i = 0; i < Components(type); ++i) { out.nums.push_back(c[i]); }
                    if (type >= 16 && type <= 18) { QuatOrder(out.nums, from); }
                    return true;
                }
                return true; // (an inlined empty dictionary, a value block...)
            }
        }
        if (array && payload == 0) { return true; } // an empty array
        r.at = std::size_t(payload);
        if (r.at >= r.data.size()) { return false; }
        if (type == 41 || type == 40) { // token / path vectors: a count then u32 indices
            const auto n = r.Get<std::uint64_t>();
            if (n > r.data.size()) { return false; }
            for (std::uint64_t i = 0; i < n && !r.bad; ++i) {
                const auto idx = r.Get<std::uint32_t>();
                if (type == 41) { out.strs.push_back(Token(idx)); } else { out.strs.push_back(idx < paths.size() ? paths[idx] : std::string()); }
            }
            return !r.bad;
        }
        if (type == 34) { // a path list op: the explicit, prepended and appended items
            const auto bits = r.Get<std::uint8_t>();
            auto items = [&](bool keep) {
                const auto n = r.Get<std::uint64_t>();
                if (n > r.data.size()) { r.bad = true; return; }
                for (std::uint64_t i = 0; i < n && !r.bad; ++i) { const auto idx = r.Get<std::uint32_t>(); if (keep) { out.strs.push_back(idx < paths.size() ? paths[idx] : std::string()); } }
            };
            if (bits & 2) { items(true); }  // explicit
            if (bits & 4) { items(true); }  // added
            if (bits & 32) { items(true); } // prepended
            if (bits & 64) { items(true); } // appended
            return !r.bad;
        }
        if (type == 46) { // time samples: the first sample's value (UnpackSamples reads them all)
            std::vector<std::pair<double, Value>> samples;
            if (!UnpackSamples(rep, samples, depth)) { return false; }
            if (!samples.empty()) { out = std::move(samples.front().second); }
            return true;
        }
        if (type == 50) { // string vector
            const auto n = r.Get<std::uint64_t>();
            if (n > r.data.size()) { return false; }
            for (std::uint64_t i = 0; i < n && !r.bad; ++i) { text(10, r.Get<std::uint32_t>()); }
            return !r.bad;
        }
        if (type == 45) { // variant selections: (set, variant) string pairs
            const auto n = r.Get<std::uint64_t>();
            if (n > r.data.size()) { return false; }
            for (std::uint64_t i = 0; i < n * 2 && !r.bad; ++i) { text(10, r.Get<std::uint32_t>()); }
            return !r.bad;
        }
        if (type == 48) { // double vector
            const auto n = r.Get<std::uint64_t>();
            if (n > r.data.size() / 8) { return false; }
            for (std::uint64_t i = 0; i < n; ++i) { out.nums.push_back(r.Get<double>()); }
            return !r.bad;
        }
        if (type == 52) { // a value: its own rep follows (after a recursive-read offset)
            const std::size_t start = r.at;
            r.at = start + std::size_t(r.Get<std::int64_t>());
            const auto inner = r.Get<std::uint64_t>();
            return !r.bad && Unpack(inner, out, depth + 1);
        }
        if (type < 1 || type > 30) { return true; } // dictionaries, other list ops, payloads...: not needed for drawing
        const int comps = Components(type), bytes = ScalarBytes(type);
        if (!array) {
            const std::size_t need = std::size_t(comps) * std::size_t(bytes);
            if (r.at + need > r.data.size()) { return false; }
            const std::size_t from = out.nums.size();
            for (int c = 0; c < comps; ++c) { out.nums.push_back(Scalar(type, r.data.data() + r.at + std::size_t(c * bytes))); }
            if (type >= 16 && type <= 18) { QuatOrder(out.nums, from); }
            return true;
        }
        const std::uint64_t count = r.versionMinor < 7 ? r.Get<std::uint32_t>() : r.Get<std::uint64_t>();
        if (r.bad || count > r.data.size()) { return false; }
        const std::size_t n = std::size_t(count);
        const bool intType = type == 3 || type == 4 || type == 5 || type == 6, floatType = type == 7 || type == 8 || type == 9;
        if (compressed && n >= 16 && intType) {
            if (type == 5 || type == 6) { for (const std::int64_t v : r.Ints<std::uint64_t>(n)) { out.nums.push_back(double(v)); } }
            else { for (const std::uint32_t v : r.Ints<std::uint32_t>(n)) { out.nums.push_back(type == 3 ? double(std::int32_t(v)) : double(v)); } }
            return !r.bad;
        }
        if (compressed && n >= 16 && floatType) {
            const auto code = r.Get<std::int8_t>();
            if (code == 'i') { for (const std::uint32_t v : r.Ints<std::uint32_t>(n)) { out.nums.push_back(double(std::int32_t(v))); } return !r.bad; }
            if (code == 't') {
                const auto lutSize = r.Get<std::uint32_t>();
                if (std::size_t(lutSize) * std::size_t(bytes) > r.data.size() - r.at) { return false; }
                std::vector<double> lut(lutSize);
                for (std::uint32_t i = 0; i < lutSize; ++i) { lut[i] = Scalar(type, r.data.data() + r.at + std::size_t(i) * std::size_t(bytes)); }
                r.at += std::size_t(lutSize) * std::size_t(bytes);
                for (const std::uint32_t idx : r.Ints<std::uint32_t>(n)) { if (idx >= lutSize) { return false; } out.nums.push_back(lut[idx]); }
                return !r.bad;
            }
            return false;
        }
        if (type == 10 || type == 11 || type == 12) {
            for (std::size_t i = 0; i < n && !r.bad; ++i) { text(type, r.Get<std::uint32_t>()); }
            return !r.bad;
        }
        const std::size_t need = n * std::size_t(comps) * std::size_t(bytes);
        if (need > r.data.size() - r.at) { return false; }
        const std::size_t from = out.nums.size();
        out.nums.reserve(from + n * std::size_t(comps));
        for (std::size_t i = 0; i < n * std::size_t(comps); ++i) { out.nums.push_back(Scalar(type, r.data.data() + r.at + i * std::size_t(bytes))); }
        if (type >= 16 && type <= 18) { QuatOrder(out.nums, from); }
        return true;
    }

    /// References (35) and payloads (47 one, 55 a list op) as (asset, prim path) pairs (layer offsets and custom data
    /// read past).
    bool UnpackArcs(std::uint64_t rep, std::vector<std::pair<std::string, std::string>>& arcs) {
        const int type = int(rep >> 48 & 0xFF);
        if (type != 35 && type != 47 && type != 55) { return false; }
        r.at = std::size_t(rep & ((std::uint64_t(1) << 48) - 1));
        auto item = [&]() {
            const auto asset = r.Get<std::uint32_t>(), path = r.Get<std::uint32_t>();
            arcs.emplace_back(asset < strings.size() ? Token(strings[asset]) : std::string(), path < paths.size() ? paths[path] : std::string());
            if (type == 35 || r.versionMinor >= 8) { r.Get<double>(), r.Get<double>(); } // the layer offset
            if (type == 35) { // custom data: (key, value) pairs, each value behind a recursive offset
                const auto n = r.Get<std::uint64_t>();
                for (std::uint64_t i = 0; i < n && !r.bad && i < 4096; ++i) {
                    r.Get<std::uint32_t>();
                    const std::size_t start = r.at;
                    r.at = start + std::size_t(r.Get<std::int64_t>());
                    r.Get<std::uint64_t>();
                }
            }
        };
        if (type == 47) { item(); return !r.bad; }
        const auto bits = r.Get<std::uint8_t>();
        for (const int bit : {2, 4, 32, 64}) { // explicit, added, prepended, appended (deleted / ordered: not needed)
            if (!(bits & bit)) { continue; }
            const auto n = r.Get<std::uint64_t>();
            if (n > r.data.size()) { return false; }
            for (std::uint64_t i = 0; i < n && !r.bad; ++i) { item(); }
        }
        return !r.bad;
    }

    /// A TimeSamples rep: (recursive offset) the times' rep (a double vector), (recursive offset) a count, value reps.
    bool UnpackSamples(std::uint64_t rep, std::vector<std::pair<double, Value>>& samples, int depth = 0) {
        if (int(rep >> 48 & 0xFF) != 46) { return false; }
        r.at = std::size_t(rep & ((std::uint64_t(1) << 48) - 1));
        std::size_t start = r.at;
        r.at = start + std::size_t(r.Get<std::int64_t>());
        const auto timesRep = r.Get<std::uint64_t>();
        start = r.at;
        r.at = start + std::size_t(r.Get<std::int64_t>());
        const auto count = r.Get<std::uint64_t>();
        if (r.bad || count > r.data.size() / 8) { return false; }
        std::vector<std::uint64_t> reps(static_cast<std::size_t>(count));
        for (auto& v : reps) { v = r.Get<std::uint64_t>(); }
        Value times;
        if (r.bad || !Unpack(timesRep, times, depth + 1) || times.nums.size() != reps.size()) { return false; }
        for (std::size_t i = 0; i < reps.size(); ++i) {
            Value v;
            if (!Unpack(reps[i], v, depth + 1)) { return false; }
            samples.emplace_back(times.nums[i], std::move(v));
        }
        return true;
    }

    bool Read(std::string& error) {
        if (r.data.size() < 88) { error = "USDC: too small"; return false; }
        r.versionMinor = int(std::uint8_t(r.data[9]));
        
        if (std::uint8_t(r.data[8]) != 0 || r.versionMinor < 4) { error = "USDC: version 0." + std::to_string(r.versionMinor) + " is not read (0.4 or later)"; return false; }
        r.at = 16;
        r.at = std::size_t(r.Get<std::int64_t>());
        const auto sections = r.Get<std::uint64_t>();
        if (r.bad || sections > 64) { error = "USDC: broken table of contents"; return false; }
        std::unordered_map<std::string, std::size_t> start;
        for (std::uint64_t i = 0; i < sections; ++i) {
            if (r.at + 32 > r.data.size()) { error = "USDC: broken table of contents"; return false; }
            char name[17] = {};
            std::memcpy(name, r.data.data() + r.at, 16);
            r.at += 16;
            const auto s = r.Get<std::int64_t>();
            r.Get<std::int64_t>();
            start[name] = std::size_t(s);
        }
        for (const char* need : {"TOKENS", "STRINGS", "FIELDS", "FIELDSETS", "PATHS", "SPECS"}) {
            if (!start.count(need)) { error = std::string("USDC: no ") + need + " section"; return false; }
        }
        // TOKENS: count, sizes, then LZ4 of NUL-separated text.
        r.at = start["TOKENS"];
        const auto numTokens = r.Get<std::uint64_t>(), uncompressed = r.Get<std::uint64_t>(), compressedSize = r.Get<std::uint64_t>();
        if (r.bad || compressedSize > r.data.size() - r.at || numTokens > uncompressed + 1) { error = "USDC: broken tokens"; return false; }
        std::vector<std::uint8_t> chars;
        if (!FastDecompress(reinterpret_cast<const std::uint8_t*>(r.data.data() + r.at), std::size_t(compressedSize), chars)) { error = "USDC: tokens do not decompress"; return false; }
        for (std::size_t p = 0; p < chars.size() && tokens.size() < numTokens;) {
            const std::size_t e = std::find(chars.begin() + std::ptrdiff_t(p), chars.end(), 0) - chars.begin();
            tokens.emplace_back(reinterpret_cast<const char*>(chars.data()) + p, e - p);
            p = e + 1;
        }
        tokens.resize(std::size_t(numTokens));
        r.at = start["STRINGS"];
        const auto numStrings = r.Get<std::uint64_t>();
        if (numStrings > r.data.size() / 4) { error = "USDC: broken strings"; return false; }
        for (std::uint64_t i = 0; i < numStrings; ++i) { strings.push_back(r.Get<std::uint32_t>()); }
        r.at = start["FIELDS"];
        const auto numFields = r.Get<std::uint64_t>();
        if (numFields > r.data.size()) { error = "USDC: broken fields"; return false; }
        const auto fieldTokens = r.Ints<std::uint32_t>(std::size_t(numFields));
        const auto repsSize = r.Get<std::uint64_t>();
        std::vector<std::uint8_t> reps;
        if (r.bad || repsSize > r.data.size() - r.at || !FastDecompress(reinterpret_cast<const std::uint8_t*>(r.data.data() + r.at), std::size_t(repsSize), reps) ||
            reps.size() < numFields * 8) { error = "USDC: broken field values"; return false; }
        for (std::size_t i = 0; i < numFields; ++i) { std::uint64_t v; std::memcpy(&v, &reps[i * 8], 8); fields.push_back({fieldTokens[i], v}); }
        r.at = start["FIELDSETS"];
        const auto numSets = r.Get<std::uint64_t>();
        if (numSets > r.data.size()) { error = "USDC: broken field sets"; return false; }
        fieldSets = r.Ints<std::uint32_t>(std::size_t(numSets));
        r.at = start["PATHS"];
        const auto numPathSlots = r.Get<std::uint64_t>(), numPaths = r.Get<std::uint64_t>();
        if (r.bad || numPathSlots > r.data.size() || numPaths > r.data.size()) { error = "USDC: broken paths"; return false; }
        const auto pathIndex = r.Ints<std::uint32_t>(std::size_t(numPaths));
        const auto elementToken = r.Ints<std::uint32_t>(std::size_t(numPaths));
        const auto jumps = r.Ints<std::uint32_t>(std::size_t(numPaths));
        if (r.bad) { error = "USDC: broken paths"; return false; }
        paths.assign(std::size_t(numPathSlots), std::string());
        // The path tree: depth first; a jump > 0 is the sibling's distance (children follow), -1 = children only,
        // 0 = a sibling next, -2 = a leaf with no sibling.
        std::vector<std::pair<std::size_t, std::string>> pending{{0, std::string()}};
        std::vector<char> visited(std::size_t(numPaths), 0);
        while (!pending.empty()) {
            auto [cur, parent] = pending.back();
            pending.pop_back();
            bool child = false, sibling = false;
            bool first = parent.empty() && cur == 0;
            do {
                if (cur >= numPaths || visited[cur]) { error = "USDC: broken path tree"; return false; }
                visited[cur] = 1;
                const std::size_t i = cur++;
                if (pathIndex[i] >= paths.size()) { error = "USDC: broken path index"; return false; }
                std::string path;
                if (first) { path = "/", first = false; }
                else {
                    const auto e = std::int32_t(elementToken[i]);
                    const std::string tok = Token(std::uint32_t(e < 0 ? -e : e));
                    path = e < 0 ? parent + "." + tok : !tok.empty() && tok[0] == '{' ? parent + tok : (parent == "/" ? "/" + tok : parent + "/" + tok); // ({set=variant}: no slash)
                }
                paths[pathIndex[i]] = path;
                const auto jump = std::int32_t(jumps[i]);
                child = jump > 0 || jump == -1, sibling = jump >= 0;
                if (child) {
                    if (sibling) { pending.emplace_back(i + std::size_t(jump), parent); }
                    parent = path;
                }
            } while (child || sibling);
        }
        r.at = start["SPECS"];
        const auto numSpecs = r.Get<std::uint64_t>();
        if (numSpecs > r.data.size()) { error = "USDC: broken specs"; return false; }
        const auto sp = r.Ints<std::uint32_t>(std::size_t(numSpecs)), sf = r.Ints<std::uint32_t>(std::size_t(numSpecs)), st = r.Ints<std::uint32_t>(std::size_t(numSpecs));
        if (r.bad) { error = "USDC: broken specs"; return false; }
        for (std::size_t i = 0; i < numSpecs; ++i) { specs.push_back({sp[i], sf[i], st[i]}); }
        return true;
    }
};

/// "/A{set=v}B.c" -> "/A{set=v}/B.c": a variant's own prims get a slash so their parent is the variant (the prim
/// holding that variant's opinions).
std::string NormalisePath(const std::string& path) {
    std::string out;
    for (std::size_t i = 0; i < path.size(); ++i) {
        out += path[i];
        if (path[i] == '}' && i + 1 < path.size() && path[i + 1] != '.' && path[i + 1] != '{' && path[i + 1] != '/') { out += '/'; }
    }
    return out;
}
std::string StripVariants(const std::string& path) {
    std::string out;
    int depth = 0;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '{') { ++depth; continue; }
        if (path[i] == '}') { --depth; if (i + 1 < path.size() && path[i + 1] == '/') { ++i; out += '/'; } continue; }
        if (depth == 0) { out += path[i]; }
    }
    return out;
}

bool ParseCrate(std::span<const std::byte> bytes, Layer& layer, std::string* error) {
    Crate c{CrateReader{bytes}};
    std::string problem;
    if (!c.Read(problem)) { return Fail(error, problem); }
    // Specs to prims: prim (6), variant (10) and pseudo-root (7) specs make prims; attribute (1) and relationship (8)
    // specs fill them. Fields come as (name token, value rep) through each spec's field set (ended by ~0).
    auto fieldsOf = [&](std::uint32_t set) {
        std::vector<std::pair<std::string, std::uint64_t>> f;
        for (std::size_t i = set; i < c.fieldSets.size() && c.fieldSets[i] != 0xFFFFFFFFu; ++i) {
            if (c.fieldSets[i] < c.fields.size()) { f.emplace_back(c.Token(c.fields[c.fieldSets[i]].token), c.fields[c.fieldSets[i]].rep); }
        }
        return f;
    };
    // Prims in a flat map first (node-based: references stay valid), properties into them, then the tree is
    // assembled deepest first so every prim moves into its parent complete.
    std::unordered_map<std::string, Prim> flat;
    std::unordered_map<std::string, std::vector<std::string>> childOrder;
    std::vector<const Crate::Spec*> propSpecs;
    for (const Crate::Spec& s : c.specs) {
        if (s.path >= c.paths.size()) { continue; }
        const std::string path = NormalisePath(c.paths[s.path]);
        if (s.type == 7) {
            for (const auto& [name, rep] : fieldsOf(s.fieldSet)) {
                Value v;
                if (name == "subLayers") { if (c.Unpack(rep, v)) { for (const std::string& a : v.strs) { layer.subLayers.emplace_back(a, std::string()); } } continue; }
                if (c.Unpack(rep, v)) { layer.stage[name] = std::move(v); }
            }
            continue;
        }
        if (s.type == 1 || s.type == 8) { propSpecs.push_back(&s); continue; }
        if ((s.type != 6 && s.type != 10) || path.find('.') != std::string::npos) { continue; }
        Prim& p = flat[path];
        const std::string plain = StripVariants(path);
        p.path = plain, p.name = plain.substr(plain.find_last_of('/') + 1), p.specifier = "def";
        for (const auto& [name, rep] : fieldsOf(s.fieldSet)) {
            Value v;
            if (name == "references" || name == "payload") { c.UnpackArcs(rep, p.references); continue; }
            if (name == "inheritPaths" || name == "specializes") { if (c.Unpack(rep, v)) { (name == "inheritPaths" ? p.inherits : p.specializes) = v.strs; } continue; }
            if (!c.Unpack(rep, v)) { continue; }
            if (name == "typeName" && !v.strs.empty()) { p.type = v.strs[0]; }
            else if (name == "specifier" && !v.strs.empty()) { p.specifier = v.strs[0]; }
            else if (name == "primChildren") { childOrder[path] = v.strs; }
            else if (name == "variantSelection") { for (std::size_t i = 0; i + 1 < v.strs.size(); i += 2) { p.variantSelection.emplace_back(v.strs[i], v.strs[i + 1]); } }
        }
    }
    for (const Crate::Spec* s : propSpecs) {
        const std::string path = NormalisePath(c.paths[s->path]);
        const std::size_t dot = path.find('.', path.find_last_of('}') == std::string::npos ? 0 : path.find_last_of('}'));
        if (dot == std::string::npos) { continue; }
        const auto owner = flat.find(path.substr(0, dot));
        if (owner == flat.end()) { continue; }
        Prim& p = owner->second;
        const std::string name = path.substr(dot + 1);
        Attr a;
        for (const auto& [field, rep] : fieldsOf(s->fieldSet)) {
            if (field == "default") {
                Value v;
                if (c.Unpack(rep, v)) { a.value = std::move(v), a.set = true; }
            } else if (field == "timeSamples") {
                std::vector<std::pair<double, Value>> samples;
                if (c.UnpackSamples(rep, samples) && !samples.empty()) {
                    if (!a.set) { a.value = samples.front().second, a.set = true; }
                    a.samples = std::move(samples);
                }
            } else if (field == "interpolation") {
                Value v;
                if (c.Unpack(rep, v) && !v.strs.empty()) { a.interpolation = v.strs[0]; }
            } else if (field == "elementSize") {
                Value v;
                if (c.Unpack(rep, v) && !v.nums.empty()) { a.elementSize = std::max(int(v.nums[0]), 1); }
            } else if (field == "connectionPaths" || field == "targetPaths") {
                Value v;
                if (c.Unpack(rep, v)) { p.connections[name] = v.strs; }
            }
        }
        if (s->type == 1 && (a.set || !a.interpolation.empty())) { p.attrs[name] = std::move(a); }
    }
    std::vector<std::string> order;
    for (const auto& [path, p] : flat) { order.push_back(path); }
    std::sort(order.begin(), order.end(), [](const std::string& x, const std::string& y) {
        const auto dx = std::count(x.begin(), x.end(), '/'), dy = std::count(y.begin(), y.end(), '/');
        if (dx != dy) { return dx > dy; }
        const bool vx = x.back() == '}', vy = y.back() == '}'; // (a variant moves into its prim before that prim moves up)
        return vx != vy ? vx : x < y;
    });
    auto sortChildren = [&](Prim& q, const std::string& key) {
        if (const auto it = childOrder.find(key); it != childOrder.end()) {
            const auto& names = it->second;
            std::stable_sort(q.children.begin(), q.children.end(), [&](const Prim& x, const Prim& y) {
                return std::find(names.begin(), names.end(), x.name) < std::find(names.begin(), names.end(), y.name);
            });
        }
    };
    for (const std::string& key : order) { // deepest first: each prim is complete when it moves up
        Prim& p = flat[key];
        sortChildren(p, key);
        if (key.back() == '}') { // a variant: its opinions go to its prim's variant set
            const std::size_t open = key.find_last_of('{'), eq = key.find('=', open);
            const auto owner = flat.find(key.substr(0, open));
            if (owner == flat.end() || eq == std::string::npos) { continue; }
            const std::string set = key.substr(open + 1, eq - open - 1), variant = key.substr(eq + 1, key.size() - eq - 2);
            auto& sets = owner->second.variantSets;
            auto it = std::find_if(sets.begin(), sets.end(), [&](const auto& e) { return e.first == set; });
            if (it == sets.end()) { sets.emplace_back(set, std::vector<std::pair<std::string, Prim>>()), it = sets.end() - 1; }
            it->second.emplace_back(variant, std::move(p));
            continue;
        }
        const std::size_t slash = key.find_last_of('/');
        const std::string parent = slash == 0 ? std::string() : key.substr(0, slash);
        if (parent.empty()) { layer.root.children.push_back(std::move(p)); continue; }
        const auto it = flat.find(parent);
        if (it != flat.end()) { it->second.children.push_back(std::move(p)); }
    }
    if (layer.stage.count("primChildren")) { childOrder["#root"] = layer.stage["primChildren"].strs; }
    sortChildren(layer.root, "#root");
    return true;
}

// ---------------------------------------------------------------------------------------------------- composition
// References, payloads, sublayers and variant selections, resolved into one prim tree before conversion. Opinions:
// local, then variants, then references / payloads (each weaker one only fills what the stronger left unset).

void RemapPaths(Prim& p, const std::string& from, const std::string& to) {
    auto remap = [&](std::string& s) {
        if (from.empty() || s.compare(0, from.size(), from) != 0) { return; }
        if (s.size() > from.size() && s[from.size()] != '/' && s[from.size()] != '.') { return; }
        s = to + s.substr(from.size());
    };
    remap(p.path);
    for (auto& [name, targets] : p.connections) { for (std::string& t : targets) { remap(t); } }
    for (auto& [set, variants] : p.variantSets) { for (auto& [v, body] : variants) { RemapPaths(body, from, to); } }
    for (Prim& c : p.children) { RemapPaths(c, from, to); }
}

/// Fills what `strong` leaves unset from `weak` (both describe the same prim).
void MergeWeaker(Prim& strong, const Prim& weak) {
    if (strong.type.empty()) { strong.type = weak.type; }
    for (const auto& [name, a] : weak.attrs) {
        Attr& s = strong.attrs[name];
        if (!s.set && a.set) { s.value = a.value, s.samples = a.samples, s.set = true; }
        if (s.interpolation.empty()) { s.interpolation = a.interpolation; }
        if (s.elementSize == 1) { s.elementSize = a.elementSize; }
    }
    for (const auto& [name, t] : weak.connections) { strong.connections.try_emplace(name, t); }
    strong.references.insert(strong.references.end(), weak.references.begin(), weak.references.end());
    strong.inherits.insert(strong.inherits.end(), weak.inherits.begin(), weak.inherits.end());
    strong.specializes.insert(strong.specializes.end(), weak.specializes.begin(), weak.specializes.end());
    for (const auto& sel : weak.variantSelection) {
        if (std::none_of(strong.variantSelection.begin(), strong.variantSelection.end(), [&](const auto& e) { return e.first == sel.first; })) { strong.variantSelection.push_back(sel); }
    }
    for (const auto& vs : weak.variantSets) {
        if (std::none_of(strong.variantSets.begin(), strong.variantSets.end(), [&](const auto& e) { return e.first == vs.first; })) { strong.variantSets.push_back(vs); }
    }
    for (const Prim& wc : weak.children) {
        const auto it = std::find_if(strong.children.begin(), strong.children.end(), [&](const Prim& c) { return c.name == wc.name; });
        if (it != strong.children.end()) { MergeWeaker(*it, wc); } else { strong.children.push_back(wc); }
    }
}

const Prim* FindPrim(const Prim& root, const std::string& path) {
    const Prim* p = &root;
    std::size_t at = 1;
    while (p && at < path.size() + 1 && at <= path.size()) {
        const std::size_t next = std::min(path.find('/', at), path.size());
        const std::string name = path.substr(at, next - at);
        if (name.empty()) { break; }
        const auto it = std::find_if(p->children.begin(), p->children.end(), [&](const Prim& c) { return c.name == name; });
        p = it == p->children.end() ? nullptr : &*it;
        at = next + 1;
    }
    return p;
}

struct Composer {
    std::vector<std::string>& warnings;
    std::vector<std::string> loading; ///< assets on the way down (cycles stop)
    std::unordered_map<std::string, std::shared_ptr<Layer>> cache;

    static std::string Join(const std::string& folder, std::string rel) {
        if (rel.rfind("./", 0) == 0) { rel.erase(0, 2); }
        return rel.empty() || rel[0] == '/' ? rel : folder + rel;
    }
    std::shared_ptr<Layer> LoadLayer(const std::string& asset, const gltf::FileReader& readFile, int depth) {
        if (const auto it = cache.find(asset); it != cache.end()) { return it->second; }
        if (depth > 16 || std::find(loading.begin(), loading.end(), asset) != loading.end()) { warnings.push_back("layer " + asset + ": composition cycle (or too deep)"); return nullptr; }
        const auto bytes = readFile ? readFile(asset) : std::nullopt;
        if (!bytes) { warnings.push_back("layer " + asset + " is missing"); return nullptr; }
        auto layer = std::make_shared<Layer>();
        std::string error;
        const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        const bool ok = text.substr(0, 8) == "PXR-USDC" ? ParseCrate(*bytes, *layer, &error) : ParseText(text, warnings, *layer, &error);
        if (!ok) { warnings.push_back("layer " + asset + ": " + error); return nullptr; }
        loading.push_back(asset);
        const std::string folder = asset.substr(0, asset.find_last_of('/') + 1);
        Compose(*layer, readFile, folder, depth + 1, false); // (variants stay open: the referencing prim may select another)
        loading.pop_back();
        cache[asset] = layer;
        return layer;
    }
    void Compose(Layer& layer, const gltf::FileReader& readFile, const std::string& folder, int depth, bool variants = true) {
        for (const auto& [asset, path] : layer.subLayers) { // weaker layers fill what this one leaves
            if (const auto sub = LoadLayer(Join(folder, asset), readFile, depth)) {
                MergeWeaker(layer.root, sub->root);
                for (const auto& [k, v] : sub->stage) { layer.stage.try_emplace(k, v); }
            }
        }
        layer.subLayers.clear();
        for (Prim& p : layer.root.children) { ComposePrim(p, layer, readFile, folder, depth, variants); }
    }
    void ComposePrim(Prim& p, Layer& layer, const gltf::FileReader& readFile, const std::string& folder, int depth, bool variants) {
        auto classArcs = [&](std::vector<std::string>& paths) { // class prims of this layer, remapped onto p
            auto list = std::move(paths);
            paths.clear();
            for (const std::string& path : list) {
                const Prim* target = FindPrim(layer.root, path);
                if (!target || target == &p) { warnings.push_back("class " + path + ": no such prim"); continue; }
                Prim copy = *target;
                RemapPaths(copy, target->path, p.path);
                copy.name = p.name, copy.specifier = p.specifier;
                MergeWeaker(p, copy);
            }
        };
        for (int round = 0; round < 8 && ((variants && !p.variantSets.empty()) || !p.references.empty() || !p.inherits.empty() || !p.specializes.empty()); ++round) {
            classArcs(p.inherits);
            auto sets = variants ? std::move(p.variantSets) : decltype(p.variantSets)();
            if (variants) { p.variantSets.clear(); }
            for (auto& [set, variants] : sets) { // the selected variant (or the first)
                if (variants.empty()) { continue; }
                const auto sel = std::find_if(p.variantSelection.begin(), p.variantSelection.end(), [&](const auto& e) { return e.first == set; });
                auto chosen = variants.begin();
                if (sel != p.variantSelection.end()) {
                    chosen = std::find_if(variants.begin(), variants.end(), [&](const auto& v) { return v.first == sel->second; });
                    if (chosen == variants.end()) { warnings.push_back("variant " + set + "=" + sel->second + " is not defined"); chosen = variants.begin(); }
                }
                MergeWeaker(p, chosen->second);
            }
            auto refs = std::move(p.references);
            p.references.clear();
            for (const auto& [asset, path] : refs) {
                const Prim* target = nullptr;
                std::shared_ptr<Layer> other;
                if (asset.empty()) { target = FindPrim(layer.root, path); } // an internal reference
                else if ((other = LoadLayer(Join(folder, asset), readFile, depth))) {
                    std::string targetPath = path;
                    if (targetPath.empty()) {
                        const auto d = other->stage.find("defaultPrim");
                        targetPath = d != other->stage.end() && !d->second.strs.empty() ? "/" + d->second.strs[0] : (other->root.children.empty() ? "" : other->root.children.front().path);
                    }
                    target = FindPrim(other->root, targetPath);
                }
                if (!target) { warnings.push_back("reference " + asset + path + ": no such prim"); continue; }
                Prim copy = *target;
                RemapPaths(copy, target->path, p.path);
                copy.name = p.name;
                MergeWeaker(p, copy);
            }
            classArcs(p.specializes);
        }
        for (Prim& c : p.children) { ComposePrim(c, layer, readFile, folder, depth, variants); }
    }
};

/// Every number brought into float range (NaN kept): the converter turns doubles into floats everywhere, and an
/// out-of-range double -> float conversion is undefined behaviour (a hostile file must not reach it).
void ClampNumbers(Value& v) { for (double& d : v.nums) { if (d > 3.0e38) { d = 3.0e38; } else if (d < -3.0e38) { d = -3.0e38; } } }
void ClampNumbers(Prim& p) {
    for (auto& [name, a] : p.attrs) { ClampNumbers(a.value); for (auto& [t, v] : a.samples) { ClampNumbers(v); } }
    for (Prim& c : p.children) { ClampNumbers(c); }
}

bool LoadLayered(std::span<const std::byte> bytes, bool crate, const gltf::FileReader& readFile, gltf::Model& out, std::string* error) {
    Layer layer;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!(crate ? ParseCrate(bytes, layer, error) : ParseText(text, out.warnings, layer, error))) { return false; }
    Composer composer{out.warnings, {}, {}};
    composer.Compose(layer, readFile, "", 0);
    ClampNumbers(layer.root);
    for (auto& [key, v] : layer.stage) { ClampNumbers(v); }
    return Convert(layer.root, layer.stage, readFile, out, error);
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
    return LoadLayered(bytes, text.substr(0, 8) == "PXR-USDC", readFile, out, error);
}

} // namespace macro::usd
