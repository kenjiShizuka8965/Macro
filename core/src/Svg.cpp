#include "macro/core/Svg.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace macro {
namespace {

constexpr float kPi = 3.14159265358979f;

// ---- 2x3 affine matrices: (a b c d e f) maps (x, y) -> (a x + c y + e, b x + d y + f), as SVG writes them ----------
struct Affine {
    float m[6] = {1, 0, 0, 1, 0, 0};
    Vec2 Apply(Vec2 p) const { return {m[0] * p.x + m[2] * p.y + m[4], m[1] * p.x + m[3] * p.y + m[5]}; }
    Affine operator*(const Affine& o) const { // this after o
        Affine r;
        r.m[0] = m[0] * o.m[0] + m[2] * o.m[1], r.m[1] = m[1] * o.m[0] + m[3] * o.m[1];
        r.m[2] = m[0] * o.m[2] + m[2] * o.m[3], r.m[3] = m[1] * o.m[2] + m[3] * o.m[3];
        r.m[4] = m[0] * o.m[4] + m[2] * o.m[5] + m[4], r.m[5] = m[1] * o.m[4] + m[3] * o.m[5] + m[5];
        return r;
    }
    Affine Inverse() const {
        const float det = m[0] * m[3] - m[1] * m[2];
        Affine r;
        if (std::fabs(det) < 1e-12f) { return r; }
        const float i = 1.0f / det;
        r.m[0] = m[3] * i, r.m[1] = -m[1] * i, r.m[2] = -m[2] * i, r.m[3] = m[0] * i;
        r.m[4] = -(r.m[0] * m[4] + r.m[2] * m[5]), r.m[5] = -(r.m[1] * m[4] + r.m[3] * m[5]);
        return r;
    }
    float Scale() const { return std::sqrt(std::fabs(m[0] * m[3] - m[1] * m[2])); }
};

// ---- tiny XML ----------------------------------------------------------------------------------------------------
struct Element {
    std::string name;
    std::map<std::string, std::string> attributes;
    bool selfClosing = false, closing = false;
};

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/// The next tag from `at` (skips text, comments, <?...?>, <!...>). False at the end.
bool NextTag(std::string_view s, std::size_t& at, Element& e) {
    while (true) {
        const std::size_t lt = s.find('<', at);
        if (lt == std::string_view::npos) { return false; }
        if (s.compare(lt, 4, "<!--") == 0) { const std::size_t end = s.find("-->", lt); at = end == std::string_view::npos ? s.size() : end + 3; continue; }
        if (lt + 1 < s.size() && (s[lt + 1] == '?' || s[lt + 1] == '!')) { const std::size_t end = s.find('>', lt); at = end == std::string_view::npos ? s.size() : end + 1; continue; }
        std::size_t i = lt + 1;
        e = {};
        if (i < s.size() && s[i] == '/') { e.closing = true, ++i; }
        const std::size_t nameStart = i;
        while (i < s.size() && !IsSpace(s[i]) && s[i] != '>' && s[i] != '/') { ++i; }
        e.name = std::string(s.substr(nameStart, i - nameStart));
        if (const std::size_t colon = e.name.find(':'); colon != std::string::npos) { e.name = e.name.substr(colon + 1); } // (svg:path)
        while (i < s.size()) {
            while (i < s.size() && IsSpace(s[i])) { ++i; }
            if (i >= s.size()) { break; }
            if (s[i] == '>') { ++i; break; }
            if (s[i] == '/') { e.selfClosing = true, ++i; continue; }
            const std::size_t k0 = i;
            while (i < s.size() && s[i] != '=' && !IsSpace(s[i]) && s[i] != '>' && s[i] != '/') { ++i; }
            std::string key(s.substr(k0, i - k0));
            while (i < s.size() && IsSpace(s[i])) { ++i; }
            std::string value;
            if (i < s.size() && s[i] == '=') {
                ++i;
                while (i < s.size() && IsSpace(s[i])) { ++i; }
                if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
                    const char q = s[i++];
                    const std::size_t v0 = i;
                    while (i < s.size() && s[i] != q) { ++i; }
                    value = std::string(s.substr(v0, i - v0));
                    if (i < s.size()) { ++i; }
                }
            }
            if (const std::size_t colon = key.find(':'); colon != std::string::npos && key.compare(0, colon, "xlink") == 0) { key = key.substr(colon + 1); }
            if (!key.empty()) { e.attributes[key] = value; }
        }
        at = i;
        return true;
    }
}

// ---- numbers, colours, transforms ----------------------------------------------------------------------------------
struct Cursor {
    std::string_view s;
    std::size_t i = 0;
    void Skip() { while (i < s.size() && (IsSpace(s[i]) || s[i] == ',')) { ++i; } }
    bool Number(float& out) {
        Skip();
        if (i >= s.size()) { return false; }
        // (from_chars rejects a leading '+', and "1.5.5" is two numbers in path data: let it stop where a number ends)
        std::size_t j = i;
        if (s[j] == '+' || s[j] == '-') { ++j; }
        bool digits = false, dot = false;
        while (j < s.size() && (std::isdigit(static_cast<unsigned char>(s[j])) || (s[j] == '.' && !dot))) { digits |= s[j] != '.'; dot |= s[j] == '.'; ++j; }
        if (!digits) { return false; }
        if (j < s.size() && (s[j] == 'e' || s[j] == 'E')) {
            std::size_t k = j + 1;
            if (k < s.size() && (s[k] == '+' || s[k] == '-')) { ++k; }
            if (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) { j = k; while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) { ++j; } }
        }
        const std::string text(s.substr(s[i] == '+' ? i + 1 : i, j - (s[i] == '+' ? i + 1 : i)));
        out = std::strtof(text.c_str(), nullptr);
        i = j;
        return true;
    }
    bool Flag(bool& out) { // arc flags: a single 0 / 1 (may be written without separators: "a1 1 0 00 10 10")
        Skip();
        if (i < s.size() && (s[i] == '0' || s[i] == '1')) { out = s[i] == '1', ++i; return true; }
        return false;
    }
};

float Length(std::string_view v, float reference = 0) { // "12", "12px", "50%"
    Cursor c{v};
    float x = 0;
    if (!c.Number(x)) { return 0; }
    if (c.i < v.size() && v[c.i] == '%') { return x * 0.01f * reference; }
    return x;
}

bool HexColour(std::string_view h, Color& out) {
    auto hex = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; };
    if (h.size() == 3 || h.size() == 4) {
        int v[4] = {15, 15, 15, 15};
        for (std::size_t i = 0; i < h.size(); ++i) { if ((v[i] = hex(h[i])) < 0) { return false; } }
        out = {float(v[0]) / 15, float(v[1]) / 15, float(v[2]) / 15, float(v[3]) / 15};
        return true;
    }
    if (h.size() == 6 || h.size() == 8) {
        int v[4] = {255, 255, 255, 255};
        for (std::size_t i = 0; i < h.size() / 2; ++i) {
            const int a = hex(h[i * 2]), b = hex(h[i * 2 + 1]);
            if (a < 0 || b < 0) { return false; }
            v[i] = a * 16 + b;
        }
        out = {float(v[0]) / 255, float(v[1]) / 255, float(v[2]) / 255, float(v[3]) / 255};
        return true;
    }
    return false;
}

bool ParseColour(std::string_view v, Color& out) {
    while (!v.empty() && IsSpace(v.front())) { v.remove_prefix(1); }
    while (!v.empty() && IsSpace(v.back())) { v.remove_suffix(1); }
    if (!v.empty() && v[0] == '#') { return HexColour(v.substr(1), out); }
    if (v.rfind("rgb", 0) == 0) {
        const std::size_t open = v.find('(');
        if (open == std::string_view::npos) { return false; }
        Cursor c{v.substr(open + 1)};
        float ch[4] = {0, 0, 0, 1};
        for (int k = 0; k < 4; ++k) {
            if (!c.Number(ch[k])) { if (k < 3) { return false; } break; }
            if (c.i < c.s.size() && c.s[c.i] == '%') { ch[k] *= 2.55f, ++c.i; }
        }
        out = {ch[0] / 255, ch[1] / 255, ch[2] / 255, ch[3]};
        return true;
    }
    static const std::map<std::string_view, std::uint32_t> kNamed = {
        {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF}, {"yellow", 0xFFFF00},
        {"cyan", 0x00FFFF}, {"aqua", 0x00FFFF}, {"magenta", 0xFF00FF}, {"fuchsia", 0xFF00FF}, {"gray", 0x808080}, {"grey", 0x808080},
        {"silver", 0xC0C0C0}, {"maroon", 0x800000}, {"olive", 0x808000}, {"lime", 0x00FF00}, {"teal", 0x008080}, {"navy", 0x000080},
        {"purple", 0x800080}, {"orange", 0xFFA500}, {"pink", 0xFFC0CB}, {"brown", 0xA52A2A}, {"gold", 0xFFD700}, {"darkgray", 0xA9A9A9},
        {"lightgray", 0xD3D3D3}, {"darkgrey", 0xA9A9A9}, {"lightgrey", 0xD3D3D3}, {"skyblue", 0x87CEEB}, {"steelblue", 0x4682B4},
        {"tomato", 0xFF6347}, {"crimson", 0xDC143C}, {"indigo", 0x4B0082}, {"violet", 0xEE82EE}, {"salmon", 0xFA8072}, {"coral", 0xFF7F50},
        {"darkgreen", 0x006400}, {"darkblue", 0x00008B}, {"darkred", 0x8B0000}, {"forestgreen", 0x228B22}, {"royalblue", 0x4169E1}};
    std::string lower(v);
    for (char& ch : lower) { ch = char(std::tolower(static_cast<unsigned char>(ch))); }
    if (lower == "transparent") { out = {0, 0, 0, 0}; return true; }
    const auto it = kNamed.find(lower);
    if (it == kNamed.end()) { return false; }
    out = {float((it->second >> 16) & 255) / 255, float((it->second >> 8) & 255) / 255, float(it->second & 255) / 255, 1};
    return true;
}

Affine ParseTransform(std::string_view v) {
    Affine total;
    std::size_t i = 0;
    while (i < v.size()) {
        while (i < v.size() && (IsSpace(v[i]) || v[i] == ',')) { ++i; }
        const std::size_t n0 = i;
        while (i < v.size() && std::isalpha(static_cast<unsigned char>(v[i]))) { ++i; }
        const std::string_view name = v.substr(n0, i - n0);
        const std::size_t open = v.find('(', i), close = v.find(')', i);
        if (name.empty() || open == std::string_view::npos || close == std::string_view::npos) { break; }
        Cursor c{v.substr(open + 1, close - open - 1)};
        float a[6] = {};
        int n = 0;
        while (n < 6 && c.Number(a[n])) { ++n; }
        Affine t;
        if (name == "matrix" && n == 6) { std::copy(a, a + 6, t.m); }
        else if (name == "translate") { t.m[4] = a[0], t.m[5] = n > 1 ? a[1] : 0; }
        else if (name == "scale") { t.m[0] = a[0], t.m[3] = n > 1 ? a[1] : a[0]; }
        else if (name == "rotate") {
            const float r = a[0] * kPi / 180, cs = std::cos(r), sn = std::sin(r);
            t.m[0] = cs, t.m[1] = sn, t.m[2] = -sn, t.m[3] = cs;
            if (n == 3) { Affine to, back; to.m[4] = a[1], to.m[5] = a[2], back.m[4] = -a[1], back.m[5] = -a[2]; t = to * t * back; }
        }
        else if (name == "skewX") { t.m[2] = std::tan(a[0] * kPi / 180); }
        else if (name == "skewY") { t.m[1] = std::tan(a[0] * kPi / 180); }
        total = total * t;
        i = close + 1;
    }
    return total;
}

// ---- paths -----------------------------------------------------------------------------------------------------------
struct PathBuilder {
    Affine xf;
    float tolerance = 0.25f; ///< flattening error (canvas units, before the raster scale: set from the expected scale)
    std::vector<std::vector<Vec2>> contours;
    std::vector<bool> closed;
    void Move(Vec2 p) { contours.push_back({xf.Apply(p)}), closed.push_back(false); }
    void Line(Vec2 p) { if (contours.empty()) { Move(p); return; } contours.back().push_back(xf.Apply(p)); }
    void Close() { if (!closed.empty()) { closed.back() = true; } }
    int Steps(float length) const { return std::clamp(int(std::ceil(std::sqrt(length * xf.Scale() / tolerance))), 2, 256); }
    void Cubic(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3) {
        const int n = Steps((p1 - p0).Length() + (p2 - p1).Length() + (p3 - p2).Length());
        for (int k = 1; k <= n; ++k) {
            const float t = float(k) / float(n), u = 1 - t;
            Line(p0 * (u * u * u) + p1 * (3 * u * u * t) + p2 * (3 * u * t * t) + p3 * (t * t * t));
        }
    }
    void Quad(Vec2 p0, Vec2 p1, Vec2 p2) {
        const int n = Steps((p1 - p0).Length() + (p2 - p1).Length());
        for (int k = 1; k <= n; ++k) { const float t = float(k) / float(n), u = 1 - t; Line(p0 * (u * u) + p1 * (2 * u * t) + p2 * (t * t)); }
    }
    void Arc(Vec2 p0, float rx, float ry, float angle, bool large, bool sweep, Vec2 p1) { // endpoint -> centre form (SVG spec F.6)
        if (rx == 0 || ry == 0) { Line(p1); return; }
        rx = std::fabs(rx), ry = std::fabs(ry);
        const float phi = angle * kPi / 180, cs = std::cos(phi), sn = std::sin(phi);
        const Vec2 d = (p0 - p1) * 0.5f;
        const Vec2 q{cs * d.x + sn * d.y, -sn * d.x + cs * d.y};
        const float lambda = (q.x * q.x) / (rx * rx) + (q.y * q.y) / (ry * ry);
        if (lambda > 1) { rx *= std::sqrt(lambda), ry *= std::sqrt(lambda); }
        float num = rx * rx * ry * ry - rx * rx * q.y * q.y - ry * ry * q.x * q.x;
        const float den = rx * rx * q.y * q.y + ry * ry * q.x * q.x;
        float k = den > 0 ? std::sqrt(std::max(0.0f, num / den)) : 0;
        if (large == sweep) { k = -k; }
        const Vec2 cq{k * rx * q.y / ry, -k * ry * q.x / rx};
        const Vec2 c{cs * cq.x - sn * cq.y + (p0.x + p1.x) * 0.5f, sn * cq.x + cs * cq.y + (p0.y + p1.y) * 0.5f};
        auto ang = [](Vec2 u, Vec2 v) { return std::atan2(u.x * v.y - u.y * v.x, u.x * v.x + u.y * v.y); };
        const Vec2 v1{(q.x - cq.x) / rx, (q.y - cq.y) / ry}, v2{(-q.x - cq.x) / rx, (-q.y - cq.y) / ry};
        const float t1 = ang({1, 0}, v1);
        float dt = ang(v1, v2);
        if (!sweep && dt > 0) { dt -= 2 * kPi; }
        if (sweep && dt < 0) { dt += 2 * kPi; }
        const int n = Steps(std::fabs(dt) * std::max(rx, ry));
        for (int s = 1; s <= n; ++s) {
            const float t = t1 + dt * float(s) / float(n);
            const Vec2 e{rx * std::cos(t), ry * std::sin(t)};
            Line(s == n ? p1 : Vec2{cs * e.x - sn * e.y + c.x, sn * e.x + cs * e.y + c.y});
        }
    }
};

void ParsePathData(std::string_view d, PathBuilder& pb) {
    Cursor c{d};
    char command = 0;
    Vec2 cur{}, start{}, lastControl{};
    char lastCommand = 0;
    while (true) {
        c.Skip();
        if (c.i >= d.size()) { break; }
        if (std::isalpha(static_cast<unsigned char>(d[c.i]))) { command = d[c.i++]; }
        else if (command == 0) { break; }
        const bool rel = std::islower(static_cast<unsigned char>(command)) != 0;
        const char up = char(std::toupper(static_cast<unsigned char>(command)));
        const Vec2 base = rel ? cur : Vec2{};
        float v[7];
        auto read = [&](int n) { for (int k = 0; k < n; ++k) { if (!c.Number(v[k])) { return false; } } return true; };
        if (up == 'Z') { pb.Close(), cur = start, lastCommand = 'Z'; command = 0; continue; }
        if (up == 'M') {
            if (!read(2)) { break; }
            cur = base + Vec2{v[0], v[1]}, start = cur, pb.Move(cur);
            command = rel ? 'l' : 'L'; // (further pairs are line-tos)
        } else if (up == 'L') { if (!read(2)) { break; } cur = base + Vec2{v[0], v[1]}, pb.Line(cur); }
        else if (up == 'H') { if (!read(1)) { break; } cur.x = (rel ? cur.x : 0) + v[0], pb.Line(cur); }
        else if (up == 'V') { if (!read(1)) { break; } cur.y = (rel ? cur.y : 0) + v[0], pb.Line(cur); }
        else if (up == 'C') {
            if (!read(6)) { break; }
            const Vec2 p1 = base + Vec2{v[0], v[1]}, p2 = base + Vec2{v[2], v[3]}, p3 = base + Vec2{v[4], v[5]};
            pb.Cubic(cur, p1, p2, p3), lastControl = p2, cur = p3;
        } else if (up == 'S') {
            if (!read(4)) { break; }
            const Vec2 p1 = (lastCommand == 'C' || lastCommand == 'S') ? cur * 2.0f - lastControl : cur;
            const Vec2 p2 = base + Vec2{v[0], v[1]}, p3 = base + Vec2{v[2], v[3]};
            pb.Cubic(cur, p1, p2, p3), lastControl = p2, cur = p3;
        } else if (up == 'Q') {
            if (!read(4)) { break; }
            const Vec2 p1 = base + Vec2{v[0], v[1]}, p2 = base + Vec2{v[2], v[3]};
            pb.Quad(cur, p1, p2), lastControl = p1, cur = p2;
        } else if (up == 'T') {
            if (!read(2)) { break; }
            const Vec2 p1 = (lastCommand == 'Q' || lastCommand == 'T') ? cur * 2.0f - lastControl : cur;
            const Vec2 p2 = base + Vec2{v[0], v[1]};
            pb.Quad(cur, p1, p2), lastControl = p1, cur = p2;
        } else if (up == 'A') {
            bool large = false, sweep = false;
            if (!c.Number(v[0]) || !c.Number(v[1]) || !c.Number(v[2]) || !c.Flag(large) || !c.Flag(sweep) || !c.Number(v[3]) || !c.Number(v[4])) { break; }
            const Vec2 p = base + Vec2{v[3], v[4]};
            pb.Arc(cur, v[0], v[1], v[2], large, sweep, p), cur = p;
        } else { break; }
        lastCommand = up;
    }
}

// ---- styles (inherited through <g>) ----------------------------------------------------------------------------------
struct Style {
    std::string fill = "black", stroke = "none";
    float strokeWidth = 1, opacity = 1, fillOpacity = 1, strokeOpacity = 1;
    bool evenOdd = false;
    SvgShape::Cap cap = SvgShape::Cap::Butt;
    Affine xf;
};

void ApplyProperty(Style& st, const std::string& key, const std::string& value) {
    if (key == "fill") { st.fill = value; }
    else if (key == "stroke") { st.stroke = value; }
    else if (key == "stroke-width") { st.strokeWidth = Length(value); }
    else if (key == "fill-rule") { st.evenOdd = value.find("evenodd") != std::string::npos; }
    else if (key == "stroke-linecap") { st.cap = value.find("round") != std::string::npos ? SvgShape::Cap::Round : value.find("square") != std::string::npos ? SvgShape::Cap::Square : SvgShape::Cap::Butt; }
    else if (key == "fill-opacity") { st.fillOpacity = std::clamp(Length(value), 0.0f, 1.0f); }
    else if (key == "stroke-opacity") { st.strokeOpacity = std::clamp(Length(value), 0.0f, 1.0f); }
}

void ApplyStyle(Style& st, const Element& e) {
    for (const auto& [k, v] : e.attributes) { ApplyProperty(st, k, v); }
    if (const auto it = e.attributes.find("style"); it != e.attributes.end()) { // "fill:red; stroke-width:2"
        std::string_view s = it->second;
        while (!s.empty()) {
            const std::size_t semi = s.find(';');
            const std::string_view decl = s.substr(0, semi);
            if (const std::size_t colon = decl.find(':'); colon != std::string_view::npos) {
                auto trim = [](std::string_view x) { while (!x.empty() && IsSpace(x.front())) { x.remove_prefix(1); } while (!x.empty() && IsSpace(x.back())) { x.remove_suffix(1); } return std::string(x); };
                ApplyProperty(st, trim(decl.substr(0, colon)), trim(decl.substr(colon + 1)));
            }
            if (semi == std::string_view::npos) { break; }
            s.remove_prefix(semi + 1);
        }
    }
}

struct Gradient {
    bool radial = false, userSpace = false;
    std::map<std::string, std::string> attributes;
    std::vector<SvgPaint::Stop> stops;
    Affine transform;
    std::string href;
};

float Attr(const Element& e, const char* name, float fallback = 0, float reference = 0) {
    const auto it = e.attributes.find(name);
    return it == e.attributes.end() ? fallback : Length(it->second, reference);
}

// ---- rasterising: signed-area accumulation (font-rs, R. Levien) -------------------------------------------------------
struct Raster {
    int w = 0, h = 0;
    std::vector<float> acc;
    void Reset() { std::fill(acc.begin(), acc.end(), 0.0f); }
    void LineTo(Vec2 p0, Vec2 p1) {
        if (std::fabs(p0.y - p1.y) <= 1e-6f) { return; }
        float dir = 1;
        if (p0.y > p1.y) { std::swap(p0, p1), dir = -1; }
        const float lim = float(w) - 1e-3f;
        p0.x = std::clamp(p0.x, 0.0f, lim), p1.x = std::clamp(p1.x, 0.0f, lim); // (outside the canvas: counts at its edge column)
        const float dxdy = (p1.x - p0.x) / (p1.y - p0.y);
        float x = p0.x;
        if (p0.y < 0) { x -= p0.y * dxdy; }
        const int yEnd = std::min(h, int(std::ceil(p1.y)));
        for (int y = std::max(0, int(p0.y)); y < yEnd; ++y) {
            const std::size_t line = std::size_t(y) * std::size_t(w);
            const float dy = std::min(float(y + 1), p1.y) - std::max(float(y), p0.y);
            const float xnext = x + dxdy * dy, d = dy * dir;
            const float x0 = std::min(x, xnext), x1 = std::max(x, xnext);
            const float x0floor = std::floor(x0);
            const int x0i = int(x0floor), x1i = int(std::ceil(x1));
            if (x1i <= x0i + 1) {
                const float xmf = 0.5f * (x + xnext) - x0floor;
                acc[line + std::size_t(x0i)] += d - d * xmf;
                acc[line + std::size_t(x0i) + 1] += d * xmf;
            } else {
                const float s = 1.0f / (x1 - x0), x0f = x0 - x0floor, a0 = 0.5f * s * (1 - x0f) * (1 - x0f);
                const float x1f = x1 - float(x1i) + 1, am = 0.5f * s * x1f * x1f;
                acc[line + std::size_t(x0i)] += d * a0;
                if (x1i == x0i + 2) {
                    acc[line + std::size_t(x0i) + 1] += d * (1 - a0 - am);
                } else {
                    const float a1 = s * (1.5f - x0f);
                    acc[line + std::size_t(x0i) + 1] += d * (a1 - a0);
                    for (int xi = x0i + 2; xi < x1i - 1; ++xi) { acc[line + std::size_t(xi)] += d * s; }
                    const float a2 = a1 + float(x1i - x0i - 3) * s;
                    acc[line + std::size_t(x1i - 1)] += d * (1 - a2 - am);
                }
                acc[line + std::size_t(x1i)] += d * am;
            }
            x = xnext;
        }
    }
    void Polygon(const std::vector<Vec2>& pts) {
        for (std::size_t i = 0; i + 1 < pts.size(); ++i) { LineTo(pts[i], pts[i + 1]); }
        if (pts.size() > 2) { LineTo(pts.back(), pts.front()); }
    }
};

/// Stroke outline pieces (each a closed, consistently oriented polygon; their union is the stroke): a quad per
/// segment, a disc at each joint (round joins) and at round caps, a square extension at square caps.
void StrokePieces(const std::vector<Vec2>& c, bool closed, float halfWidth, SvgShape::Cap cap, std::vector<std::vector<Vec2>>& out) {
    if (c.size() < 2 || halfWidth <= 0) { return; }
    auto disc = [&](Vec2 p) {
        const int n = std::clamp(int(halfWidth * 2.0f) + 6, 8, 48);
        std::vector<Vec2> d;
        for (int k = 0; k < n; ++k) { const float a = 2 * kPi * float(k) / float(n); d.push_back(p + Vec2{std::cos(a), std::sin(a)} * halfWidth); }
        out.push_back(std::move(d));
    };
    const std::size_t segments = closed ? c.size() : c.size() - 1;
    for (std::size_t i = 0; i < segments; ++i) {
        Vec2 a = c[i], b = c[(i + 1) % c.size()];
        Vec2 dir = b - a;
        const float len = dir.Length();
        if (len < 1e-6f) { continue; }
        dir = dir * (1.0f / len);
        if (!closed && cap == SvgShape::Cap::Square) {
            if (i == 0) { a = a - dir * halfWidth; }
            if (i + 1 == segments) { b = b + dir * halfWidth; }
        }
        const Vec2 n{-dir.y * halfWidth, dir.x * halfWidth};
        out.push_back({a + n, b + n, b - n, a - n});
        // (orientation: every piece the same way round, so overlaps add up and the nonzero coverage clamps)
        auto& q = out.back();
        float area = 0;
        for (std::size_t k = 0; k < q.size(); ++k) { const Vec2 p = q[k], r = q[(k + 1) % q.size()]; area += p.x * r.y - r.x * p.y; }
        if (area < 0) { std::reverse(q.begin(), q.end()); }
    }
    const std::size_t joints = c.size();
    for (std::size_t i = 0; i < joints; ++i) {
        const bool end = !closed && (i == 0 || i + 1 == joints);
        if (end && cap != SvgShape::Cap::Round) { continue; }
        disc(c[i]);
    }
}

Color PaintAt(const SvgPaint& p, Vec2 user) {
    if (p.kind == SvgPaint::Kind::Colour) { return p.colour; }
    if (p.stops.empty()) { return {0, 0, 0, 0}; }
    Affine inv;
    std::copy(p.inverse, p.inverse + 6, inv.m);
    const Vec2 g = inv.Apply(user);
    float t = 0;
    if (p.kind == SvgPaint::Kind::Linear) {
        const Vec2 d = p.p1 - p.p0;
        const float dd = d.x * d.x + d.y * d.y;
        t = dd > 0 ? ((g.x - p.p0.x) * d.x + (g.y - p.p0.y) * d.y) / dd : 0;
    } else {
        t = p.radius > 0 ? (g - p.p0).Length() / p.radius : 0;
    }
    t = std::clamp(t, 0.0f, 1.0f); // (spreadMethod pad)
    if (t <= p.stops.front().offset) { return p.stops.front().colour; }
    for (std::size_t i = 1; i < p.stops.size(); ++i) {
        if (t <= p.stops[i].offset) {
            const SvgPaint::Stop& a = p.stops[i - 1];
            const SvgPaint::Stop& b = p.stops[i];
            const float u = b.offset > a.offset ? (t - a.offset) / (b.offset - a.offset) : 0;
            return {a.colour.r + (b.colour.r - a.colour.r) * u, a.colour.g + (b.colour.g - a.colour.g) * u, a.colour.b + (b.colour.b - a.colour.b) * u,
                    a.colour.a + (b.colour.a - a.colour.a) * u};
        }
    }
    return p.stops.back().colour;
}

} // namespace

// ---- parse -------------------------------------------------------------------------------------------------------------

SvgImage ParseSvg(std::string_view text) {
    SvgImage out;
    std::size_t at = 0;
    Element e;
    std::vector<Style> stack{Style{}};
    std::map<std::string, Gradient> gradients;
    std::string currentGradient;
    struct Pending { std::size_t shape; bool fill; std::string id; Affine xf; };
    std::vector<Pending> pending;
    bool sawSvg = false;
    int defsDepth = 0;
    auto shapePaint = [&](const std::string& value, float opacity, bool fill, std::size_t shapeIndex, const Affine& xf) {
        SvgPaint p;
        if (value.empty() || value == "none") { return p; }
        if (value.rfind("url(", 0) == 0) {
            const std::size_t hash = value.find('#'), close = value.find(')');
            if (hash != std::string::npos && close != std::string::npos && close > hash) { pending.push_back({shapeIndex, fill, value.substr(hash + 1, close - hash - 1), xf}); }
            p.kind = SvgPaint::Kind::Linear; // (resolved after parsing: the gradient may come later in the file)
            p.colour.a = opacity;
            return p;
        }
        Color c;
        if (!ParseColour(value, c)) { return p; }
        c.a *= opacity;
        p.kind = SvgPaint::Kind::Colour, p.colour = c;
        return p;
    };
    while (NextTag(text, at, e)) {
        if (e.closing) {
            if (e.name == "g" || e.name == "svg" || e.name == "a") { if (stack.size() > 1) { stack.pop_back(); } }
            if (e.name == "defs") { defsDepth = std::max(0, defsDepth - 1); }
            if (e.name == "linearGradient" || e.name == "radialGradient") { currentGradient.clear(); }
            continue;
        }
        if (e.name == "svg") {
            const bool outer = !sawSvg;
            sawSvg = true;
            Style st = stack.back();
            ApplyStyle(st, e);
            if (outer) {
                const auto vb = e.attributes.find("viewBox");
                if (vb != e.attributes.end()) {
                    Cursor c{vb->second};
                    float v[4] = {};
                    if (c.Number(v[0]) && c.Number(v[1]) && c.Number(v[2]) && c.Number(v[3])) { out.viewBox = {{v[0], v[1]}, {v[0] + v[2], v[1] + v[3]}}; }
                }
                const float vw = out.viewBox.max.x - out.viewBox.min.x, vh = out.viewBox.max.y - out.viewBox.min.y;
                out.width = Attr(e, "width", vw > 0 ? vw : 300, vw), out.height = Attr(e, "height", vh > 0 ? vh : 150, vh);
                if (out.width <= 0) { out.width = vw > 0 ? vw : 300; }
                if (out.height <= 0) { out.height = vh > 0 ? vh : 150; }
                if (vw <= 0 || vh <= 0) { out.viewBox = {{0, 0}, {out.width, out.height}}; }
            }
            if (!e.selfClosing) { stack.push_back(st); }
            continue;
        }
        if (e.name == "defs") { if (!e.selfClosing) { ++defsDepth; } continue; }
        if (e.name == "linearGradient" || e.name == "radialGradient") {
            const auto id = e.attributes.find("id");
            if (id == e.attributes.end()) { continue; }
            Gradient& g = gradients[id->second];
            g.radial = e.name == "radialGradient";
            g.attributes = e.attributes;
            g.userSpace = e.attributes.count("gradientUnits") && e.attributes.at("gradientUnits") == "userSpaceOnUse";
            if (const auto t = e.attributes.find("gradientTransform"); t != e.attributes.end()) { g.transform = ParseTransform(t->second); }
            if (const auto h = e.attributes.find("href"); h != e.attributes.end() && !h->second.empty() && h->second[0] == '#') { g.href = h->second.substr(1); }
            if (!e.selfClosing) { currentGradient = id->second; }
            continue;
        }
        if (e.name == "stop" && !currentGradient.empty()) {
            Style st;
            std::string colour = e.attributes.count("stop-color") ? e.attributes.at("stop-color") : "black";
            float opacity = e.attributes.count("stop-opacity") ? Length(e.attributes.at("stop-opacity")) : 1.0f;
            if (const auto s = e.attributes.find("style"); s != e.attributes.end()) { // stop-color in style=""
                const std::string& v = s->second;
                if (const std::size_t k = v.find("stop-color:"); k != std::string::npos) { colour = v.substr(k + 11, v.find(';', k) - k - 11); }
                if (const std::size_t k = v.find("stop-opacity:"); k != std::string::npos) { opacity = Length(v.substr(k + 13)); }
            }
            Color c{0, 0, 0, 1};
            ParseColour(colour, c);
            c.a *= opacity;
            const auto off = e.attributes.find("offset");
            float o = off == e.attributes.end() ? 0 : Length(off->second, 1.0f);
            Gradient& g = gradients[currentGradient];
            o = std::clamp(o, g.stops.empty() ? 0.0f : g.stops.back().offset, 1.0f);
            g.stops.push_back({o, c});
            continue;
        }
        if (defsDepth > 0) { continue; } // (shapes in <defs> are only drawn through <use>: not supported)
        Style st = stack.back();
        ApplyStyle(st, e);
        if (const auto t = e.attributes.find("transform"); t != e.attributes.end()) { st.xf = st.xf * ParseTransform(t->second); }
        if (const auto o = e.attributes.find("opacity"); o != e.attributes.end()) { st.opacity *= std::clamp(Length(o->second), 0.0f, 1.0f); }
        if (e.name == "g" || e.name == "a") { if (!e.selfClosing) { stack.push_back(st); } continue; }
        PathBuilder pb;
        pb.xf = st.xf;
        const float vw = out.viewBox.max.x - out.viewBox.min.x, vh = out.viewBox.max.y - out.viewBox.min.y;
        if (e.name == "path") {
            const auto d = e.attributes.find("d");
            if (d == e.attributes.end()) { continue; }
            ParsePathData(d->second, pb);
        } else if (e.name == "rect") {
            const float x = Attr(e, "x", 0, vw), y = Attr(e, "y", 0, vh), w = Attr(e, "width", 0, vw), h = Attr(e, "height", 0, vh);
            if (w <= 0 || h <= 0) { continue; }
            float rx = Attr(e, "rx", -1, vw), ry = Attr(e, "ry", -1, vh);
            if (rx < 0) { rx = ry; }
            if (ry < 0) { ry = rx; }
            rx = std::clamp(rx, 0.0f, w * 0.5f), ry = std::clamp(ry, 0.0f, h * 0.5f);
            if (rx <= 0 || ry <= 0) {
                pb.Move({x, y}), pb.Line({x + w, y}), pb.Line({x + w, y + h}), pb.Line({x, y + h}), pb.Close();
            } else {
                pb.Move({x + rx, y}), pb.Line({x + w - rx, y}), pb.Arc({x + w - rx, y}, rx, ry, 0, false, true, {x + w, y + ry});
                pb.Line({x + w, y + h - ry}), pb.Arc({x + w, y + h - ry}, rx, ry, 0, false, true, {x + w - rx, y + h});
                pb.Line({x + rx, y + h}), pb.Arc({x + rx, y + h}, rx, ry, 0, false, true, {x, y + h - ry});
                pb.Line({x, y + ry}), pb.Arc({x, y + ry}, rx, ry, 0, false, true, {x + rx, y}), pb.Close();
            }
        } else if (e.name == "circle" || e.name == "ellipse") {
            const float cx = Attr(e, "cx", 0, vw), cy = Attr(e, "cy", 0, vh);
            const float rx = e.name == "circle" ? Attr(e, "r", 0, std::sqrt((vw * vw + vh * vh) * 0.5f)) : Attr(e, "rx", 0, vw);
            const float ry = e.name == "circle" ? rx : Attr(e, "ry", 0, vh);
            if (rx <= 0 || ry <= 0) { continue; }
            pb.Move({cx + rx, cy}), pb.Arc({cx + rx, cy}, rx, ry, 0, false, true, {cx - rx, cy}), pb.Arc({cx - rx, cy}, rx, ry, 0, false, true, {cx + rx, cy}), pb.Close();
        } else if (e.name == "line") {
            pb.Move({Attr(e, "x1", 0, vw), Attr(e, "y1", 0, vh)}), pb.Line({Attr(e, "x2", 0, vw), Attr(e, "y2", 0, vh)});
        } else if (e.name == "polyline" || e.name == "polygon") {
            const auto pts = e.attributes.find("points");
            if (pts == e.attributes.end()) { continue; }
            Cursor c{pts->second};
            float x = 0, y = 0;
            bool first = true;
            while (c.Number(x) && c.Number(y)) { if (first) { pb.Move({x, y}), first = false; } else { pb.Line({x, y}); } }
            if (e.name == "polygon") { pb.Close(); }
        } else {
            continue; // (text, image, use...: not drawn)
        }
        SvgShape shape;
        shape.contours = std::move(pb.contours), shape.closed = std::move(pb.closed);
        shape.strokeWidth = st.strokeWidth * st.xf.Scale(), shape.opacity = st.opacity, shape.evenOdd = st.evenOdd, shape.cap = st.cap;
        const std::size_t index = out.shapes.size();
        shape.fill = shapePaint(st.fill, st.fillOpacity, true, index, st.xf);
        shape.stroke = shapePaint(st.stroke, st.strokeOpacity, false, index, st.xf);
        out.shapes.push_back(std::move(shape));
    }
    if (!sawSvg) { out.error = "no <svg> element"; return out; }
    // gradients: resolve references (href inheritance of stops / attributes, bounding-box units)
    for (const Pending& p : pending) {
        const auto it = gradients.find(p.id);
        SvgShape& shape = out.shapes[p.shape];
        SvgPaint& paint = p.fill ? shape.fill : shape.stroke;
        const float opacity = paint.colour.a;
        if (it == gradients.end()) { paint = {}; continue; }
        Gradient g = it->second;
        for (int hops = 0; hops < 8 && g.stops.empty() && !g.href.empty(); ++hops) {
            const auto base = gradients.find(g.href);
            if (base == gradients.end()) { break; }
            g.stops = base->second.stops;
            for (const auto& [k, v] : base->second.attributes) { g.attributes.emplace(k, v); }
            g.href = base->second.href;
        }
        if (g.stops.empty()) { paint = {}; continue; }
        if (g.stops.size() == 1) { paint.kind = SvgPaint::Kind::Colour, paint.colour = g.stops[0].colour, paint.colour.a *= opacity; continue; }
        auto get = [&](const char* k, float fallback, bool) { // ("50%" = 0.5: a fraction of the bounding box)
            const auto a = g.attributes.find(k);
            return a == g.attributes.end() ? fallback : Length(a->second, 1.0f);
        };
        paint.kind = g.radial ? SvgPaint::Kind::Radial : SvgPaint::Kind::Linear;
        paint.stops = g.stops;
        for (SvgPaint::Stop& s : paint.stops) { s.colour.a *= opacity; }
        if (g.radial) {
            paint.p0 = {get("cx", g.userSpace ? 0 : 0.5f, true), get("cy", g.userSpace ? 0 : 0.5f, true)};
            paint.radius = get("r", g.userSpace ? 0 : 0.5f, true);
        } else {
            paint.p0 = {get("x1", 0, true), get("y1", 0, true)}, paint.p1 = {get("x2", g.userSpace ? 0 : 1, true), get("y2", 0, true)};
        }
        // gradient space -> canvas: (bounding box units: the box of the shape, in its own user space) then the shape's
        // transform; PaintAt needs the inverse
        Affine toCanvas = p.xf * g.transform;
        if (!g.userSpace) {
            Affine inv = p.xf.Inverse();
            Vec2 lo{1e30f, 1e30f}, hi{-1e30f, -1e30f};
            for (const auto& c : shape.contours) { for (const Vec2 q : c) { const Vec2 u = inv.Apply(q); lo = {std::min(lo.x, u.x), std::min(lo.y, u.y)}, hi = {std::max(hi.x, u.x), std::max(hi.y, u.y)}; } }
            Affine box;
            box.m[0] = std::max(hi.x - lo.x, 1e-6f), box.m[3] = std::max(hi.y - lo.y, 1e-6f), box.m[4] = lo.x, box.m[5] = lo.y;
            toCanvas = p.xf * box * g.transform;
        }
        const Affine inv = toCanvas.Inverse();
        std::copy(inv.m, inv.m + 6, paint.inverse);
    }
    return out;
}

// ---- rasterise -----------------------------------------------------------------------------------------------------------

std::vector<std::uint8_t> RasterizeSvg(const SvgImage& svg, int width, int height) {
    std::vector<std::uint8_t> out(std::size_t(std::max(width, 0)) * std::size_t(std::max(height, 0)) * 4, 0);
    if (width <= 0 || height <= 0) { return out; }
    const float vw = svg.viewBox.max.x - svg.viewBox.min.x, vh = svg.viewBox.max.y - svg.viewBox.min.y;
    if (vw <= 0 || vh <= 0) { return out; }
    const float s = std::min(float(width) / vw, float(height) / vh);
    const Vec2 offset{(float(width) - vw * s) * 0.5f - svg.viewBox.min.x * s, (float(height) - vh * s) * 0.5f - svg.viewBox.min.y * s};
    auto toPixel = [&](Vec2 p) { return Vec2{p.x * s + offset.x, p.y * s + offset.y}; };
    std::vector<float> colour(std::size_t(width) * std::size_t(height) * 4, 0.0f); // premultiplied
    Raster r;
    r.w = width, r.h = height;
    r.acc.assign(std::size_t(width) * std::size_t(height) + 2, 0.0f);
    auto composite = [&](const SvgPaint& paint, float opacity, bool evenOdd) {
        float run = 0;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const std::size_t i = std::size_t(y) * std::size_t(width) + std::size_t(x);
                run += r.acc[i];
                float cov = std::fabs(run);
                if (evenOdd) { cov = std::fmod(cov, 2.0f); if (cov > 1.0f) { cov = 2.0f - cov; } }
                cov = std::min(cov, 1.0f) * opacity;
                if (cov <= 1.0f / 512.0f) { continue; }
                const Color c = PaintAt(paint, {(float(x) + 0.5f - offset.x) / s, (float(y) + 0.5f - offset.y) / s});
                const float a = c.a * cov;
                float* o = &colour[i * 4];
                o[0] = c.r * a + o[0] * (1 - a), o[1] = c.g * a + o[1] * (1 - a), o[2] = c.b * a + o[2] * (1 - a), o[3] = a + o[3] * (1 - a);
            }
        }
    };
    std::vector<Vec2> poly;
    std::vector<std::vector<Vec2>> pieces;
    for (const SvgShape& shape : svg.shapes) {
        if (shape.fill.kind != SvgPaint::Kind::None) {
            r.Reset();
            for (const auto& c : shape.contours) {
                if (c.size() < 3) { continue; }
                poly.clear();
                for (const Vec2 p : c) { poly.push_back(toPixel(p)); }
                r.Polygon(poly);
            }
            composite(shape.fill, shape.opacity, shape.evenOdd);
        }
        if (shape.stroke.kind != SvgPaint::Kind::None && shape.strokeWidth > 0) {
            r.Reset(), pieces.clear();
            for (std::size_t k = 0; k < shape.contours.size(); ++k) {
                poly.clear();
                for (const Vec2 p : shape.contours[k]) { poly.push_back(toPixel(p)); }
                StrokePieces(poly, k < shape.closed.size() && shape.closed[k], std::max(shape.strokeWidth * s * 0.5f, 0.35f), shape.cap, pieces);
            }
            for (const auto& piece : pieces) { r.Polygon(piece); }
            composite(shape.stroke, shape.opacity, false);
        }
    }
    for (std::size_t i = 0; i < std::size_t(width) * std::size_t(height); ++i) { // premultiplied -> straight RGBA8
        const float a = colour[i * 4 + 3];
        auto byte = [](float v) { return std::uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        out[i * 4 + 0] = byte(a > 0 ? colour[i * 4 + 0] / a : 0), out[i * 4 + 1] = byte(a > 0 ? colour[i * 4 + 1] / a : 0);
        out[i * 4 + 2] = byte(a > 0 ? colour[i * 4 + 2] / a : 0), out[i * 4 + 3] = byte(a);
    }
    return out;
}

} // namespace macro
