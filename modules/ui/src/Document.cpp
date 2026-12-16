#include <string>
#include <set>
#include <span>
#include <vector>
#include "macro/core/SpinLock.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include "macro/ui/Ui.hpp"

namespace macro::ui {

// ------------------------------------------------------------------------------------------------- CSS values

namespace {

std::string_view Trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) { s.remove_prefix(1); }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) { s.remove_suffix(1); }
    return s;
}

std::vector<std::string_view> SplitSpaces(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) { ++i; }
        std::size_t j = i;
        int depth = 0; // keep rgb(1, 2, 3) together
        while (j < s.size() && (depth > 0 || !std::isspace(static_cast<unsigned char>(s[j])))) {
            depth += s[j] == '(' ? 1 : s[j] == ')' ? -1 : 0;
            ++j;
        }
        if (j > i) { out.push_back(s.substr(i, j - i)); }
        i = j;
    }
    return out;
}

bool ParseNumber(std::string_view s, float& out) {
    s = Trim(s);
    if (s.empty()) { return false; }
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc() && end == s.data() + s.size() && std::isfinite(out);
}

bool ParseLength(std::string_view s, Length& out) {
    s = Trim(s);
    if (s == "auto") { out = {}; return true; }
    float v = 0;
    if (s.ends_with("px") && ParseNumber(s.substr(0, s.size() - 2), v)) { out = Length::Px(v); return true; }
    if (s.ends_with("%") && ParseNumber(s.substr(0, s.size() - 1), v)) { out = Length::Percent(v); return true; }
    if (ParseNumber(s, v)) { out = Length::Px(v); return true; } // unitless = px (lenient)
    return false;
}

bool ParsePx(std::string_view s, float& out) {
    Length l;
    if (!ParseLength(s, l) || l.unit != Length::Unit::Px) { return false; }
    out = l.value;
    return true;
}

int Hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

bool ParseColor(std::string_view s, Color& out) {
    s = Trim(s);
    struct Named {
        std::string_view name;
        Color color;
    };
    static const Named kNamed[] = {{"transparent", {0, 0, 0, 0}}, {"white", {1, 1, 1, 1}}, {"black", {0, 0, 0, 1}}, {"red", {1, 0, 0, 1}},
                                   {"green", {0, 0.5f, 0, 1}},    {"blue", {0, 0, 1, 1}},  {"gray", {0.5f, 0.5f, 0.5f, 1}},
                                   {"grey", {0.5f, 0.5f, 0.5f, 1}}, {"yellow", {1, 1, 0, 1}}, {"orange", {1, 0.65f, 0, 1}}};
    for (const Named& n : kNamed) {
        if (s == n.name) { out = n.color; return true; }
    }
    if (s.starts_with('#')) {
        const std::string_view h = s.substr(1);
        int v[8] = {};
        for (std::size_t i = 0; i < h.size() && i < 8; ++i) {
            v[i] = Hex(h[i]);
            if (v[i] < 0) { return false; }
        }
        if (h.size() == 3 || h.size() == 4) {
            out = {v[0] / 15.0f, v[1] / 15.0f, v[2] / 15.0f, h.size() == 4 ? v[3] / 15.0f : 1.0f};
            return true;
        }
        if (h.size() == 6 || h.size() == 8) {
            out = {(v[0] * 16 + v[1]) / 255.0f, (v[2] * 16 + v[3]) / 255.0f, (v[4] * 16 + v[5]) / 255.0f, h.size() == 8 ? (v[6] * 16 + v[7]) / 255.0f : 1.0f};
            return true;
        }
        return false;
    }
    if ((s.starts_with("rgb(") || s.starts_with("rgba(")) && s.ends_with(")")) {
        std::string_view inner = s.substr(s.find('(') + 1);
        inner.remove_suffix(1);
        float c[4] = {0, 0, 0, 1};
        int count = 0;
        while (!inner.empty() && count < 4) {
            const std::size_t comma = inner.find(',');
            std::string_view part = Trim(inner.substr(0, comma));
            bool percent = part.ends_with('%');
            if (percent) { part.remove_suffix(1); }
            if (!ParseNumber(part, c[count])) { return false; }
            if (count < 3) { c[count] = percent ? c[count] / 100.0f : c[count] / 255.0f; }
            else if (percent) { c[count] /= 100.0f; }
            ++count;
            if (comma == std::string_view::npos) { break; }
            inner.remove_prefix(comma + 1);
        }
        if (count < 3) { return false; }
        out = {std::clamp(c[0], 0.0f, 1.0f), std::clamp(c[1], 0.0f, 1.0f), std::clamp(c[2], 0.0f, 1.0f), std::clamp(c[3], 0.0f, 1.0f)};
        return true;
    }
    return false;
}

bool ParseEdges(std::string_view s, Edges& out) {
    const auto parts = SplitSpaces(s);
    float v[4];
    if (parts.empty() || parts.size() > 4) { return false; }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (!ParsePx(parts[i], v[i])) { return false; }
    }
    switch (parts.size()) {
        case 1: out = {v[0], v[0], v[0], v[0]}; break;
        case 2: out = {v[0], v[1], v[0], v[1]}; break;
        case 3: out = {v[0], v[1], v[2], v[1]}; break;
        default: out = {v[0], v[1], v[2], v[3]}; break;
    }
    return true;
}

bool ParseAlign(std::string_view s, Align& out) {
    if (s == "stretch") { out = Align::Stretch; }
    else if (s == "flex-start" || s == "start") { out = Align::Start; }
    else if (s == "center") { out = Align::Center; }
    else if (s == "flex-end" || s == "end") { out = Align::End; }
    else if (s == "auto") { out = Align::Auto; }
    else { return false; }
    return true;
}

/// CSS properties seen but not supported (TakeUnsupportedCss): pages still work, as in a browser that does not know
/// them, but the UI says which ones once per page (coverage tests read it).
macro::SpinLock g_unsupportedMutex; // (std::mutex is missing on wasm)
std::set<std::string, std::less<>> g_unsupported, g_reported; // new since the last Take / reported already (once per run)
void NoteUnsupported(std::string_view property) {
    if (property.starts_with("--")) { return; } // custom properties are data, not features
    macro::LockGuard lock(g_unsupportedMutex);
    if (g_reported.find(property) == g_reported.end() && g_unsupported.size() < 512) { g_unsupported.emplace(property); }
}

/// One declaration ("padding: 8px 16px"). Unknown properties and bad values are ignored, as in a browser.
std::vector<std::string_view> SplitCommas(std::string_view s) { // top level only: "a(1, 2), b" -> 2 parts
    std::vector<std::string_view> out;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || (s[i] == ',' && depth == 0)) { out.push_back(Trim(s.substr(start, i - start))), start = i + 1; }
        else { depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0; }
    }
    return out;
}
/// "name(args)" -> args, or empty when s is not a call of name.
std::string_view Args(std::string_view s, std::string_view name) {
    if (!s.starts_with(name) || s.size() < name.size() + 2 || s[name.size()] != '(' || s.back() != ')') { return {}; }
    return s.substr(name.size() + 1, s.size() - name.size() - 2);
}
bool ParseAngle(std::string_view s, float& deg) {
    float v = 0;
    if (s.ends_with("deg") && ParseNumber(s.substr(0, s.size() - 3), v)) { deg = v; return true; }
    if (s.ends_with("turn") && ParseNumber(s.substr(0, s.size() - 4), v)) { deg = v * 360; return true; }
    if (s.ends_with("rad") && ParseNumber(s.substr(0, s.size() - 3), v)) { deg = v * 57.29578f; return true; }
    return false;
}
bool ParseBorderStyle(std::string_view s, BorderStyle& out, bool& none) {
    none = s == "none" || s == "hidden";
    if (s == "solid" || s == "groove" || s == "ridge" || s == "inset" || s == "outset") { out = BorderStyle::Solid; return true; } // (3D styles drawn solid)
    if (s == "dashed") { out = BorderStyle::Dashed; return true; }
    if (s == "dotted") { out = BorderStyle::Dotted; return true; }
    if (s == "double") { out = BorderStyle::Double; return true; }
    return none;
}
/// "1px solid #fff" in any order; false if a part is not understood.
bool ParseBorderShorthand(std::string_view value, float& width, Color& color, BorderStyle& style) {
    bool none = false;
    for (std::string_view part : SplitSpaces(value)) {
        bool partNone = false;
        if (ParsePx(part, width) || ParseBorderStyle(part, style, partNone) || ParseColor(part, color)) { none = none || partNone; continue; }
        if (part == "thin") { width = 1; } else if (part == "medium") { width = 3; } else if (part == "thick") { width = 5; } else { return false; }
    }
    if (none) { width = 0; }
    return true;
}
bool ParseShadows(std::string_view value, std::vector<Shadow>& out, bool box) {
    out.clear();
    if (value == "none") { return true; }
    for (std::string_view one : SplitCommas(value)) {
        Shadow s;
        float len[4];
        int n = 0;
        for (std::string_view part : SplitSpaces(one)) {
            if (part == "inset") { NoteUnsupported("box-shadow: inset"); return false; }
            if (n < 4 && ParsePx(part, len[n])) { ++n; }
            else if (!ParseColor(part, s.color)) { return false; }
        }
        if (n < 2 || (!box && n > 3)) { return false; }
        s.x = len[0], s.y = len[1], s.blur = n > 2 ? std::max(0.0f, len[2]) : 0.0f, s.spread = n > 3 ? len[3] : 0.0f;
        out.push_back(s);
    }
    return true;
}
bool ParseGradientStops(std::span<const std::string_view> parts, std::vector<std::pair<Color, float>>& stops) {
    for (std::string_view p : parts) {
        const auto bits = SplitSpaces(p);
        Color col;
        if (bits.empty() || !ParseColor(bits[0], col)) { return false; }
        float at = -1;
        if (bits.size() > 1) {
            Length l;
            if (!ParseLength(bits[1], l) || l.unit != Length::Unit::Percent) { return false; } // (stops in %)
            at = l.value / 100;
        }
        stops.push_back({col, at});
    }
    if (stops.size() < 2) { return false; }
    // missing positions: first 0, last 1, the rest evenly between their neighbours; then keep them increasing
    if (stops.front().second < 0) { stops.front().second = 0; }
    if (stops.back().second < 0) { stops.back().second = 1; }
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (stops[i].second >= 0) { continue; }
        std::size_t j = i;
        while (stops[j].second < 0) { ++j; }
        for (std::size_t k = i; k < j; ++k) { stops[k].second = stops[i - 1].second + (stops[j].second - stops[i - 1].second) * float(k - i + 1) / float(j - i + 1); }
    }
    for (std::size_t i = 1; i < stops.size(); ++i) { stops[i].second = std::max(stops[i].second, stops[i - 1].second); }
    return true;
}
bool ParseBackgroundLayer(std::string_view s, BackgroundLayer& layer) {
    if (std::string_view a = Args(s, "url"); !a.empty()) {
        a = Trim(a);
        if (a.size() >= 2 && (a.front() == '"' || a.front() == '\'') && a.back() == a.front()) { a = a.substr(1, a.size() - 2); }
        layer.kind = BackgroundLayer::Kind::Image, layer.url = std::string(a);
        return true;
    }
    const bool repeating = s.starts_with("repeating-");
    if (repeating) { return false; }
    std::string_view a = Args(s, "linear-gradient");
    std::vector<std::string_view> parts;
    if (!a.empty()) {
        layer.kind = BackgroundLayer::Kind::Linear;
        parts = SplitCommas(a);
        std::string_view first = parts[0];
        if (ParseAngle(first, layer.angle)) { parts.erase(parts.begin()); }
        else if (first.starts_with("to ")) {
            const bool top = first.find("top") != std::string_view::npos, bottom = first.find("bottom") != std::string_view::npos;
            const bool left = first.find("left") != std::string_view::npos, right = first.find("right") != std::string_view::npos;
            const float x = right ? 1.0f : left ? -1.0f : 0.0f, y = top ? 1.0f : bottom ? -1.0f : 0.0f; // (corners: 45 deg steps)
            layer.angle = std::atan2(x, y) * 57.29578f;
            parts.erase(parts.begin());
        }
    } else if (a = Args(s, "radial-gradient"); !a.empty()) {
        layer.kind = BackgroundLayer::Kind::Radial;
        parts = SplitCommas(a);
        const auto words = SplitSpaces(parts[0]);
        Color probe;
        if (!words.empty() && !ParseColor(words[0], probe)) { // shape / position
            for (std::size_t i = 0; i < words.size(); ++i) {
                if (words[i] == "circle") { layer.circle = true; }
                else if (words[i] == "at" && i + 1 < words.size()) {
                    auto frac = [](std::string_view w, float& out) {
                        Length l;
                        if (w == "left" || w == "top") { out = 0; } else if (w == "right" || w == "bottom") { out = 1; } else if (w == "center") { out = 0.5f; }
                        else if (ParseLength(w, l) && l.unit == Length::Unit::Percent) { out = l.value / 100; }
                    };
                    frac(words[i + 1], layer.at.x);
                    if (i + 2 < words.size()) { frac(words[i + 2], layer.at.y); } else { layer.at.y = 0.5f; }
                    break;
                }
            }
            parts.erase(parts.begin());
        }
    } else {
        return false;
    }
    return ParseGradientStops(parts, layer.stops);
}
/// filter: a colour matrix from brightness / contrast / grayscale / invert / opacity / saturate / sepia / hue-rotate.
bool ParseFilter(std::string_view value, std::array<float, 20>& m, bool& any) {
    m = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    any = false;
    if (value == "none") { return true; }
    auto mul = [&](const std::array<float, 20>& f) { // m = f * m
        std::array<float, 20> o{};
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 5; ++c) {
                float v = c == 4 ? f[r * 5 + 4] : 0.0f;
                for (int k = 0; k < 4; ++k) { v += f[r * 5 + k] * m[k * 5 + c]; }
                o[r * 5 + c] = v;
            }
        }
        m = o;
    };
    for (std::string_view fn : SplitSpaces(value)) {
        const std::size_t open = fn.find('(');
        if (open == std::string_view::npos || fn.back() != ')') { return false; }
        const std::string_view name = fn.substr(0, open), arg = Trim(fn.substr(open + 1, fn.size() - open - 2));
        if (name != "brightness" && name != "contrast" && name != "opacity" && name != "invert" && name != "grayscale" && name != "saturate" &&
            name != "sepia" && name != "hue-rotate") { NoteUnsupported("filter: " + std::string(name)); return false; } // blur, drop-shadow: offscreen passes
        float v = 1;
        if (name == "hue-rotate") { if (!ParseAngle(arg, v)) { return false; } }
        else if (arg.ends_with("%")) { if (!ParseNumber(arg.substr(0, arg.size() - 1), v)) { return false; } v /= 100; }
        else if (!arg.empty() && !ParseNumber(arg, v)) { return false; }
        const float lr = 0.2126f, lg = 0.7152f, lb = 0.0722f;
        if (name == "brightness") { mul({v, 0, 0, 0, 0, 0, v, 0, 0, 0, 0, 0, v, 0, 0, 0, 0, 0, 1, 0}); }
        else if (name == "contrast") { const float o = 0.5f - 0.5f * v; mul({v, 0, 0, 0, o, 0, v, 0, 0, o, 0, 0, v, 0, o, 0, 0, 0, 1, 0}); }
        else if (name == "opacity") { mul({1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, v, 0}); }
        else if (name == "invert") { const float a = 1 - 2 * v; mul({a, 0, 0, 0, v, 0, a, 0, 0, v, 0, 0, a, 0, v, 0, 0, 0, 1, 0}); }
        else if (name == "grayscale" || name == "saturate") {
            const float s = name == "saturate" ? v : 1 - std::min(v, 1.0f);
            mul({lr + (1 - lr) * s, lg - lg * s, lb - lb * s, 0, 0, lr - lr * s, lg + (1 - lg) * s, lb - lb * s, 0, 0,
                 lr - lr * s, lg - lg * s, lb + (1 - lb) * s, 0, 0, 0, 0, 0, 1, 0});
        }
        else if (name == "sepia") {
            const float a = std::min(v, 1.0f), b = 1 - a;
            mul({0.393f * a + b, 0.769f * a, 0.189f * a, 0, 0, 0.349f * a, 0.686f * a + b, 0.168f * a, 0, 0, 0.272f * a, 0.534f * a, 0.131f * a + b, 0, 0, 0, 0, 0, 1, 0});
        }
        else if (name == "hue-rotate") {
            const float c = std::cos(v / 57.29578f), s = std::sin(v / 57.29578f);
            mul({lr + c * (1 - lr) - s * lr, lg - c * lg - s * lg, lb - c * lb + s * (1 - lb), 0, 0,
                 lr - c * lr + s * 0.143f, lg + c * (1 - lg) + s * 0.140f, lb - c * lb - s * 0.283f, 0, 0,
                 lr - c * lr - s * (1 - lr), lg - c * lg + s * lg, lb + c * (1 - lb) + s * lb, 0, 0, 0, 0, 0, 1, 0});
        }
        any = true;
    }
    return true;
}

bool ParseTime(std::string_view s, float& seconds) {
    float v = 0;
    if (s.ends_with("ms") && ParseNumber(s.substr(0, s.size() - 2), v)) { seconds = v / 1000; return true; }
    if (s.ends_with("s") && ParseNumber(s.substr(0, s.size() - 1), v)) { seconds = v; return true; }
    return false;
}
bool ParseEasing(std::string_view s, Easing& e) {
    if (s == "linear") { e = {0, 0, 1, 1, 0}; return true; }
    if (s == "ease") { e = {}; return true; }
    if (s == "ease-in") { e = {0.42f, 0, 1, 1, 0}; return true; }
    if (s == "ease-out") { e = {0, 0, 0.58f, 1, 0}; return true; }
    if (s == "ease-in-out") { e = {0.42f, 0, 0.58f, 1, 0}; return true; }
    if (s == "step-start" || s == "step-end") { e = {0, 0, 1, 1, 1}; return true; }
    if (const std::string_view a = Args(s, "cubic-bezier"); !a.empty()) {
        const auto p = SplitCommas(a);
        float v[4];
        if (p.size() != 4) { return false; }
        for (int i = 0; i < 4; ++i) { if (!ParseNumber(p[i], v[i])) { return false; } }
        e = {std::clamp(v[0], 0.0f, 1.0f), v[1], std::clamp(v[2], 0.0f, 1.0f), v[3], 0};
        return true;
    }
    if (const std::string_view a = Args(s, "steps"); !a.empty()) {
        float n = 0;
        if (!ParseNumber(SplitCommas(a)[0], n) || n < 1) { return false; }
        e = {0, 0, 1, 1, int(n)};
        return true;
    }
    return false;
}
std::uint32_t PaintMask(std::string_view property) {
    if (property == "all") { return ~0u; }
    if (property == "opacity") { return kPaintOpacity; }
    if (property == "background" || property == "background-color") { return kPaintBackground; }
    if (property == "color") { return kPaintColor; }
    if (property.starts_with("border") && property.ends_with("color")) { return kPaintBorder; }
    if (property == "outline" || property == "outline-color") { return kPaintOutline; }
    if (property == "transform" || property == "translate" || property == "scale") { return kPaintTransform; }
    return 0;
}
bool ParseTracks(std::string_view value, std::vector<Track>& out) {
    out.clear();
    if (value == "none") { return true; }
    for (std::string_view p : SplitSpaces(value)) {
        if (const std::string_view a = Args(p, "repeat"); !a.empty()) {
            const std::size_t comma = a.find(',');
            float n = 0;
            std::vector<Track> inner;
            if (comma == std::string_view::npos || !ParseNumber(Trim(a.substr(0, comma)), n) || n < 1 || n > 64 || !ParseTracks(Trim(a.substr(comma + 1)), inner)) { return false; } // (auto-fill / auto-fit: no)
            for (int i = 0; i < int(n); ++i) { out.insert(out.end(), inner.begin(), inner.end()); }
            continue;
        }
        if (const std::string_view a = Args(p, "minmax"); !a.empty()) { // the max side (an fr max: fr)
            const auto mm = SplitCommas(a);
            std::vector<Track> one;
            if (mm.size() != 2 || !ParseTracks(mm[1], one) || one.size() != 1) { return false; }
            out.push_back(one[0]);
            continue;
        }
        Track t;
        float v = 0;
        Length l;
        if (p.ends_with("fr") && ParseNumber(p.substr(0, p.size() - 2), v) && v >= 0) { t = {Track::Kind::Fr, v}; }
        else if (p == "auto" || p == "min-content" || p == "max-content") { t = {Track::Kind::Auto, 0}; }
        else if (ParseLength(p, l) && !l.IsAuto()) { t = {l.unit == Length::Unit::Percent ? Track::Kind::Percent : Track::Kind::Px, l.value}; }
        else { return false; }
        out.push_back(t);
    }
    return true;
}
/// grid-column / grid-row: "2", "span 2", "1 / 3", "1 / span 2", "1 / -1", "auto".
bool ParseGridLine(std::string_view value, int& start, int& span) {
    const std::size_t slash = value.find('/');
    const std::string_view a = Trim(value.substr(0, slash)), b = slash == std::string_view::npos ? std::string_view() : Trim(value.substr(slash + 1));
    float n = 0;
    start = 0, span = 1;
    if (a.starts_with("span ")) { if (!ParseNumber(Trim(a.substr(5)), n) || n < 1) { return false; } span = int(n); return b.empty(); }
    if (a != "auto") { if (!ParseNumber(a, n) || n == 0) { return false; } start = int(n); }
    if (b.empty()) { return true; }
    if (b.starts_with("span ")) { if (!ParseNumber(Trim(b.substr(5)), n) || n < 1) { return false; } span = int(n); return true; }
    if (!ParseNumber(b, n) || n == 0) { return false; }
    const int end = int(n);
    if (start > 0 && end > start) { span = end - start; }
    else if (start > 0 && end < 0) { span = end; } // a negative span: up to that line from the end (SolveGrid)
    return true;
}

std::string FirstFamily(std::string_view list) {
    std::string_view f = Trim(list.substr(0, list.find(',')));
    if (f.size() >= 2 && (f.front() == '"' || f.front() == '\'') && f.back() == f.front()) { f = f.substr(1, f.size() - 2); }
    return std::string(f);
}
bool ParseWeight(std::string_view s, int& out) {
    float f = 0;
    if (s == "normal") { out = 400; return true; }
    if (s == "bold" || s == "bolder") { out = 700; return true; }
    if (s == "lighter") { out = 300; return true; }
    if (ParseNumber(s, f) && f >= 1 && f <= 1000) { out = int(f); return true; }
    return false;
}

void Apply(Style& st, std::string_view property, std::string_view value) {
    property = Trim(property), value = Trim(value);
    if (value.ends_with("!important")) { value = Trim(value.substr(0, value.size() - 10)); } // accepted, not ranked
    float f = 0;
    if (property == "overflow" || property == "overflow-y") {
        st.overflow = value == "hidden" || value == "clip" ? Overflow::Hidden : (value == "scroll" || value == "auto") ? Overflow::Scroll : Overflow::Visible;
    }
    else if (property == "overflow-x") { if (value == "hidden" || value == "clip" || value == "scroll" || value == "auto") { st.overflow = std::max(st.overflow, Overflow::Hidden); } } // (clips; no sideways scrolling)
    else if (property == "inset") { // 1-4 values like margin
        const auto p = SplitSpaces(value);
        Length v[4];
        bool ok = !p.empty() && p.size() <= 4;
        for (std::size_t i = 0; ok && i < p.size(); ++i) { ok = ParseLength(p[i], v[i]); }
        if (ok) {
            const std::size_t n = p.size();
            st.top = v[0], st.right = n > 1 ? v[1] : v[0], st.bottom = n > 2 ? v[2] : v[0], st.left = n > 3 ? v[3] : (n > 1 ? v[1] : v[0]);
        }
    }
    else if (property == "box-sizing") { st.contentBox = value == "content-box"; }
    else if (property == "order") { if (ParseNumber(value, f)) { st.order = int(f); } }
    else if (property == "z-index") { if (ParseNumber(value, f)) { st.zIndex = std::clamp(int(f), -100, 100); } else if (value == "auto") { st.zIndex = 0; } }
    else if (property == "visibility") { st.visible = value != "hidden" && value != "collapse"; }
    else if (property == "pointer-events") { st.pointerEvents = value != "none"; }
    else if (property == "user-select" || property == "-webkit-user-select") { st.userSelect = value != "none"; }
    else if (property == "cursor") { st.cursor = std::string(SplitSpaces(value).empty() ? value : SplitSpaces(value).back()); }
    else if (property == "caret-color") { if (value == "auto") { st.caretColor = {}; } else { ParseColor(value, st.caretColor); } }
    else if (property == "accent-color") { if (value == "auto") { st.accentColor = {}; } else { ParseColor(value, st.accentColor); } }
    else if (property == "appearance" || property == "-webkit-appearance" || property == "will-change") {} // (no native widget look to remove; no layers to promote)
    else if (property == "direction") { st.rtl = value == "rtl"; }
    else if (property == "aspect-ratio") { // "16 / 9", "1.5", "auto"
        const std::size_t slash = value.find('/');
        float a = 0, b = 1;
        if (value == "auto") { st.aspectRatio = 0; }
        else if (ParseNumber(slash == std::string_view::npos ? value : value.substr(0, slash), a) &&
                 (slash == std::string_view::npos || ParseNumber(value.substr(slash + 1), b)) && a > 0 && b > 0) { st.aspectRatio = a / b; }
    }
    else if (property == "row-gap") { ParsePx(value, st.rowGap); }
    else if (property == "column-gap") { ParsePx(value, st.columnGap); }
    else if (property == "place-items") { ParseAlign(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.alignItems); }
    else if (property == "align-content") {
        st.alignContentStretch = value == "normal" || value == "stretch";
        if (value == "center") { st.alignContent = Justify::Center; }
        else if (value == "flex-end" || value == "end") { st.alignContent = Justify::End; }
        else if (value == "space-between") { st.alignContent = Justify::SpaceBetween; }
        else if (value == "space-around") { st.alignContent = Justify::SpaceAround; }
        else if (value == "space-evenly") { st.alignContent = Justify::SpaceEvenly; }
        else { st.alignContent = Justify::Start; }
    }
    else if (property == "line-height") {
        if (value == "normal") { st.lineHeight = 0, st.lineHeightPx = 0; }
        else if (value.ends_with("%") && ParseNumber(value.substr(0, value.size() - 1), f) && f > 0) { st.lineHeight = f / 100, st.lineHeightPx = 0; }
        else if (value.ends_with("px") && ParsePx(value, f) && f > 0) { st.lineHeightPx = f; }
        else if (ParseNumber(value, f) && f > 0) { st.lineHeight = f, st.lineHeightPx = 0; }
    }
    else if (property == "letter-spacing") { if (value == "normal") { st.letterSpacing = 0; } else { ParsePx(value, st.letterSpacing); } }
    else if (property == "word-spacing") { if (value == "normal") { st.wordSpacing = 0; } else { ParsePx(value, st.wordSpacing); } }
    else if (property == "text-indent") { ParsePx(value, st.textIndent); }
    else if (property == "text-transform") {
        st.textTransform = value == "uppercase" ? TextTransform::Upper : value == "lowercase" ? TextTransform::Lower : value == "capitalize" ? TextTransform::Capitalize : TextTransform::None;
    }
    else if (property == "white-space") {
        st.whiteSpace = value == "nowrap" ? WhiteSpace::NoWrap : value == "pre" ? WhiteSpace::Pre : (value == "pre-wrap" || value == "break-spaces") ? WhiteSpace::PreWrap
                      : value == "pre-line" ? WhiteSpace::PreLine : WhiteSpace::Normal;
    }
    else if (property == "overflow-wrap" || property == "word-wrap") { st.breakWords = value == "anywhere" || value == "break-word"; }
    else if (property == "word-break") { st.breakWords = value == "break-all" || value == "break-word"; }
    else if (property == "text-overflow") { st.ellipsis = value == "ellipsis"; }
    else if (property == "text-decoration" || property == "text-decoration-line") {
        if (value == "none") { st.decoration = 0; }
        for (std::string_view part : SplitSpaces(value)) {
            if (part == "underline") { st.decoration |= kUnderline; }
            else if (part == "overline") { st.decoration |= kOverline; }
            else if (part == "line-through") { st.decoration |= kLineThrough; }
            else if (property == "text-decoration" && part != "none" && part != "solid") { ParseColor(part, st.decorationColor); }
        }
    }
    else if (property == "text-decoration-color") { ParseColor(value, st.decorationColor); }
    else if (property == "list-style" || property == "list-style-type") {
        for (std::string_view part : SplitSpaces(value)) {
            if (part == "none") { st.listStyle = ListStyle::None; }
            else if (part == "disc") { st.listStyle = ListStyle::Disc; }
            else if (part == "circle") { st.listStyle = ListStyle::Circle; }
            else if (part == "square") { st.listStyle = ListStyle::Square; }
            else if (part == "decimal") { st.listStyle = ListStyle::Decimal; }
        }
    }
    else if (property == "font-family") { st.fontFamily = FirstFamily(value); }
    else if (property == "font-weight") { ParseWeight(value, st.fontWeight); }
    else if (property == "font-style") { st.italic = value == "italic" || value.starts_with("oblique"); }
    else if (property == "font-variant") { if (value != "normal") { NoteUnsupported("font-variant: " + std::string(value)); } }
    else if (property == "font") { // [style] [variant] [weight] size[/line-height] family
        const auto parts = SplitSpaces(value);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const std::string_view p = parts[i];
            if (p == "italic" || p == "oblique") { st.italic = true; continue; }
            if (p == "normal") { continue; }
            if (p == "small-caps") { NoteUnsupported("font-variant: small-caps"); continue; }
            if (ParseWeight(p, st.fontWeight)) { continue; }
            const std::size_t slash = p.find('/');
            if (ParsePx(p.substr(0, slash), f) && f > 0) {
                st.fontSize = f;
                if (slash != std::string_view::npos) { Apply(st, "line-height", p.substr(slash + 1)); }
                const std::size_t rest = value.find(p) + p.size();
                st.fontFamily = FirstFamily(value.substr(rest));
                break;
            }
        }
    }
    else if (property == "position") { st.position = value == "absolute" ? Position::Absolute : Position::Static; }
    else if (property == "top") { ParseLength(value, st.top); }
    else if (property == "left") { ParseLength(value, st.left); }
    else if (property == "right") { ParseLength(value, st.right); }
    else if (property == "bottom") { ParseLength(value, st.bottom); }
    else if (property == "display") { st.display = value == "none" ? Display::None : (value == "grid" || value == "inline-grid") ? Display::Grid : Display::Flex; }
    else if (property == "grid-template-columns") { ParseTracks(value, st.gridColumns); }
    else if (property == "grid-template-rows") { ParseTracks(value, st.gridRows); }
    else if (property == "grid-column") { ParseGridLine(value, st.gridColumnStart, st.gridColumnSpan); }
    else if (property == "grid-row") { ParseGridLine(value, st.gridRowStart, st.gridRowSpan); }
    else if (property == "justify-items") { ParseAlign(value == "normal" ? std::string_view("stretch") : value, st.justifyItems); }
    else if (property == "justify-self") { ParseAlign(value, st.justifySelf); }
    else if (property == "transition") { // "opacity 0.3s ease, transform 0.2s": the first timing, the union of the properties
        st.transitionMask = 0;
        bool first = true;
        for (std::string_view one : SplitCommas(value)) {
            int times = 0;
            bool named = false;
            for (std::string_view part : SplitSpaces(one)) {
                float t = 0;
                Easing e;
                if (ParseTime(part, t)) { if (first) { (times++ == 0 ? st.transitionDuration : st.transitionDelay) = t; } }
                else if (ParseEasing(part, e)) { if (first) { st.transitionEasing = e; } }
                else { st.transitionMask |= PaintMask(part), named = true; }
            }
            if (!named) { st.transitionMask = ~0u; }
            first = false;
        }
        if (value == "none") { st.transitionDuration = 0; }
    }
    else if (property == "transition-duration") { ParseTime(SplitCommas(value)[0], st.transitionDuration); }
    else if (property == "transition-delay") { ParseTime(SplitCommas(value)[0], st.transitionDelay); }
    else if (property == "transition-timing-function") { ParseEasing(SplitCommas(value)[0], st.transitionEasing); }
    else if (property == "transition-property") { st.transitionMask = 0; for (std::string_view p : SplitCommas(value)) { st.transitionMask |= PaintMask(p); } }
    else if (property == "animation") { // name duration [easing] [delay] [count | infinite] [direction] [fill] [play-state]
        int times = 0;
        st.animationName.clear(), st.animationIterations = 1, st.animationAlternate = st.animationReverse = st.animationForwards = st.animationPaused = false;
        for (std::string_view part : SplitSpaces(SplitCommas(value)[0])) {
            float t = 0;
            Easing e;
            if (ParseTime(part, t)) { (times++ == 0 ? st.animationDuration : st.animationDelay) = t; }
            else if (ParseEasing(part, e)) { st.animationEasing = e; }
            else if (part == "infinite") { st.animationIterations = -1; }
            else if (ParseNumber(part, t) && t >= 0) { st.animationIterations = t; }
            else if (part == "alternate" || part == "alternate-reverse") { st.animationAlternate = true, st.animationReverse = part == "alternate-reverse"; }
            else if (part == "reverse") { st.animationReverse = true; }
            else if (part == "forwards" || part == "both") { st.animationForwards = true; }
            else if (part == "paused") { st.animationPaused = true; }
            else if (part != "normal" && part != "none" && part != "backwards" && part != "running") { st.animationName = std::string(part); }
        }
    }
    else if (property == "animation-name") { st.animationName = value == "none" ? std::string() : std::string(SplitCommas(value)[0]); }
    else if (property == "animation-duration") { ParseTime(SplitCommas(value)[0], st.animationDuration); }
    else if (property == "animation-delay") { ParseTime(SplitCommas(value)[0], st.animationDelay); }
    else if (property == "animation-timing-function") { ParseEasing(SplitCommas(value)[0], st.animationEasing); }
    else if (property == "animation-iteration-count") { float t = 0; if (value == "infinite") { st.animationIterations = -1; } else if (ParseNumber(value, t) && t >= 0) { st.animationIterations = t; } }
    else if (property == "animation-direction") { st.animationAlternate = value.starts_with("alternate"), st.animationReverse = value.ends_with("reverse"); }
    else if (property == "animation-fill-mode") { st.animationForwards = value == "forwards" || value == "both"; }
    else if (property == "animation-play-state") { st.animationPaused = value == "paused"; }
    else if (property == "flex-wrap") { st.wrap = value == "wrap" || value == "wrap-reverse"; }
    else if (property == "flex-direction") { st.direction = value.starts_with("row") ? Direction::Row : Direction::Column; st.reverse = value.ends_with("-reverse"); }
    else if (property == "justify-content") {
        if (value == "flex-start" || value == "start") { st.justify = Justify::Start; }
        else if (value == "center") { st.justify = Justify::Center; }
        else if (value == "flex-end" || value == "end") { st.justify = Justify::End; }
        else if (value == "space-between") { st.justify = Justify::SpaceBetween; }
        else if (value == "space-around") { st.justify = Justify::SpaceAround; }
        else if (value == "space-evenly") { st.justify = Justify::SpaceEvenly; }
    }
    else if (property == "align-items") { ParseAlign(value, st.alignItems); }
    else if (property == "align-self") { ParseAlign(value, st.alignSelf); }
    else if (property == "gap" || property == "grid-gap") { // "row column" or one for both
        const auto p = SplitSpaces(value);
        if (!p.empty() && ParsePx(p[0], st.rowGap)) { st.columnGap = st.rowGap; if (p.size() > 1) { ParsePx(p[1], st.columnGap); } }
    }
    else if (property == "margin") { ParseEdges(value, st.margin); }
    else if (property == "padding") { ParseEdges(value, st.padding); }
    else if (property == "margin-top") { ParsePx(value, st.margin.top); }
    else if (property == "margin-right") { ParsePx(value, st.margin.right); }
    else if (property == "margin-bottom") { ParsePx(value, st.margin.bottom); }
    else if (property == "margin-left") { ParsePx(value, st.margin.left); }
    else if (property == "padding-top") { ParsePx(value, st.padding.top); }
    else if (property == "padding-right") { ParsePx(value, st.padding.right); }
    else if (property == "padding-bottom") { ParsePx(value, st.padding.bottom); }
    else if (property == "padding-left") { ParsePx(value, st.padding.left); }
    else if (property == "width") { ParseLength(value, st.width); }
    else if (property == "height") { ParseLength(value, st.height); }
    else if (property == "min-width") { ParseLength(value, st.minWidth); }
    else if (property == "min-height") { ParseLength(value, st.minHeight); }
    else if (property == "max-width") { ParseLength(value, st.maxWidth); }
    else if (property == "max-height") { ParseLength(value, st.maxHeight); }
    else if (property == "flex-basis") { ParseLength(value, st.flexBasis); }
    else if (property == "flex-grow") { if (ParseNumber(value, f) && f >= 0) { st.grow = f; } }
    else if (property == "flex-shrink") { if (ParseNumber(value, f) && f >= 0) { st.shrink = f; } }
    else if (property == "flex") { // "1" | "none" | "auto" | "grow shrink basis"
        const auto parts = SplitSpaces(value);
        if (value == "none") { st.grow = 0, st.shrink = 0, st.flexBasis = {}; }
        else if (value == "auto") { st.grow = 1, st.shrink = 1, st.flexBasis = {}; }
        else if (!parts.empty() && ParseNumber(parts[0], f) && f >= 0) {
            st.grow = f, st.shrink = 1, st.flexBasis = Length::Px(0);
            if (parts.size() > 1 && ParseNumber(parts[1], f) && f >= 0) { st.shrink = f; }
            if (parts.size() > 2) { ParseLength(parts[2], st.flexBasis); }
        }
    }
    else if (property == "background-color") { ParseColor(value, st.background); }
    else if (property == "background") { // a colour and / or gradient / url layers (sizes, positions in the shorthand: no)
        const auto layers = SplitCommas(value);
        std::vector<BackgroundLayer> images;
        for (std::string_view l : layers) {
            Color col;
            BackgroundLayer layer;
            if (ParseColor(l, col)) { st.background = col; }
            else if (ParseBackgroundLayer(l, layer)) { images.push_back(std::move(layer)); }
            else if (l == "none") {}
            else {
                for (std::string_view part : SplitSpaces(l)) { // "url(x) no-repeat #123"
                    if (ParseColor(part, col)) { st.background = col; }
                    else if (ParseBackgroundLayer(part, layer)) { images.push_back(layer); }
                    else if (part.find("repeat") != std::string_view::npos) { Apply(st, "background-repeat", part); }
                }
            }
        }
        st.backgrounds = std::move(images);
    }
    else if (property == "color") { ParseColor(value, st.color); }
    else if (property == "border") { // "2px solid #fff": any order; "none"
        float w = st.border.top;
        Color col = st.borderColor[0];
        if (ParseBorderShorthand(value, w, col, st.borderStyle)) { st.border = {w, w, w, w}, st.borderColor = {col, col, col, col}; }
    }
    else if (property == "border-top" || property == "border-right" || property == "border-bottom" || property == "border-left") {
        const int side = property == "border-top" ? 0 : property == "border-right" ? 1 : property == "border-bottom" ? 2 : 3;
        float* widths[4] = {&st.border.top, &st.border.right, &st.border.bottom, &st.border.left};
        float w = *widths[side];
        Color col = st.borderColor[side];
        if (ParseBorderShorthand(value, w, col, st.borderStyle)) { *widths[side] = w, st.borderColor[side] = col; }
    }
    else if (property == "border-width") { ParseEdges(value, st.border); }
    else if (property == "border-top-width") { ParsePx(value, st.border.top); }
    else if (property == "border-right-width") { ParsePx(value, st.border.right); }
    else if (property == "border-bottom-width") { ParsePx(value, st.border.bottom); }
    else if (property == "border-left-width") { ParsePx(value, st.border.left); }
    else if (property == "border-style") {
        bool none = false;
        if (ParseBorderStyle(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.borderStyle, none) && none) { st.border = {}; }
    }
    else if (property == "border-color") { // 1-4 colours
        const auto p = SplitSpaces(value);
        Color c[4];
        bool ok = !p.empty() && p.size() <= 4;
        for (std::size_t i = 0; ok && i < p.size(); ++i) { ok = ParseColor(p[i], c[i]); }
        if (ok) {
            const std::size_t n = p.size();
            st.borderColor = {c[0], n > 1 ? c[1] : c[0], n > 2 ? c[2] : c[0], n > 3 ? c[3] : (n > 1 ? c[1] : c[0])};
        }
    }
    else if (property == "border-top-color") { ParseColor(value, st.borderColor[0]); }
    else if (property == "border-right-color") { ParseColor(value, st.borderColor[1]); }
    else if (property == "border-bottom-color") { ParseColor(value, st.borderColor[2]); }
    else if (property == "border-left-color") { ParseColor(value, st.borderColor[3]); }
    else if (property == "border-radius") { // 1-4 radii (tl tr br bl); "a / b" elliptical: the first set
        Edges e;
        if (ParseEdges(Trim(value.substr(0, value.find('/'))), e)) { st.radius = {e.top, e.right, e.bottom, e.left}; }
    }
    else if (property == "border-top-left-radius") { ParsePx(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[0]); }
    else if (property == "border-top-right-radius") { ParsePx(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[1]); }
    else if (property == "border-bottom-right-radius") { ParsePx(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[2]); }
    else if (property == "border-bottom-left-radius") { ParsePx(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[3]); }
    else if (property == "outline") { ParseBorderShorthand(value, st.outlineWidth, st.outlineColor, st.outlineStyle); }
    else if (property == "outline-width") { ParsePx(value, st.outlineWidth); }
    else if (property == "outline-color") { ParseColor(value, st.outlineColor); }
    else if (property == "outline-style") { bool none = false; if (ParseBorderStyle(value, st.outlineStyle, none) && none) { st.outlineWidth = 0; } }
    else if (property == "outline-offset") { ParsePx(value, st.outlineOffset); }
    else if (property == "box-shadow") { std::vector<Shadow> s; if (ParseShadows(value, s, true)) { st.boxShadows = std::move(s); } }
    else if (property == "text-shadow") { std::vector<Shadow> s; if (ParseShadows(value, s, false)) { st.textShadows = std::move(s); } }
    else if (property == "background-image") {
        std::vector<BackgroundLayer> layers;
        bool ok = true;
        if (value != "none") {
            for (std::string_view l : SplitCommas(value)) {
                BackgroundLayer layer;
                if (!(ok = ParseBackgroundLayer(l, layer))) { NoteUnsupported("background-image: " + std::string(l.substr(0, l.find('(')))); break; }
                layers.push_back(std::move(layer));
            }
        }
        if (ok) { st.backgrounds = std::move(layers); }
    }
    else if (property == "background-size") {
        const auto p = SplitSpaces(value);
        if (value == "cover") { st.backgroundSize = 1; }
        else if (value == "contain") { st.backgroundSize = 2; }
        else if (value == "auto") { st.backgroundSize = 0; }
        else if (!p.empty() && ParseLength(p[0], st.backgroundSizeX)) {
            st.backgroundSize = 3;
            if (p.size() < 2 || !ParseLength(p[1], st.backgroundSizeY)) { st.backgroundSizeY = {}; }
        }
    }
    else if (property == "background-position") {
        const auto p = SplitSpaces(value);
        auto frac = [](std::string_view w, float& out, bool vertical) {
            Length l;
            if (w == (vertical ? "top" : "left")) { out = 0; } else if (w == (vertical ? "bottom" : "right")) { out = 1; } else if (w == "center") { out = 0.5f; }
            else if (ParseLength(w, l) && l.unit == Length::Unit::Percent) { out = l.value / 100; }
        };
        if (p.size() == 1 && (p[0] == "top" || p[0] == "bottom")) { st.backgroundPosition = {0.5f, 0}, frac(p[0], st.backgroundPosition.y, true); }
        else if (!p.empty()) {
            st.backgroundPosition = {0.5f, 0.5f};
            frac(p[0], st.backgroundPosition.x, false);
            if (p.size() > 1) { frac(p[1], st.backgroundPosition.y, true); }
        }
    }
    else if (property == "background-repeat") {
        st.repeatX = value == "repeat" || value == "repeat-x" || value == "round" || value == "space";
        st.repeatY = value == "repeat" || value == "repeat-y" || value == "round" || value == "space";
    }
    else if (property == "filter") { ParseFilter(value, st.filter, st.hasFilter); }
    else if (property == "clip-path") {
        if (value == "none") { st.hasClip = false; }
        else if (const std::string_view a = Args(value, "inset"); !a.empty() && ParseEdges(Trim(a.substr(0, a.find(" round"))), st.clipInset)) { st.hasClip = true; }
        else { NoteUnsupported("clip-path: " + std::string(value.substr(0, value.find('(')))); }
    }
    else if (property == "transform") {
        st.translate = {}, st.scale = {1, 1};
        if (value != "none") {
            for (std::string_view fn : SplitSpaces(value)) {
                const std::size_t open = fn.find('(');
                if (open == std::string_view::npos || fn.back() != ')') { break; }
                const std::string_view name = fn.substr(0, open);
                const auto args = SplitCommas(fn.substr(open + 1, fn.size() - open - 2));
                float a = 0, b = 0;
                if ((name == "translate" || name == "translateX") && ParsePx(args[0], a)) { st.translate.x += a; if (args.size() > 1 && ParsePx(args[1], b)) { st.translate.y += b; } }
                else if (name == "translateY" && ParsePx(args[0], a)) { st.translate.y += a; }
                else if (name == "scale" && ParseNumber(args[0], a)) { st.scale.x *= a, st.scale.y *= args.size() > 1 && ParseNumber(args[1], b) ? b : a; }
                else if (name == "scaleX" && ParseNumber(args[0], a)) { st.scale.x *= a; }
                else if (name == "scaleY" && ParseNumber(args[0], a)) { st.scale.y *= a; }
                else { NoteUnsupported("transform: " + std::string(name)); } // rotate / skew / matrix / 3D: no rotated text or clips yet
            }
        }
    }
    else if (property == "transform-origin") {
        const auto p = SplitSpaces(value);
        auto one = [](std::string_view w, Length& out, bool vertical) {
            if (w == (vertical ? "top" : "left")) { out = Length::Percent(0); } else if (w == (vertical ? "bottom" : "right")) { out = Length::Percent(100); }
            else if (w == "center") { out = Length::Percent(50); } else { ParseLength(w, out); }
        };
        if (!p.empty()) { one(p[0], st.originX, false), st.originY = Length::Percent(50); }
        if (p.size() > 1) { one(p[1], st.originY, true); }
    }
    else if (property == "font-size") { if (ParsePx(value, f) && f > 0) { st.fontSize = f; } }
    else if (property == "text-align") { st.textAlign = value == "center" ? TextAlign::Center : (value == "right" || value == "end") ? TextAlign::End : TextAlign::Start; }
    else if (property == "opacity") { if (ParseNumber(value, f)) { st.opacity = std::clamp(f, 0.0f, 1.0f); } }
    else { NoteUnsupported(property); }
}

void ApplyDeclarations(Style& st, std::string_view block) {
    while (!block.empty()) {
        const std::size_t semi = block.find(';');
        const std::string_view decl = block.substr(0, semi);
        if (const std::size_t colon = decl.find(':'); colon != std::string_view::npos) { Apply(st, decl.substr(0, colon), decl.substr(colon + 1)); }
        if (semi == std::string_view::npos) { break; }
        block.remove_prefix(semi + 1);
    }
}

/// Specificity of one complex selector: (ids, classes + pseudo-classes, tags) packed in one number.
int Specificity(std::string_view sel) {
    int ids = 0, classes = 0, tags = 0;
    bool start = true;
    for (std::size_t i = 0; i < sel.size(); ++i) {
        const char c = sel[i];
        if (c == '#') { ++ids; }
        else if (c == '.' || c == ':') { ++classes; }
        else if (c == ' ' || c == '>') { start = true; continue; }
        else if (start && c != '*') { ++tags; }
        start = false;
        while (i + 1 < sel.size() && sel[i + 1] != '.' && sel[i + 1] != '#' && sel[i + 1] != ':' && sel[i + 1] != ' ') { ++i; }
    }
    return ids * 10000 + classes * 100 + tags;
}

/// Defaults per tag (the user-agent style sheet).
Style TagDefaults(std::string_view tag) {
    Style st;
    if (tag == "h1") { st.fontSize = 72; }
    else if (tag == "h2") { st.fontSize = 52; }
    else if (tag == "h3") { st.fontSize = 40; }
    else if (tag == "small") { st.fontSize = 24; }
    else if (tag == "button") { st.padding = {12, 24, 12, 24}; st.textAlign = TextAlign::Center; }
    else if (tag == "row" || tag == "span") { st.direction = Direction::Row; }
    else if (tag == "ul" || tag == "ol") { st.padding.left = 48; }
    else if (tag == "b" || tag == "strong") { st.fontWeight = 700; }
    else if (tag == "i" || tag == "em") { st.italic = true; }
    else if (tag == "u") { st.decoration = kUnderline; }
    else if (tag == "input" || tag == "textarea") {
        st.padding = {8, 12, 8, 12};
        st.border = {2, 2, 2, 2};
        st.background = Color{1, 1, 1, 0.08f};
        st.borderColor.fill(Color{1, 1, 1, 0.35f});
    }
    return st;
}

} // namespace



// ------------------------------------------------------------------------------------------------- tree

Document::Document() {
    Node root;
    root.tag = "root";
    m_nodes.push_back(std::move(root));
}

NodeId Document::Add(NodeId parent, std::string tag, std::string text) {
    Node n;
    n.tag = std::move(tag);
    n.text = std::move(text);
    n.parent = parent;
    n.focusable = n.tag == "button" || n.tag == "input" || n.tag == "textarea";
    if (n.tag == "input" || n.tag == "textarea") {
        n.edit = std::make_shared<TextEdit>();
        n.edit->multiline = n.tag == "textarea";
        if (n.edit->multiline) { n.rows = 3; }
    }
    const NodeId id = static_cast<NodeId>(m_nodes.size());
    m_nodes.push_back(std::move(n));
    m_nodes[parent].children.push_back(id);
    return id;
}

NodeId Document::FindById(std::string_view id) const {
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        if (m_nodes[i].id == id) { return static_cast<NodeId>(i); }
    }
    return kNoNode;
}

// ------------------------------------------------------------------------------------------------- cascade

void Document::AddStyleSheet(std::string_view css) {
    // strip comments
    std::string text;
    for (std::size_t i = 0; i < css.size(); ++i) {
        if (css[i] == '/' && i + 1 < css.size() && css[i + 1] == '*') {
            const std::size_t end = css.find("*/", i + 2);
            if (end == std::string_view::npos) { break; }
            i = end + 1;
            continue;
        }
        text += css[i];
    }
    // The block that starts at `open` ('{'), with nested braces: returns the index of its '}' (npos if unclosed).
    auto matching = [](std::string_view t, std::size_t open) {
        int depth = 0;
        for (std::size_t i = open; i < t.size(); ++i) {
            depth += t[i] == '{' ? 1 : t[i] == '}' ? -1 : 0;
            if (depth == 0) { return i; }
        }
        return std::string_view::npos;
    };
    std::function<void(std::string_view, const Rule&)> parse = [&](std::string_view rest, const Rule& media) {
        while (true) {
            const std::size_t open = rest.find('{');
            if (open == std::string_view::npos) { break; }
            const std::string_view head = Trim(rest.substr(0, open));
            if (head.starts_with("@")) {
                const std::size_t close = matching(rest, open);
                if (close == std::string_view::npos) { break; }
                const std::string_view inner = rest.substr(open + 1, close - open - 1);
                if (head.starts_with("@keyframes ") || head.starts_with("@-webkit-keyframes ")) {
                    std::vector<std::pair<float, std::string>> frames;
                    std::string_view k = inner;
                    while (true) {
                        const std::size_t o = k.find('{'), c = k.find('}');
                        if (o == std::string_view::npos || c == std::string_view::npos || c < o) { break; }
                        for (std::string_view sel : SplitCommas(k.substr(0, o))) {
                            float pct = 0;
                            if (sel == "from") { pct = 0; } else if (sel == "to") { pct = 100; }
                            else if (!sel.ends_with("%") || !ParseNumber(sel.substr(0, sel.size() - 1), pct)) { continue; }
                            frames.push_back({std::clamp(pct / 100, 0.0f, 1.0f), std::string(k.substr(o + 1, c - o - 1))});
                        }
                        k.remove_prefix(c + 1);
                    }
                    std::stable_sort(frames.begin(), frames.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
                    const std::string name(Trim(head.substr(head.find(' '))));
                    std::erase_if(m_keyframes, [&](const auto& kf) { return kf.first == name; });
                    m_keyframes.push_back({name, std::move(frames)});
                } else if (head.starts_with("@media")) { // screen / all + (min|max)-(width|height): px; other media types never apply
                    Rule limits = media;
                    bool applies = head.find("print") == std::string_view::npos && head.find("speech") == std::string_view::npos;
                    for (std::size_t at = head.find('('); applies && at != std::string_view::npos; at = head.find('(', at + 1)) {
                        const std::size_t end = head.find(')', at);
                        const std::string_view cond = head.substr(at + 1, end == std::string_view::npos ? std::string_view::npos : end - at - 1);
                        const std::size_t colon = cond.find(':');
                        float v = 0;
                        if (colon == std::string_view::npos || !ParsePx(Trim(cond.substr(colon + 1)), v)) { NoteUnsupported("@media (" + std::string(cond) + ")"); applies = false; break; }
                        const std::string_view feature = Trim(cond.substr(0, colon));
                        if (feature == "min-width") { limits.minWidth = std::max(limits.minWidth, v); }
                        else if (feature == "max-width") { limits.maxWidth = limits.maxWidth < 0 ? v : std::min(limits.maxWidth, v); }
                        else if (feature == "min-height") { limits.minHeight = std::max(limits.minHeight, v); }
                        else if (feature == "max-height") { limits.maxHeight = limits.maxHeight < 0 ? v : std::min(limits.maxHeight, v); }
                        else { NoteUnsupported("@media (" + std::string(feature) + ")"); applies = false; }
                    }
                    if (applies) { parse(inner, limits); }
                } else {
                    NoteUnsupported(std::string(head.substr(0, head.find(' '))));
                }
                rest.remove_prefix(close + 1);
                continue;
            }
            const std::size_t close = rest.find('}', open);
            if (close == std::string_view::npos) { break; }
            const std::string_view selectors = rest.substr(0, open), block = rest.substr(open + 1, close - open - 1);
            std::string_view list = selectors;
            while (!list.empty()) {
                const std::size_t comma = list.find(',');
                std::string sel(Trim(list.substr(0, comma)));
                // normalise "a > b" -> "a>b" and runs of spaces -> one
                std::string norm;
                for (char c : sel) {
                    if (std::isspace(static_cast<unsigned char>(c))) {
                        if (!norm.empty() && norm.back() != ' ' && norm.back() != '>') { norm += ' '; }
                    } else if (c == '>') {
                        if (!norm.empty() && norm.back() == ' ') { norm.back() = '>'; } else { norm += '>'; }
                    } else {
                        norm += c;
                    }
                }
                if (!norm.empty()) {
                    Rule rule = media;
                    rule.selector = norm, rule.declarations = std::string(block), rule.specificity = Specificity(norm), rule.order = static_cast<int>(m_rules.size());
                    m_rules.push_back(std::move(rule));
                }
                if (comma == std::string_view::npos) { break; }
                list.remove_prefix(comma + 1);
            }
            rest.remove_prefix(close + 1);
        }
    };
    parse(text, Rule{});
    std::stable_sort(m_rules.begin(), m_rules.end(), [](const Rule& a, const Rule& b) {
        return a.specificity != b.specificity ? a.specificity < b.specificity : a.order < b.order;
    });
}

namespace {

/// One compound selector ("button.primary:hover") against one node.
bool MatchCompound(const Node& n, std::string_view c) {
    std::size_t i = 0;
    // tag
    std::size_t end = c.find_first_of(".#:");
    const std::string_view tag = c.substr(0, end);
    if (!tag.empty() && tag != "*" && tag != n.tag) { return false; }
    i = end == std::string_view::npos ? c.size() : end;
    while (i < c.size()) {
        const char kind = c[i];
        std::size_t next = c.find_first_of(".#:", i + 1);
        if (next == std::string_view::npos) { next = c.size(); }
        const std::string_view name = c.substr(i + 1, next - i - 1);
        if (kind == '.') {
            if (std::find(n.classes.begin(), n.classes.end(), name) == n.classes.end()) { return false; }
        } else if (kind == '#') {
            if (n.id != name) { return false; }
        } else if (kind == ':') {
            if (name == "hover" ? !n.hovered : name == "focus" ? !n.focused : name == "active" ? !n.pressed : true) { return false; }
        }
        i = next;
    }
    return true;
}

} // namespace

bool Document::Matches(const Node& node, std::string_view selector) const {
    // Split at combinators from the right: the last compound must match the node, earlier ones ancestors
    // (' ' any ancestor, '>' the parent).
    std::size_t cut = selector.find_last_of(" >");
    const std::string_view last = cut == std::string_view::npos ? selector : selector.substr(cut + 1);
    if (!MatchCompound(node, last)) { return false; }
    if (cut == std::string_view::npos) { return true; }
    const char combinator = selector[cut];
    const std::string_view before = selector.substr(0, cut);
    NodeId p = node.parent;
    while (p != kNoNode) {
        if (Matches(m_nodes[p], before)) { return true; }
        if (combinator == '>') { return false; }
        p = m_nodes[p].parent;
    }
    return false;
}

float Easing::operator()(float t) const {
    t = std::clamp(t, 0.0f, 1.0f);
    if (steps > 0) { return std::min(1.0f, std::floor(t * float(steps)) / float(steps)); } // (jump-end)
    if (x1 == y1 && x2 == y2) { return t; } // linear
    // x(u) = t by Newton then bisection, y(u)
    auto bez = [](float a, float b, float u) { const float v = 1 - u; return 3 * v * v * u * a + 3 * v * u * u * b + u * u * u; };
    float u = t;
    for (int i = 0; i < 8; ++i) {
        const float x = bez(x1, x2, u) - t;
        const float v = 1 - u, dx = 3 * v * v * x1 + 6 * v * u * (x2 - x1) + 3 * u * u * (1 - x2);
        if (std::fabs(x) < 1e-5f) { break; }
        if (std::fabs(dx) < 1e-6f) { break; }
        u = std::clamp(u - x / dx, 0.0f, 1.0f);
    }
    return bez(y1, y2, u);
}

namespace {
PaintProps PaintOf(const Style& s) { return {s.opacity, s.background, s.color, s.outlineColor, s.borderColor, s.translate, s.scale}; }
void PaintTo(const PaintProps& p, Style& s) {
    s.opacity = p.opacity, s.background = p.background, s.color = p.color, s.outlineColor = p.outline, s.borderColor = p.border, s.translate = p.translate, s.scale = p.scale;
}
Color Mix(Color a, Color b, float f) { return {a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f, a.a + (b.a - a.a) * f}; }
bool Same(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
bool Same(const PaintProps& a, const PaintProps& b) {
    bool same = a.opacity == b.opacity && Same(a.background, b.background) && Same(a.color, b.color) && Same(a.outline, b.outline) &&
                a.translate.x == b.translate.x && a.translate.y == b.translate.y && a.scale.x == b.scale.x && a.scale.y == b.scale.y;
    for (int i = 0; i < 4 && same; ++i) { same = Same(a.border[i], b.border[i]); }
    return same;
}
/// a -> b by f for the properties in mask (others: b).
PaintProps Mix(const PaintProps& a, const PaintProps& b, float f, std::uint32_t mask) {
    PaintProps o = b;
    if (mask & kPaintOpacity) { o.opacity = a.opacity + (b.opacity - a.opacity) * f; }
    if (mask & kPaintBackground) { o.background = Mix(a.background, b.background, f); }
    if (mask & kPaintColor) { o.color = Mix(a.color, b.color, f); }
    if (mask & kPaintOutline) { o.outline = Mix(a.outline, b.outline, f); }
    if (mask & kPaintBorder) { for (int i = 0; i < 4; ++i) { o.border[i] = Mix(a.border[i], b.border[i], f); } }
    if (mask & kPaintTransform) { o.translate = a.translate + (b.translate - a.translate) * f, o.scale = a.scale + (b.scale - a.scale) * f; }
    return o;
}
std::uint32_t DeclaredMask(std::string_view block) { // the PaintBits a declaration block sets
    std::uint32_t m = 0;
    while (!block.empty()) {
        const std::size_t semi = block.find(';'), colon = block.find(':');
        if (colon != std::string_view::npos && colon < semi) { m |= PaintMask(Trim(block.substr(0, colon))); }
        if (semi == std::string_view::npos) { break; }
        block.remove_prefix(semi + 1);
    }
    return m;
}
} // namespace

/// Transitions (from what was shown to the new computed values) and @keyframes animations of the paint properties.
void Document::Animate(Node& n, Style& st) {
    if (!n.anim && st.transitionDuration <= 0 && st.animationName.empty()) { return; }
    if (!n.anim) { n.anim = std::make_shared<Node::Animated>(); }
    Node::Animated& a = *n.anim;
    const PaintProps target = PaintOf(st);
    if (!a.has) { a.target = a.shown = target, a.has = true; }
    else if (!Same(target, a.target)) {
        if (st.transitionDuration > 0 || st.transitionDelay > 0) { a.from = a.shown, a.transitionStart = m_time, a.mask = st.transitionMask; }
        else { a.transitionStart = -1; }
        a.target = target;
    }
    PaintProps shown = a.target;
    if (a.transitionStart >= 0) {
        const float dur = std::max(st.transitionDuration, 1e-4f), f = float((m_time - a.transitionStart - st.transitionDelay) / dur);
        shown = Mix(a.from, a.target, st.transitionEasing(std::max(f, 0.0f)), a.mask);
        if (f >= 1) { a.transitionStart = -1; }
    }
    a.shown = shown;
    const double last = a.lastTime;
    a.lastTime = m_time;
    // animation on top of the transitioned values
    if (st.animationName.empty()) { a.name.clear(); }
    else {
        if (a.name != st.animationName) { a.name = st.animationName, a.animationStart = m_time; }
        if (st.animationPaused) { a.animationStart += m_time - last; } // paused: the animation's clock stands still
        const auto kf = std::find_if(m_keyframes.begin(), m_keyframes.end(), [&](const auto& k) { return k.first == st.animationName; });
        const double t = m_time - a.animationStart - st.animationDelay;
        if (kf != m_keyframes.end() && !kf->second.empty() && st.animationDuration > 0 && t >= 0) {
            double cycles = t / st.animationDuration;
            const bool finished = st.animationIterations >= 0 && cycles >= st.animationIterations;
            if (!finished || st.animationForwards) {
                if (finished) { cycles = std::max(0.0, double(st.animationIterations) - 1e-6); }
                const int k = int(cycles);
                float f = float(cycles - k);
                if (finished && st.animationIterations == std::floor(st.animationIterations)) { f = 1; }
                if (st.animationReverse != (st.animationAlternate && (k & 1))) { f = 1 - f; }
                // keyframes, with the computed values as the implicit 0 % / 100 %
                std::vector<std::pair<float, const std::string*>> frames;
                const std::string empty;
                if (kf->second.front().first > 0) { frames.push_back({0.0f, &empty}); }
                for (const auto& [at, decl] : kf->second) { frames.push_back({at, &decl}); }
                if (kf->second.back().first < 1) { frames.push_back({1.0f, &empty}); }
                std::size_t i = 1;
                while (i + 1 < frames.size() && frames[i].first < f) { ++i; }
                const auto& [t0, d0] = frames[i - 1];
                const auto& [t1, d1] = frames[i];
                Style s0 = st, s1 = st;
                ApplyDeclarations(s0, *d0), ApplyDeclarations(s1, *d1);
                const float local = t1 > t0 ? (f - t0) / (t1 - t0) : 1.0f;
                std::uint32_t mask = 0;
                for (const auto& [at, decl] : kf->second) { mask |= DeclaredMask(decl); }
                const PaintProps animated = Mix(PaintOf(s0), PaintOf(s1), st.animationEasing(local), ~0u);
                shown = Mix(shown, animated, 1.0f, mask); // (only the animated properties replace the shown ones)
            }
        }
    }
    PaintTo(shown, st);
}

/// True while a transition or animation is running (the host should keep laying out / drawing every frame).
bool Document::Animating() const {
    for (const Node& n : m_nodes) {
        if (n.anim && (n.anim->transitionStart >= 0 || !n.anim->name.empty())) { return true; }
    }
    return false;
}

void Document::ComputeStyles() {
    // Tree order guarantees parents before children (Add appends), so inheritance is one pass.
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        Node& n = m_nodes[i];
        Style st = TagDefaults(n.tag);
        if (n.parent != kNoNode) { // inherited properties
            const Style& ps = m_nodes[n.parent].style;
            st.color = ps.color;
            st.textAlign = (n.tag == "button") ? st.textAlign : ps.textAlign;
            if (n.tag != "h1" && n.tag != "h2" && n.tag != "h3" && n.tag != "small") { st.fontSize = ps.fontSize; }
            st.lineHeight = ps.lineHeight, st.lineHeightPx = ps.lineHeightPx;
            st.letterSpacing = ps.letterSpacing, st.wordSpacing = ps.wordSpacing, st.textIndent = ps.textIndent;
            st.whiteSpace = ps.whiteSpace, st.textTransform = ps.textTransform, st.breakWords = ps.breakWords;
            st.decoration |= ps.decoration, st.decorationColor = ps.decorationColor.a > 0 ? ps.decorationColor : st.decorationColor;
            st.fontFamily = ps.fontFamily, st.listStyle = ps.listStyle, st.rtl = ps.rtl, st.visible = ps.visible, st.pointerEvents = ps.pointerEvents;
            if (st.fontWeight == 400) { st.fontWeight = ps.fontWeight; }
            st.italic = st.italic || ps.italic;
            st.textShadows = ps.textShadows;
            st.caretColor = ps.caretColor, st.accentColor = ps.accentColor, st.cursor = ps.cursor;
            if (n.tag == "ol") { st.listStyle = ListStyle::Decimal; }
        } else if (n.tag == "ol") { st.listStyle = ListStyle::Decimal; }
        for (const Rule& r : m_rules) {
            if ((r.minWidth >= 0 && m_viewport.x < r.minWidth) || (r.maxWidth >= 0 && m_viewport.x > r.maxWidth) ||
                (r.minHeight >= 0 && m_viewport.y < r.minHeight) || (r.maxHeight >= 0 && m_viewport.y > r.maxHeight)) { continue; } // @media
            if (Matches(n, r.selector)) { ApplyDeclarations(st, r.declarations); }
        }
        ApplyDeclarations(st, n.inlineStyle);
        if (st.contentBox) { // px sizes are of the content box: grow them by the frame
            const float fx = st.padding.Horizontal() + st.border.Horizontal(), fy = st.padding.Vertical() + st.border.Vertical();
            for (Length* l : {&st.width, &st.minWidth, &st.maxWidth}) { if (l->unit == Length::Unit::Px) { l->value += fx; } }
            for (Length* l : {&st.height, &st.minHeight, &st.maxHeight}) { if (l->unit == Length::Unit::Px) { l->value += fy; } }
        }
        Animate(n, st);
        n.style = st;
    }
}

// ------------------------------------------------------------------------------------------------- layout

namespace {

std::size_t NextCodepoint(std::string_view s, std::size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) { ++i; }
    return i;
}

std::string Transformed(std::string_view text, TextTransform t) {
    std::string out(text);
    bool wordStart = true;
    for (char& c : out) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (t == TextTransform::Upper || (t == TextTransform::Capitalize && wordStart && letter)) { if (c >= 'a' && c <= 'z') { c = char(c - 32); } }
        else if (t == TextTransform::Lower) { if (c >= 'A' && c <= 'Z') { c = char(c + 32); } }
        wordStart = c == ' ' || c == '\n' || c == '-';
    }
    return out;
}

/// Lines of `text` at most maxWidth wide (< 0: no limit). Newlines always break. Collapsing modes squeeze runs of
/// spaces to one; pre modes keep them; breakWords splits a word wider than the line; indent shortens the first line.
std::vector<std::string> Wrap(std::string_view text, float maxWidth, const std::function<float(std::string_view)>& width, WhiteSpace ws, bool breakWords, float indent) {
    const bool collapse = ws == WhiteSpace::Normal || ws == WhiteSpace::NoWrap || ws == WhiteSpace::PreLine;
    if (ws == WhiteSpace::NoWrap || ws == WhiteSpace::Pre) { maxWidth = -1; }
    std::vector<std::string> lines;
    std::size_t start = 0;
    auto avail = [&] { return maxWidth - (lines.empty() ? indent : 0.0f); };
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::string_view para = text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        std::string line;
        std::size_t i = 0;
        while (i < para.size()) {
            std::size_t j = i;
            while (j < para.size() && para[j] == ' ') { ++j; }
            const std::string_view spaces = para.substr(i, j - i);
            std::size_t k = j;
            while (k < para.size() && para[k] != ' ') { ++k; }
            const std::string_view word = para.substr(j, k - j);
            if (word.empty() && collapse) { break; } // trailing spaces
            const std::string sep = collapse ? (line.empty() || spaces.empty() ? std::string() : std::string(" ")) : std::string(spaces);
            std::string candidate = line + sep + std::string(word);
            if (!line.empty() && maxWidth > 0 && width(candidate) > avail() + 0.01f) {
                lines.push_back(std::move(line));
                line = std::string(word);
            } else {
                line = std::move(candidate);
            }
            while (breakWords && maxWidth > 0 && width(line) > avail() + 0.01f) { // a word longer than the line: split it
                std::size_t cut = NextCodepoint(line, 0);
                for (std::size_t c = cut; c < line.size(); c = NextCodepoint(line, c)) {
                    if (width(std::string_view(line).substr(0, NextCodepoint(line, c))) > avail() + 0.01f) { break; }
                    cut = NextCodepoint(line, c);
                }
                if (cut >= line.size()) { break; }
                lines.push_back(line.substr(0, cut));
                line.erase(0, cut);
            }
            i = k;
        }
        lines.push_back(std::move(line));
        if (nl == std::string_view::npos) { break; }
        start = nl + 1;
    }
    return lines;
}

float Clamp(float v, const Length& mn, const Length& mx, float parent) {
    if (!mx.IsAuto()) { v = std::min(v, mx.Resolve(parent, v)); }
    if (!mn.IsAuto()) { v = std::max(v, mn.Resolve(parent, v)); }
    return std::max(v, 0.0f);
}

} // namespace

float Document::TextWidth(const Style& st, std::string_view text, const TextMeasure& measure) const {
    const Font* font = NodeFont(st);
    float w = measure.Width(text, st.fontSize, font);
    if (st.letterSpacing != 0 || st.wordSpacing != 0) {
        for (std::size_t i = 0; i < text.size(); i = NextCodepoint(text, i)) { w += st.letterSpacing + (text[i] == ' ' ? st.wordSpacing : 0.0f); }
    }
    if (st.fontWeight >= 600 && !font && !text.empty()) { w += std::max(1.0f, st.fontSize / 24); } // faux bold
    return w;
}

std::vector<std::string> Document::WrapText(const Style& st, std::string_view text, float maxWidth, const TextMeasure& measure) const {
    const std::string t = st.textTransform == TextTransform::None ? std::string(text) : Transformed(text, st.textTransform);
    return Wrap(t, maxWidth, [&](std::string_view s) { return TextWidth(st, s, measure); }, st.whiteSpace, st.breakWords, st.textIndent);
}

Document::GridSolution Document::SolveGrid(NodeId id, const std::vector<NodeId>& kids, float width, float height, const TextMeasure& measure) {
    const Style& st = m_nodes[id].style;
    GridSolution out;
    int nCols = std::max<int>(1, int(st.gridColumns.size()));
    for (NodeId k : kids) { // explicit positions beyond the template add (auto) columns
        const Style& cs = m_nodes[k].style;
        if (cs.gridColumnStart > 0 && cs.gridColumnSpan > 0) { nCols = std::max(nCols, std::min(cs.gridColumnStart - 1 + cs.gridColumnSpan, 64)); }
    }
    // placement: items with both lines first, then the rest row by row (CSS "sparse" auto-placement)
    std::vector<std::vector<char>> used;
    auto taken = [&](int r, int c) { return r < int(used.size()) && used[std::size_t(r)][std::size_t(c)]; };
    auto fits = [&](int r, int c, int rs, int cs) {
        if (c < 0 || c + cs > nCols) { return false; }
        for (int y = r; y < r + rs; ++y) { for (int x = c; x < c + cs; ++x) { if (taken(y, x)) { return false; } } }
        return true;
    };
    auto mark = [&](const GridSolution::Place& p) {
        while (int(used.size()) < p.row + p.rowSpan) { used.emplace_back(std::size_t(nCols), char(0)); }
        for (int y = p.row; y < p.row + p.rowSpan; ++y) { for (int x = p.col; x < p.col + p.colSpan; ++x) { used[std::size_t(y)][std::size_t(x)] = 1; } }
    };
    out.places.resize(kids.size());
    std::vector<bool> placed(kids.size(), false);
    auto spans = [&](const Style& cs, int& col, int& colSpan, int& row, int& rowSpan) {
        col = cs.gridColumnStart > 0 ? cs.gridColumnStart - 1 : cs.gridColumnStart < 0 ? std::max(0, nCols + cs.gridColumnStart) : -1;
        colSpan = cs.gridColumnSpan > 0 ? cs.gridColumnSpan : std::max(1, nCols + 2 + cs.gridColumnSpan - (col + 1)); // "a / -1": to the last line
        colSpan = std::clamp(colSpan, 1, nCols);
        if (col >= 0) { col = std::min(col, nCols - colSpan); }
        row = cs.gridRowStart > 0 ? cs.gridRowStart - 1 : -1;
        rowSpan = std::clamp(cs.gridRowSpan > 0 ? cs.gridRowSpan : 1, 1, 64);
    };
    for (std::size_t i = 0; i < kids.size(); ++i) {
        int col, colSpan, row, rowSpan;
        spans(m_nodes[kids[i]].style, col, colSpan, row, rowSpan);
        if (col >= 0 && row >= 0) { out.places[i] = {col, row, colSpan, rowSpan}, mark(out.places[i]), placed[i] = true; }
    }
    int curRow = 0, curCol = 0;
    for (std::size_t i = 0; i < kids.size(); ++i) {
        if (placed[i]) { continue; }
        int col, colSpan, row, rowSpan;
        spans(m_nodes[kids[i]].style, col, colSpan, row, rowSpan);
        GridSolution::Place p{0, 0, colSpan, rowSpan};
        if (col >= 0) { p.col = col; for (p.row = 0; !fits(p.row, col, rowSpan, colSpan); ++p.row) {} }
        else if (row >= 0) {
            p.row = row;
            for (p.col = 0; p.col + colSpan <= nCols && !fits(row, p.col, rowSpan, colSpan); ++p.col) {}
            if (p.col + colSpan > nCols) { p.col = 0; } // (no room: overlap)
        } else {
            while (!fits(curRow, curCol, rowSpan, colSpan)) {
                if (++curCol + colSpan > nCols) { curCol = 0, ++curRow; }
            }
            p.row = curRow, p.col = curCol;
            curCol += colSpan;
        }
        out.places[i] = p, mark(p);
    }
    const int nRows = std::max<int>(int(used.size()), int(st.gridRows.size()));
    // track sizes: px, % of the box, auto = the largest single-span item, fr = shares of what is left
    auto sizeTracks = [&](const std::vector<Track>& tracks, int n, float avail, float gap, auto&& content) {
        std::vector<float> size(std::size_t(n), 0.0f);
        float fixed = gap * float(std::max(0, n - 1)), fr = 0;
        for (int i = 0; i < n; ++i) {
            const Track t = i < int(tracks.size()) ? tracks[std::size_t(i)] : Track{};
            float& s = size[std::size_t(i)];
            if (t.kind == Track::Kind::Px) { s = t.value; }
            else if (t.kind == Track::Kind::Percent && avail >= 0) { s = avail * t.value / 100; }
            else if (t.kind == Track::Kind::Fr && avail >= 0) { fr += t.value; continue; }
            else { s = content(i); }
            fixed += s;
        }
        if (fr > 0) {
            const float unit = std::max(0.0f, avail - fixed) / std::max(fr, 1.0f);
            for (int i = 0; i < n; ++i) {
                const Track t = i < int(tracks.size()) ? tracks[std::size_t(i)] : Track{};
                if (t.kind == Track::Kind::Fr) { size[std::size_t(i)] = unit * t.value; }
            }
        }
        return size;
    };
    out.cols = sizeTracks(st.gridColumns, nCols, width, st.columnGap, [&](int c) {
        float w = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            if (out.places[i].col != c || out.places[i].colSpan != 1) { continue; }
            const Style& cs = m_nodes[kids[i]].style;
            w = std::max(w, (cs.width.unit == Length::Unit::Px ? cs.width.value : ContentSize(kids[i], -1.0f, measure).x) + cs.margin.Horizontal());
        }
        return w;
    });
    out.rows = sizeTracks(st.gridRows, nRows, height, st.rowGap, [&](int r) {
        float h = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            const auto& p = out.places[i];
            if (p.row != r || p.rowSpan != 1) { continue; }
            const Style& cs = m_nodes[kids[i]].style;
            float cw = st.columnGap * float(p.colSpan - 1);
            for (int c = p.col; c < p.col + p.colSpan; ++c) { cw += out.cols[std::size_t(c)]; }
            h = std::max(h, (cs.height.unit == Length::Unit::Px ? cs.height.value : ContentSize(kids[i], std::max(0.0f, cw - cs.margin.Horizontal()), measure).y) + cs.margin.Vertical());
        }
        return h;
    });
    return out;
}

void Document::LayoutGrid(NodeId id, const std::vector<NodeId>& kids, Rect content, float height, const TextMeasure& measure) {
    const Style st = m_nodes[id].style;
    const GridSolution g = SolveGrid(id, kids, content.max.x - content.min.x, height, measure);
    std::vector<float> xs{content.min.x}, ys{content.min.y};
    for (float c : g.cols) { xs.push_back(xs.back() + c + st.columnGap); }
    for (float r : g.rows) { ys.push_back(ys.back() + r + st.rowGap); }
    for (std::size_t i = 0; i < kids.size(); ++i) {
        Node& k = m_nodes[kids[i]];
        const Style& cs = k.style;
        const auto& p = g.places[i];
        const Rect cell{{xs[std::size_t(p.col)], ys[std::size_t(p.row)]}, {xs[std::size_t(p.col + p.colSpan)] - st.columnGap, ys[std::size_t(p.row + p.rowSpan)] - st.rowGap}};
        const float cw = cell.max.x - cell.min.x, ch = cell.max.y - cell.min.y;
        const float aw = std::max(0.0f, cw - cs.margin.Horizontal()), ah = std::max(0.0f, ch - cs.margin.Vertical());
        const Align justify = cs.justifySelf == Align::Auto ? st.justifyItems : cs.justifySelf;
        const Align align = cs.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : cs.alignSelf;
        float w = !cs.width.IsAuto() ? cs.width.Resolve(cw, aw) : justify == Align::Stretch ? aw : std::min(aw, ContentSize(kids[i], aw, measure).x);
        w = Clamp(w, cs.minWidth, cs.maxWidth, cw);
        float h = !cs.height.IsAuto() ? cs.height.Resolve(ch, ah) : (cs.aspectRatio > 0 && align != Align::Stretch) ? w / cs.aspectRatio
                  : align == Align::Stretch ? ah : ContentSize(kids[i], w, measure).y;
        h = Clamp(h, cs.minHeight, cs.maxHeight, ch);
        const float x = cell.min.x + cs.margin.left + (justify == Align::Center ? (aw - w) * 0.5f : justify == Align::End ? aw - w : 0.0f);
        const float y = cell.min.y + cs.margin.top + (align == Align::Center ? (ah - h) * 0.5f : align == Align::End ? ah - h : 0.0f);
        k.box = Rect::FromPosSize({x, y}, {w, h});
        LayoutNode(kids[i], measure);
    }
}

Vec2 Document::ContentSize(NodeId id, float availableWidth, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal(), frameV = st.padding.Vertical() + st.border.Vertical();
    float inner = availableWidth < 0 ? -1.0f : std::max(0.0f, availableWidth - frame);
    if (!st.width.IsAuto() && st.width.unit == Length::Unit::Px) { inner = std::max(0.0f, st.width.value - frame); }
    float w = 0, h = 0;
    if (n.edit) { // fields: about 20 characters wide, `rows` lines tall
        w = inner > 0 && st.width.IsAuto() ? std::min(inner, st.fontSize * 11.0f) : st.fontSize * 11.0f;
        h = float(n.rows) * LineHeight(st);
    } else if (!n.src.empty() || n.image.IsValid()) { // images: natural size, aspect kept when one side is set
        w = n.imageSize.x, h = n.imageSize.y;
        if (!st.width.IsAuto() && st.width.unit == Length::Unit::Px && w > 0) {
            h *= inner / w, w = inner;
        } else if (!st.height.IsAuto() && st.height.unit == Length::Unit::Px && h > 0) {
            const float ih = std::max(0.0f, st.height.value - frameV);
            w *= ih / h, h = ih;
        }
    } else if (!n.text.empty()) {
        const auto lines = WrapText(st, n.text, inner, measure);
        for (std::size_t i = 0; i < lines.size(); ++i) { w = std::max(w, TextWidth(st, lines[i], measure) + (i == 0 ? st.textIndent : 0.0f)); }
        h = float(lines.size()) * LineHeight(st);
    }
    if (st.aspectRatio > 0) { // one side given: the other follows
        if (!st.width.IsAuto() && st.width.unit == Length::Unit::Px && st.height.IsAuto()) { h = std::max(h, st.width.value / st.aspectRatio - frameV); }
        else if (!st.height.IsAuto() && st.height.unit == Length::Unit::Px && st.width.IsAuto()) { w = std::max(w, st.height.value * st.aspectRatio - frame); }
    }
    if (st.display == Display::Grid) {
        std::vector<NodeId> kids;
        for (NodeId c : n.children) {
            const Style& cs = m_nodes[c].style;
            if (cs.display != Display::None && cs.position != Position::Absolute) { kids.push_back(c); }
        }
        std::stable_sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.order < m_nodes[b].style.order; });
        if (!kids.empty()) {
            const GridSolution g = SolveGrid(id, kids, inner, -1.0f, measure);
            float gw = st.columnGap * float(g.cols.size() - 1), gh = st.rowGap * float(g.rows.size() - 1);
            for (float c : g.cols) { gw += c; }
            for (float r : g.rows) { gh += r; }
            w = std::max(w, gw), h += gh;
        }
        return {w + frame, h + frameV};
    }
    int visible = 0;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None || cs.position == Position::Absolute) { continue; } // out of the flow
        ++visible;
        Vec2 cz = ContentSize(c, st.direction == Direction::Column ? inner : -1.0f, measure);
        cz.x = cs.width.unit == Length::Unit::Px ? cs.width.value : cz.x;
        cz.y = cs.height.unit == Length::Unit::Px ? cs.height.value : cz.y;
        cz.x += cs.margin.Horizontal(), cz.y += cs.margin.Vertical();
        if (st.direction == Direction::Row) { w += cz.x, h = std::max(h, cz.y); }
        else { w = std::max(w, cz.x), h += cz.y; }
    }
    if (visible > 1) { (st.direction == Direction::Row ? w : h) += (st.direction == Direction::Row ? st.columnGap : st.rowGap) * float(visible - 1); }
    return {w + frame, h + frameV};
}

void Document::LayoutNode(NodeId id, const TextMeasure& measure) {
    Node& n = m_nodes[id];
    const Style st = n.style;
    const Rect content{{n.box.min.x + st.border.left + st.padding.left, n.box.min.y + st.border.top + st.padding.top},
                       {n.box.max.x - st.border.right - st.padding.right, n.box.max.y - st.border.bottom - st.padding.bottom}};
    const Vec2 inner{std::max(0.0f, content.max.x - content.min.x), std::max(0.0f, content.max.y - content.min.y)};
    n.lines = n.text.empty() ? std::vector<std::string>{} : WrapText(st, n.text, inner.x, measure);
    if (st.ellipsis && st.overflow != Overflow::Visible) { // cut lines that do not fit with "..."
        for (std::string& line : n.lines) {
            if (TextWidth(st, line, measure) <= inner.x + 0.01f) { continue; }
            while (!line.empty() && TextWidth(st, line + "...", measure) > inner.x + 0.01f) {
                std::size_t last = 0;
                for (std::size_t c = 0; c < line.size(); c = NextCodepoint(line, c)) { last = c; }
                line.erase(last);
            }
            line += "...";
        }
    }
    const float textHeight = float(n.lines.size()) * LineHeight(st);

    std::vector<NodeId> kids, absolute;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None) { continue; }
        (cs.position == Position::Absolute ? absolute : kids).push_back(c);
    }
    // Absolutely positioned children: relative to this node's padding box; left+right (or top+bottom) stretch,
    // otherwise width/height or the content size.
    const Rect pad{{n.box.min.x + st.border.left, n.box.min.y + st.border.top}, {n.box.max.x - st.border.right, n.box.max.y - st.border.bottom}};
    const Vec2 padSize{std::max(0.0f, pad.max.x - pad.min.x), std::max(0.0f, pad.max.y - pad.min.y)};
    for (NodeId a : absolute) {
        Node& c = m_nodes[a];
        const Style& cs = c.style;
        const Vec2 content = ContentSize(a, cs.width.IsAuto() ? padSize.x : cs.width.Resolve(padSize.x, padSize.x), measure);
        auto axis = [](const Length& lo, const Length& hi, const Length& size, float avail, float contentSize, float marginLo, float marginHi,
                       float& start, float& extent) {
            const bool hasLo = !lo.IsAuto(), hasHi = !hi.IsAuto();
            extent = !size.IsAuto() ? size.Resolve(avail, contentSize)
                     : hasLo && hasHi ? avail - lo.Resolve(avail, 0) - hi.Resolve(avail, 0) - marginLo - marginHi
                                      : contentSize;
            extent = std::max(extent, 0.0f);
            start = hasLo ? lo.Resolve(avail, 0) + marginLo : hasHi ? avail - hi.Resolve(avail, 0) - marginHi - extent : marginLo;
        };
        float x = 0, y = 0, w = 0, h = 0;
        axis(cs.left, cs.right, cs.width, padSize.x, content.x, cs.margin.left, cs.margin.right, x, w);
        axis(cs.top, cs.bottom, cs.height, padSize.y, content.y, cs.margin.top, cs.margin.bottom, y, h);
        if (cs.aspectRatio > 0 && cs.height.IsAuto() && (cs.top.IsAuto() || cs.bottom.IsAuto())) { h = w / cs.aspectRatio; }
        w = Clamp(w, cs.minWidth, cs.maxWidth, padSize.x), h = Clamp(h, cs.minHeight, cs.maxHeight, padSize.y);
        c.box = Rect::FromPosSize({pad.min.x + x, pad.min.y + y}, {w, h});
        LayoutNode(a, measure);
    }
    if (kids.empty()) { return; }
    const bool row = st.direction == Direction::Row;
    std::stable_sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.order < m_nodes[b].style.order; });
    Justify justify = st.justify;
    if (st.reverse != (row && st.rtl)) { // *-reverse (and rtl rows): items run from the end
        std::reverse(kids.begin(), kids.end());
        justify = justify == Justify::Start ? Justify::End : justify == Justify::End ? Justify::Start : justify;
    }
    const float mainGap = row ? st.columnGap : st.rowGap, crossGap = row ? st.rowGap : st.columnGap;
    const float mainSize = row ? inner.x : std::max(0.0f, inner.y - textHeight);
    const float crossTotal = row ? inner.y - textHeight : inner.x;
    // One flex line: sizes along the main axis, then cross sizes and positions inside [crossOffset, + crossSize).
    auto layoutLine = [&](const std::vector<NodeId>& kids, float crossOffset, float crossSize) {
        struct Item {
            float base, size, cross, marginMain, marginCross0, marginCross1, marginMain0;
        };
        std::vector<Item> items(kids.size());
        float used = mainGap * float(kids.size() - 1);
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Style& cs = m_nodes[kids[k]].style;
            Item& it = items[k];
            it.marginMain0 = row ? cs.margin.left : cs.margin.top;
            it.marginMain = row ? cs.margin.Horizontal() : cs.margin.Vertical();
            it.marginCross0 = row ? cs.margin.top : cs.margin.left;
            it.marginCross1 = row ? cs.margin.bottom : cs.margin.right;
            const Length& mainLen = row ? cs.width : cs.height;
            const float crossAvail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            // flex basis: flex-basis, else width/height, else the content (in a column the width is known: wrap to it)
            float base = -1;
            if (!cs.flexBasis.IsAuto()) { base = cs.flexBasis.Resolve(mainSize, -1); }
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1); }
            if (base < 0 && cs.aspectRatio > 0) { // the cross side is known: the main side follows
                const Length& crossLen = row ? cs.height : cs.width;
                const float cross = !crossLen.IsAuto() ? crossLen.Resolve(crossSize, crossAvail) : row ? -1.0f : crossAvail;
                if (cross >= 0) { base = row ? cross * cs.aspectRatio : cross / cs.aspectRatio; }
            }
            if (base < 0) {
                const Vec2 c = ContentSize(kids[k], row ? -1.0f : (cs.width.IsAuto() ? crossAvail : cs.width.Resolve(inner.x, crossAvail)), measure);
                base = row ? c.x : c.y;
            }
            it.base = base;
            used += base + it.marginMain;
        }
        // Resolve flexible lengths (CSS Flexbox 9.7, simplified): distribute the free space by grow (or shrink * base),
        // freeze items that hit their min/max, and redistribute what is left among the others.
        {
            std::vector<bool> frozen(kids.size(), false);
            for (std::size_t k = 0; k < kids.size(); ++k) { items[k].size = items[k].base; }
            const bool growing = mainSize - used > 0; // used = bases + margins + gaps
            for (int pass = 0; pass < int(kids.size()) + 1; ++pass) {
                float occupied = mainGap * float(kids.size() - 1), weight = 0;
                for (std::size_t k = 0; k < kids.size(); ++k) {
                    const Style& cs = m_nodes[kids[k]].style;
                    occupied += items[k].marginMain + (frozen[k] ? items[k].size : items[k].base);
                    if (!frozen[k]) { weight += growing ? cs.grow : cs.shrink * items[k].base; }
                }
                const float space = mainSize - occupied;
                bool clamped = false;
                for (std::size_t k = 0; k < kids.size(); ++k) {
                    if (frozen[k]) { continue; }
                    const Style& cs = m_nodes[kids[k]].style;
                    const float share = weight > 0 ? (growing ? cs.grow : cs.shrink * items[k].base) / weight : 0.0f;
                    const float target = items[k].base + ((growing ? space > 0 : space < 0) ? space * share : 0.0f);
                    float limited = Clamp(target, row ? cs.minWidth : cs.minHeight, row ? cs.maxWidth : cs.maxHeight, mainSize);
                    if (!growing && (row ? cs.minWidth : cs.minHeight).IsAuto() && cs.overflow == Overflow::Visible) {
                        // CSS automatic minimum size: a flex item does not shrink below its content (or its specified
                        // size, if smaller) - lists overflow (and scroll) instead of squashing their rows.
                        const Vec2 content = ContentSize(kids[k], row ? -1.0f : crossSize, measure);
                        const Length& specified = row ? cs.width : cs.height;
                        float autoMin = row ? content.x : content.y;
                        if (!specified.IsAuto()) { autoMin = std::min(autoMin, specified.Resolve(mainSize, autoMin)); }
                        if (limited < autoMin) { limited = autoMin; }
                    }
                    items[k].size = limited;
                    if (std::fabs(limited - target) > 0.001f) { frozen[k] = true, clamped = true; }
                }
                if (!clamped) { break; }
            }
        }
        // cross sizes
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Style& cs = m_nodes[kids[k]].style;
            Item& it = items[k];
            const Length& crossLen = row ? cs.height : cs.width;
            const Align align = cs.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : cs.alignSelf;
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            if (!crossLen.IsAuto()) { it.cross = crossLen.Resolve(crossSize, avail); }
            else if (cs.aspectRatio > 0 && row) { it.cross = it.size / cs.aspectRatio; } // (a column item's width is known first)
            else if (align == Align::Stretch) { it.cross = avail; }
            else {
                const Vec2 c = ContentSize(kids[k], row ? it.size : avail, measure);
                it.cross = std::min(row ? c.y : c.x, row ? 1e9f : avail);
            }
            it.cross = Clamp(it.cross, row ? cs.minHeight : cs.minWidth, row ? cs.maxHeight : cs.maxWidth, crossSize);
        }
        // main-axis placement
        float total = mainGap * float(kids.size() - 1);
        for (const Item& it : items) { total += it.size + it.marginMain; }
        const float leftover = mainSize - total;
        float pos = 0, between = mainGap;
        const float count = float(kids.size());
        switch (justify) {
            case Justify::Start: break;
            case Justify::Center: pos = leftover * 0.5f; break;
            case Justify::End: pos = leftover; break;
            case Justify::SpaceBetween: if (kids.size() > 1 && leftover > 0) { between += leftover / (count - 1); } else if (leftover > 0) { pos = 0; } break;
            case Justify::SpaceAround: if (leftover > 0) { pos = leftover / count * 0.5f, between += leftover / count; } break;
            case Justify::SpaceEvenly: if (leftover > 0) { pos = leftover / (count + 1), between += leftover / (count + 1); } break;
        }
        const Vec2 origin{content.min.x + (row ? 0.0f : crossOffset), content.min.y + textHeight + (row ? crossOffset : 0.0f)};
        for (std::size_t k = 0; k < kids.size(); ++k) {
            Node& c = m_nodes[kids[k]];
            const Item& it = items[k];
            const Align align = c.style.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : c.style.alignSelf;
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            float crossPos = it.marginCross0;
            if (align == Align::Center) { crossPos += (avail - it.cross) * 0.5f; }
            else if (align == Align::End) { crossPos += avail - it.cross; }
            const float mainPos = pos + it.marginMain0;
            if (row) { c.box = Rect::FromPosSize({origin.x + mainPos, origin.y + crossPos}, {it.size, it.cross}); }
            else { c.box = Rect::FromPosSize({origin.x + crossPos, origin.y + mainPos}, {it.cross, it.size}); }
            pos += it.size + it.marginMain + between;
            LayoutNode(kids[k], measure);
        }
    };
    if (st.display == Display::Grid) {
        LayoutGrid(id, kids, {{content.min.x, content.min.y + textHeight}, content.max}, std::max(0.0f, inner.y - textHeight), measure);
    } else if (!st.wrap) {
        layoutLine(kids, 0.0f, crossTotal);
    } else {
        // flex-wrap: break before the item that would overflow the main size; each line is as tall (row) or wide
        // (column) as its largest item; lines are gap apart.
        std::vector<std::vector<NodeId>> lines(1);
        float used = 0;
        for (NodeId k : kids) {
            const Style& cs = m_nodes[k].style;
            const Length& mainLen = row ? cs.width : cs.height;
            float base = !cs.flexBasis.IsAuto() ? cs.flexBasis.Resolve(mainSize, -1) : -1;
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1); }
            if (base < 0) {
                const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure);
                base = row ? c.x : c.y;
            }
            base += row ? cs.margin.Horizontal() : cs.margin.Vertical();
            const float need = lines.back().empty() ? base : used + mainGap + base;
            if (!lines.back().empty() && need > mainSize + 0.01f) {
                lines.emplace_back();
                used = base;
            } else {
                used = need;
            }
            lines.back().push_back(k);
        }
        std::vector<float> crosses;
        for (const auto& line : lines) {
            float lineCross = 0;
            for (NodeId k : line) {
                const Style& cs = m_nodes[k].style;
                const Length& crossLen = row ? cs.height : cs.width;
                float size = !crossLen.IsAuto() ? crossLen.Resolve(crossTotal, 0) : -1;
                if (size < 0) {
                    const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure);
                    size = row ? c.y : c.x;
                }
                lineCross = std::max(lineCross, size + (row ? cs.margin.Vertical() : cs.margin.Horizontal()));
            }
            crosses.push_back(lineCross);
        }
        // align-content: the cross space left over (stretch: shared among the lines)
        float crossUsed = crossGap * float(lines.size() - 1);
        for (float c : crosses) { crossUsed += c; }
        const float spare = crossTotal - crossUsed, count = float(lines.size());
        float offset = 0, between = crossGap;
        if (spare > 0) {
            if (st.alignContentStretch) { for (float& c : crosses) { c += spare / count; } }
            else switch (st.alignContent) {
                case Justify::Start: break;
                case Justify::Center: offset = spare * 0.5f; break;
                case Justify::End: offset = spare; break;
                case Justify::SpaceBetween: if (lines.size() > 1) { between += spare / (count - 1); } break;
                case Justify::SpaceAround: offset = spare / count * 0.5f, between += spare / count; break;
                case Justify::SpaceEvenly: offset = spare / (count + 1), between += spare / (count + 1); break;
            }
        }
        for (std::size_t l = 0; l < lines.size(); ++l) {
            layoutLine(lines[l], offset, crosses[l]);
            offset += crosses[l] + between;
        }
    }
    // Scrolling: the content may be taller than the box; clamp the offset and move the children up by it.
    if (st.overflow == Overflow::Scroll) {
        float bottom = content.min.y;
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Node& c = m_nodes[kids[k]];
            bottom = std::max(bottom, c.box.max.y + c.style.margin.bottom);
        }
        Node& self = m_nodes[id];
        self.scrollMax = std::max(0.0f, bottom - content.max.y);
        self.scrollY = std::clamp(self.scrollY, 0.0f, self.scrollMax);
        if (self.scrollY > 0) {
            for (NodeId c : kids) { Translate(c, {0, -self.scrollY}); }
        }
    }
}

void Document::Translate(NodeId id, Vec2 by) {
    Node& n = m_nodes[id];
    n.box.min = n.box.min + by, n.box.max = n.box.max + by;
    for (NodeId c : n.children) { Translate(c, by); }
}

void Document::Layout(Vec2 viewport, const TextMeasure& measure) {
    m_viewport = viewport;
    ComputeStyles();
    m_measure = measure;
    Node& root = m_nodes[0];
    root.box = Rect::FromPosSize({0, 0}, viewport);
    if (root.style.display != Display::None) { LayoutNode(0, measure); }
    // Fields scroll sideways to keep the caret in view.
    for (Node& n : m_nodes) {
        if (!n.edit || n.edit->multiline) { continue; }
        const Style& st = n.style;
        const float inner = n.box.max.x - n.box.min.x - st.padding.Horizontal() - st.border.Horizontal();
        const std::string& t = n.edit->Text();
        const std::size_t caret = n.edit->Caret();
        float caretX = n.edit->password ? measure.Width(std::string(t.substr(0, caret).size() == 0 ? 0 : [&] {
            std::size_t c = 0;
            for (std::size_t i = 0; i < caret; ++i) { c += (static_cast<unsigned char>(t[i]) & 0xC0) != 0x80; }
            return c;
        }(), '*'), st.fontSize) : measure.Width(std::string_view(t).substr(0, caret), st.fontSize);
        if (caretX - n.scrollX > inner - 2) { n.scrollX = caretX - inner + 2; }
        if (caretX - n.scrollX < 0) { n.scrollX = caretX; }
        const float total = n.edit->password ? caretX : measure.Width(t, st.fontSize);
        n.scrollX = std::clamp(n.scrollX, 0.0f, std::max(0.0f, total - inner + 2));
    }
}

// ------------------------------------------------------------------------------------------------- fields

NodeId Document::AddField(NodeId parent, std::string value, bool multiline) {
    const NodeId id = Add(parent, multiline ? "textarea" : "input");
    m_nodes[id].edit->SetText(std::move(value));
    return id;
}

TextEdit* Document::FocusedEdit() noexcept { return m_focused != kNoNode ? m_nodes[m_focused].edit.get() : nullptr; }

std::string Document::Value(std::string_view id) const {
    const NodeId n = FindById(id);
    return n != kNoNode && m_nodes[n].edit ? m_nodes[n].edit->Text() : std::string{};
}

void Document::SetValue(std::string_view id, std::string value) {
    const NodeId n = FindById(id);
    if (n != kNoNode && m_nodes[n].edit) { m_nodes[n].edit->SetText(std::move(value)); }
}

/// Text shown by a field: its value, or one '*' per code point for passwords. `offsets[i]` maps the i-th code point
/// boundary of the shown text to a byte offset in the value.
static std::string FieldDisplay(const TextEdit& e, std::vector<std::pair<std::size_t, std::size_t>>* map) {
    const std::string& t = e.Text();
    std::string shown;
    for (std::size_t i = 0; i <= t.size();) {
        if (map) { map->push_back({i, shown.size()}); }
        if (i == t.size()) { break; }
        const std::size_t next = e.NextChar(i);
        if (e.password) { shown += '*'; }
        else { shown.append(t, i, next - i); }
        i = next;
    }
    return shown;
}

std::size_t Document::FieldIndexAt(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (!n.edit) { return 0; }
    const Style& st = n.style;
    std::vector<std::pair<std::size_t, std::size_t>> map;
    const std::string shown = FieldDisplay(*n.edit, &map);
    const float left = n.box.min.x + st.border.left + st.padding.left - n.scrollX;
    const float top = n.box.min.y + st.border.top + st.padding.top - (n.edit->multiline ? n.scrollY : 0.0f);
    const float lineHeight = LineHeight(st);
    // Line under the pointer, then the boundary nearest to the pointer within it.
    const int line = std::max(0, int((p.y - top) / lineHeight));
    std::size_t lineStart = 0;
    for (int l = 0; l < line; ++l) {
        const std::size_t nl = shown.find('\n', lineStart);
        if (nl == std::string::npos) { break; }
        lineStart = nl + 1;
    }
    std::size_t best = 0;
    float bestDistance = 1e30f;
    for (const auto& [valueByte, shownByte] : map) {
        if (shownByte < lineStart) { continue; }
        if (shownByte > lineStart && shown[shownByte - 1] == '\n') { break; }
        const float x = left + m_measure.Width(std::string_view(shown).substr(lineStart, shownByte - lineStart), st.fontSize);
        const float d = std::fabs(x - p.x);
        if (d < bestDistance) { bestDistance = d, best = valueByte; }
    }
    return best;
}

void Document::PointerDrag(Vec2 p) {
    if (m_pressed == kNoNode || !m_nodes[m_pressed].edit || !m_nodes[m_pressed].style.userSelect) { return; }
    m_nodes[m_pressed].edit->SetCaret(FieldIndexAt(m_pressed, p), true);
    CaretMoved();
}

void Document::PointerDoubleClick(Vec2 p) {
    NodeId id = HitTest(p);
    while (id != kNoNode && !m_nodes[id].edit) { id = m_nodes[id].parent; }
    if (id == kNoNode || !m_nodes[id].style.userSelect) { return; }
    m_nodes[id].edit->SelectWordAt(FieldIndexAt(id, p));
    CaretMoved();
}

// ------------------------------------------------------------------------------------------------- input

NodeId Document::HitNode(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (n.style.display == Display::None) { return kNoNode; }
    const Style& ts = n.style;
    if (ts.translate.x != 0 || ts.translate.y != 0 || ts.scale.x != 1 || ts.scale.y != 1) { // into the untransformed layout
        const Vec2 o{n.box.min.x + ts.originX.Resolve(n.box.max.x - n.box.min.x, 0), n.box.min.y + ts.originY.Resolve(n.box.max.y - n.box.min.y, 0)};
        if (ts.scale.x == 0 || ts.scale.y == 0) { return kNoNode; }
        p = {o.x + (p.x - o.x - ts.translate.x) / ts.scale.x, o.y + (p.y - o.y - ts.translate.y) / ts.scale.y};
    }
    if (ts.hasClip && !(p.x >= n.box.min.x + ts.clipInset.left && p.x < n.box.max.x - ts.clipInset.right &&
                        p.y >= n.box.min.y + ts.clipInset.top && p.y < n.box.max.y - ts.clipInset.bottom)) { return kNoNode; }
    const bool inside = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
    if (!inside && n.style.overflow != Overflow::Visible) { return kNoNode; } // clipped children are not there either
    // Children on top first: higher z-index, then later siblings.
    std::vector<NodeId> order(n.children.rbegin(), n.children.rend());
    std::stable_sort(order.begin(), order.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.zIndex > m_nodes[b].style.zIndex; });
    for (NodeId c : order) {
        if (const NodeId hit = HitNode(c, p); hit != kNoNode) { return hit; }
    }
    return inside && n.style.visible && n.style.pointerEvents ? id : kNoNode; // (hidden / pointer-events: none: see through)
}

NodeId Document::HitTest(Vec2 p) const { return HitNode(0, p); }

std::string_view Document::CursorAt(Vec2 p) const {
    const NodeId id = HitTest(p);
    if (id == kNoNode) { return {}; }
    const Node& n = m_nodes[id];
    if (!n.style.cursor.empty() && n.style.cursor != "auto") { return n.style.cursor; }
    return n.edit ? std::string_view("text") : std::string_view();
}

bool Document::Scroll(Vec2 p, float dy) {
    for (NodeId id = HitTest(p); id != kNoNode; id = m_nodes[id].parent) {
        Node& n = m_nodes[id];
        if (n.style.overflow == Overflow::Scroll && n.scrollMax > 0) {
            const float before = n.scrollY;
            n.scrollY = std::clamp(n.scrollY + dy, 0.0f, n.scrollMax);
            if (n.scrollY != before) { return true; }
        }
    }
    return false;
}

void Document::ScrollIntoView(NodeId id) {
    if (id == kNoNode) { return; }
    Rect target = m_nodes[id].box;
    for (NodeId p = m_nodes[id].parent; p != kNoNode; p = m_nodes[p].parent) {
        Node& s = m_nodes[p];
        if (s.style.overflow != Overflow::Scroll) { continue; }
        const float top = s.box.min.y + s.style.border.top + s.style.padding.top, bottom = s.box.max.y - s.style.border.bottom - s.style.padding.bottom;
        float delta = 0;
        if (target.min.y < top) { delta = target.min.y - top; }
        else if (target.max.y > bottom) { delta = std::min(target.max.y - bottom, target.min.y - top); }
        if (delta != 0) {
            s.scrollY = std::clamp(s.scrollY + delta, 0.0f, s.scrollMax);
            target.min.y -= delta, target.max.y -= delta;
        }
    }
}

std::string Document::PointerMove(Vec2 p) {
    const NodeId hit = HitTest(p);
    for (Node& n : m_nodes) { n.hovered = false; }
    for (NodeId id = hit; id != kNoNode; id = m_nodes[id].parent) { m_nodes[id].hovered = true; }
    return {};
}

std::string Document::PointerDown(Vec2 p) {
    PointerMove(p);
    NodeId id = HitTest(p);
    while (id != kNoNode && !m_nodes[id].focusable) { id = m_nodes[id].parent; }
    if (m_pressed != kNoNode) { m_nodes[m_pressed].pressed = false; }
    m_pressed = id;
    if (id != kNoNode) {
        m_nodes[id].pressed = true;
        SetFocus(id);
        if (m_nodes[id].edit) { // place the caret (Shift+click extends the selection: UiModule handles that via drag)
            m_nodes[id].edit->SetCaret(FieldIndexAt(id, p));
            CaretMoved();
        }
    }
    return {};
}

std::string Document::PointerUp(Vec2 p) {
    const NodeId pressed = m_pressed;
    m_pressed = kNoNode;
    if (pressed == kNoNode) { return {}; }
    m_nodes[pressed].pressed = false;
    const Rect& b = m_nodes[pressed].box;
    const bool inside = p.x >= b.min.x && p.x < b.max.x && p.y >= b.min.y && p.y < b.max.y;
    if (inside) { m_clicked = pressed; }
    return inside ? m_nodes[pressed].action : std::string{};
}

void Document::SetFocus(NodeId id) {
    if (m_focused != kNoNode) { m_nodes[m_focused].focused = false; }
    m_focused = id;
    if (id != kNoNode) {
        m_nodes[id].focused = true;
        ScrollIntoView(id);
    }
}

namespace {
bool Visible(const std::vector<Node>& nodes, NodeId id) {
    for (; id != kNoNode; id = nodes[id].parent) {
        if (nodes[id].style.display == Display::None || !nodes[id].style.visible) { return false; }
    }
    return true;
}
} // namespace

void Document::FocusNext(bool backwards) {
    std::vector<NodeId> order; // tree order (Add appends, but children can be added later: walk the tree)
    std::vector<NodeId> stack{0};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (m_nodes[id].focusable && Visible(m_nodes, id)) { order.push_back(id); }
        for (auto it = m_nodes[id].children.rbegin(); it != m_nodes[id].children.rend(); ++it) { stack.push_back(*it); }
    }
    if (order.empty()) { return; }
    const auto at = std::find(order.begin(), order.end(), m_focused);
    if (at == order.end()) { SetFocus(backwards ? order.back() : order.front()); return; }
    const std::size_t i = std::size_t(at - order.begin());
    SetFocus(order[(i + (backwards ? order.size() - 1 : 1)) % order.size()]);
}

void Document::FocusDirection(Vec2 dir) {
    if (m_focused == kNoNode) { FocusNext(); return; }
    const Rect& from = m_nodes[m_focused].box;
    const Vec2 a{(from.min.x + from.max.x) * 0.5f, (from.min.y + from.max.y) * 0.5f};
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (len <= 0) { return; }
    dir = {dir.x / len, dir.y / len};
    NodeId best = kNoNode;
    float bestScore = 1e30f;
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        const Node& n = m_nodes[i];
        if (!n.focusable || NodeId(i) == m_focused || !Visible(m_nodes, NodeId(i))) { continue; }
        const Vec2 b{(n.box.min.x + n.box.max.x) * 0.5f, (n.box.min.y + n.box.max.y) * 0.5f};
        const Vec2 d{b.x - a.x, b.y - a.y};
        const float along = d.x * dir.x + d.y * dir.y;
        if (along <= 0.5f) { continue; }
        const float across = std::fabs(d.x * dir.y - d.y * dir.x);
        const float score = along + 2.0f * across; // prefer straight ahead
        if (score < bestScore) { bestScore = score, best = NodeId(i); }
    }
    if (best != kNoNode) { SetFocus(best); }
}

std::string Document::ActivateFocused() { return m_focused == kNoNode ? std::string{} : m_nodes[m_focused].action; }

std::vector<std::string> TakeUnsupportedCss() {
    macro::LockGuard lock(g_unsupportedMutex);
    std::vector<std::string> out(g_unsupported.begin(), g_unsupported.end());
    g_reported.insert(g_unsupported.begin(), g_unsupported.end());
    g_unsupported.clear();
    return out;
}

} // namespace macro::ui
