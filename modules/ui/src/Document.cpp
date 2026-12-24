#include <unordered_map>
#include <functional>
#include <cstring>
#include <optional>
#include <string>
#include <set>
#include <span>
#include <vector>
#include "macro/core/SpinLock.hpp"
#include "macro/core/Strings.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include "macro/ui/Ui.hpp"
#include "macro/core/text/LineBreak.hpp"
#include "macro/ui/CssSyntax.hpp"

namespace macro::ui {

// ------------------------------------------------------------------------------------------------- CSS values

namespace {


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
    s = TrimAscii(s);
    if (s.empty()) { return false; }
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc() && end == s.data() + s.size() && std::isfinite(out);
}

bool ParseCalc(std::string_view s, Length& out); // (defined below: calc() / min() / max() / clamp())
std::vector<std::string_view> SplitCommas(std::string_view s); // (defined below)
bool ParseAngle(std::string_view s, float& deg);               // (defined below)

bool ParseLength(std::string_view s, Length& out) {
    s = TrimAscii(s);
    if (s == "auto") { out = {}; return true; }
    if (const std::size_t open = s.find('('); open != std::string_view::npos && !s.empty() && s.back() == ')') {
        if (ParseCalc(s, out)) { return true; } // calc() / min() / max() / clamp()
    }
    float v = 0;
    if (s.ends_with("px") && ParseNumber(s.substr(0, s.size() - 2), v)) { out = Length::Px(v); return true; }
    if (s.ends_with("%") && ParseNumber(s.substr(0, s.size() - 1), v)) { out = Length::Percent(v); return true; }
    if (s.ends_with("rem") && ParseNumber(s.substr(0, s.size() - 3), v)) { out = {v, Length::Unit::Rem}; return true; }
    if (s.ends_with("em") && ParseNumber(s.substr(0, s.size() - 2), v)) { out = {v, Length::Unit::Em}; return true; }
    if (s.ends_with("vmin") && ParseNumber(s.substr(0, s.size() - 4), v)) { out = {v, Length::Unit::Vmin}; return true; }
    if (s.ends_with("vmax") && ParseNumber(s.substr(0, s.size() - 4), v)) { out = {v, Length::Unit::Vmax}; return true; }
    if (s.ends_with("vw") && ParseNumber(s.substr(0, s.size() - 2), v)) { out = {v, Length::Unit::Vw}; return true; }
    if (s.ends_with("vh") && ParseNumber(s.substr(0, s.size() - 2), v)) { out = {v, Length::Unit::Vh}; return true; }
    if (ParseNumber(s, v)) { out = Length::Px(v); return true; } // unitless = px (lenient)
    return false;
}

// ------------------------------------------------------------------------------------------------- calc()

/// Parses calc() / min() / max() / clamp() into reverse-Polish CalcTokens (evaluated by Length::Resolve).
/// Grammar after the CSS Values spec (calc-summation / calc-product), simplified: we accept + and - without the
/// spaces the spec requires, and unitless numbers count as px. var() is substituted before this runs.
struct CalcParser {
    std::string_view s;
    std::size_t i = 0;
    std::vector<CalcToken> out;

    void Space() { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) { ++i; } }
    bool AtEnd() { Space(); return i >= s.size(); }
    char Peek() { Space(); return i < s.size() ? s[i] : '\0'; }
    bool Take(char c) { if (Peek() == c) { ++i; return true; } return false; }

    /// A number with an optional unit ("12", "4.5px", "10%", "1e3em").
    bool Value() {
        Space();
        const std::size_t start = i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) { ++i; }
        std::size_t d = i;
        while (d < s.size() && (std::isdigit(static_cast<unsigned char>(s[d])) || s[d] == '.')) { ++d; }
        if (d + 1 < s.size() && (s[d] == 'e' || s[d] == 'E') && (std::isdigit(static_cast<unsigned char>(s[d + 1])) || ((s[d + 1] == '+' || s[d + 1] == '-') && d + 2 < s.size() && std::isdigit(static_cast<unsigned char>(s[d + 2]))))) {
            d += s[d + 1] == '+' || s[d + 1] == '-' ? 2 : 1;
            while (d < s.size() && std::isdigit(static_cast<unsigned char>(s[d]))) { ++d; }
        }
        if (d == i) { return false; }
        std::string_view num = s.substr(start, d - start);
        if (num.front() == '+') { num.remove_prefix(1); } // std::from_chars takes no leading +
        float v = 0;
        if (!ParseNumber(num, v)) { return false; }
        i = d;
        std::size_t u = i;
        while (u < s.size() && std::isalpha(static_cast<unsigned char>(s[u]))) { ++u; }
        if (u < s.size() && s[u] == '%') { ++u; } // (the one non-letter unit)
        const std::string_view unit = s.substr(i, u - i);
        i = u;
        CalcToken::Kind kind = CalcToken::Kind::Px; // unitless = px (lenient, as in ParseLength)
        if (unit == "%") { kind = CalcToken::Kind::Percent; }
        else if (unit == "px") {}
        else if (unit == "em") { kind = CalcToken::Kind::Em; }
        else if (unit == "rem") { kind = CalcToken::Kind::Rem; }
        else if (unit == "vw") { kind = CalcToken::Kind::Vw; }
        else if (unit == "vh") { kind = CalcToken::Kind::Vh; }
        else if (unit == "vmin") { kind = CalcToken::Kind::Vmin; }
        else if (unit == "vmax") { kind = CalcToken::Kind::Vmax; }
        else if (!unit.empty()) { return false; }
        out.push_back({kind, v});
        return true;
    }
    /// min(a, b[, ...]) / max(...) / clamp(min, val, max) with i just after the '(' of `name`.
    bool Call(std::string_view name) {
        std::vector<std::vector<CalcToken>> args;
        while (true) {
            const std::size_t begin = out.size();
            if (!Sum()) { return false; }
            args.emplace_back(out.begin() + static_cast<std::ptrdiff_t>(begin), out.end());
            out.resize(begin);
            if (Peek() == ',') { ++i; continue; }
            break;
        }
        if (!Take(')')) { return false; }
        if (name == "clamp") { // clamp(a, b, c) = max(a, min(b, c))
            if (args.size() != 3) { return false; }
            for (const CalcToken& t : args[1]) { out.push_back(t); }
            for (const CalcToken& t : args[2]) { out.push_back(t); }
            out.push_back({CalcToken::Kind::Min, 0});
            for (const CalcToken& t : args[0]) { out.push_back(t); }
            out.push_back({CalcToken::Kind::Max, 0});
            return true;
        }
        if (args.size() < 2) { return false; }
        const CalcToken::Kind op = name == "min" ? CalcToken::Kind::Min : CalcToken::Kind::Max;
        for (std::size_t k = 0; k < args.size(); ++k) {
            for (const CalcToken& t : args[k]) { out.push_back(t); }
            if (k > 0) { out.push_back({op, 0}); }
        }
        return true;
    }
    bool Sum() { // term (('+'|'-') term)*
        if (!Product()) { return false; }
        while (true) {
            const char c = Peek();
            if (c != '+' && c != '-') { return true; }
            ++i;
            if (!Product()) { return false; }
            out.push_back({c == '+' ? CalcToken::Kind::Add : CalcToken::Kind::Sub, 0});
        }
    }
    bool Product() { // atom (('*'|'/') atom)*
        if (!Atom()) { return false; }
        while (true) {
            const char c = Peek();
            if (c != '*' && c != '/') { return true; }
            ++i;
            if (!Atom()) { return false; }
            out.push_back({c == '*' ? CalcToken::Kind::Mul : CalcToken::Kind::Div, 0});
        }
    }
    bool Atom() { // '(' sum ')' | min(...) / max(...) / clamp(...) | number[unit]
        Space();
        if (i >= s.size()) { return false; }
        if (s[i] == '(') { ++i; return Sum() && Take(')'); }
        std::size_t u = i;
        while (u < s.size() && std::isalpha(static_cast<unsigned char>(s[u]))) { ++u; }
        if (u > i && u < s.size() && s[u] == '(') {
            const std::string_view name = s.substr(i, u - i);
            if (name != "min" && name != "max" && name != "clamp") { return false; }
            i = u + 1;
            return Call(name);
        }
        return Value();
    }
};

/// "calc(...)" / "min(...)" / "max(...)" / "clamp(...)" -> an Expr Length (false on a bad expression).
bool ParseCalc(std::string_view s, Length& out) {
    const std::size_t open = s.find('(');
    if (open == std::string_view::npos || open == 0 || s.back() != ')') { return false; }
    const std::string_view name = TrimAscii(s.substr(0, open));
    CalcParser p;
    p.s = s, p.i = open + 1;
    const bool ok = name == "calc" ? p.Sum() && p.Take(')') && p.AtEnd() : (name == "min" || name == "max" || name == "clamp") && p.Call(name) && p.AtEnd();
    if (!ok || p.out.empty()) { return false; }
    for (std::size_t k = 1; k < p.out.size(); ++k) { // calc(10px / 0) is invalid at parse time (CSS): no value
        if (p.out[k].kind == CalcToken::Kind::Div && p.out[k - 1].kind <= CalcToken::Kind::Vmax && p.out[k - 1].value == 0.0f) { return false; }
    }
    out = {};
    out.unit = Length::Unit::Expr;
    out.expr = std::make_shared<const std::vector<CalcToken>>(std::move(p.out));
    return true;
}

bool ParsePx(std::string_view s, float& out) {
    Length l;
    if (!ParseLength(s, l) || l.unit != Length::Unit::Px) { return false; }
    out = l.value;
    return true;
}

/// Any length (calc(), em / rem / vw / vh / vmin / vmax included) resolved to px against `env`. Percent resolves
/// only when its base is known (`parent` >= 0); NaN results (division by zero, unknown base) are rejected.
bool ParsePxEnv(std::string_view s, float& out, const CssEnv& env, float parent = -1) {
    Length l;
    if (!ParseLength(s, l) || l.IsAuto()) { return false; }
    if (l.unit == Length::Unit::Percent && parent < 0) { return false; } // (no base: as the old ParsePx, which rejected %)
    if (l.unit == Length::Unit::Expr && l.expr && parent < 0) {
        for (const CalcToken& t : *l.expr) { if (t.kind == CalcToken::Kind::Percent) { return false; } }
    }
    out = l.Resolve(parent, -1, env);
    return std::isfinite(out);
}

int Hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/// HSL -> RGB, CSS Color 4: hue in degrees, saturation / lightness 0..1.
Color HslToRgb(float h, float s, float l) {
    h = std::fmod(h, 360.0f);
    if (h < 0) { h += 360.0f; }
    const float a = s * std::min(l, 1.0f - l);
    const auto f = [&](float n) {
        const float k = std::fmod(n + h / 30.0f, 12.0f);
        return l - a * std::max(-1.0f, std::min(std::min(k - 3.0f, 9.0f - k), 1.0f));
    };
    return {f(0), f(8), f(4), 1};
}

/// The CSS named colours (CSS Color 4) packed 0xRRGGBBAA; currentColor is handled by the caller.
struct NamedColor { std::string_view name; std::uint32_t rgba; };
constexpr NamedColor kNamedColors[] = {
    {"aliceblue", 0xF0F8FFFFu},
    {"antiquewhite", 0xFAEBD7FFu},
    {"aqua", 0x00FFFFFFu},
    {"aquamarine", 0x7FFFD4FFu},
    {"azure", 0xF0FFFFFFu},
    {"beige", 0xF5F5DCFFu},
    {"bisque", 0xFFE4C4FFu},
    {"black", 0x000000FFu},
    {"blanchedalmond", 0xFFEBCDFFu},
    {"blue", 0x0000FFFFu},
    {"blueviolet", 0x8A2BE2FFu},
    {"brown", 0xA52A2AFFu},
    {"burlywood", 0xDEB887FFu},
    {"cadetblue", 0x5F9EA0FFu},
    {"chartreuse", 0x7FFF00FFu},
    {"chocolate", 0xD2691EFFu},
    {"coral", 0xFF7F50FFu},
    {"cornflowerblue", 0x6495EDFFu},
    {"cornsilk", 0xFFF8DCFFu},
    {"crimson", 0xDC143CFFu},
    {"cyan", 0x00FFFFFFu},
    {"darkblue", 0x00008BFFu},
    {"darkcyan", 0x008B8BFFu},
    {"darkgoldenrod", 0xB8860BFFu},
    {"darkgray", 0xA9A9A9FFu},
    {"darkgreen", 0x006400FFu},
    {"darkgrey", 0xA9A9A9FFu},
    {"darkkhaki", 0xBDB76BFFu},
    {"darkmagenta", 0x8B008BFFu},
    {"darkolivegreen", 0x556B2FFFu},
    {"darkorange", 0xFF8C00FFu},
    {"darkorchid", 0x9932CCFFu},
    {"darkred", 0x8B0000FFu},
    {"darksalmon", 0xE9967AFFu},
    {"darkseagreen", 0x8FBC8FFFu},
    {"darkslateblue", 0x483D8BFFu},
    {"darkslategray", 0x2F4F4FFFu},
    {"darkslategrey", 0x2F4F4FFFu},
    {"darkturquoise", 0x00CED1FFu},
    {"darkviolet", 0x9400D3FFu},
    {"deeppink", 0xFF1493FFu},
    {"deepskyblue", 0x00BFFFFFu},
    {"dimgray", 0x696969FFu},
    {"dimgrey", 0x696969FFu},
    {"dodgerblue", 0x1E90FFFFu},
    {"firebrick", 0xB22222FFu},
    {"floralwhite", 0xFFFAF0FFu},
    {"forestgreen", 0x228B22FFu},
    {"fuchsia", 0xFF00FFFFu},
    {"gainsboro", 0xDCDCDCFFu},
    {"ghostwhite", 0xF8F8FFFFu},
    {"gold", 0xFFD700FFu},
    {"goldenrod", 0xDAA520FFu},
    {"gray", 0x808080FFu},
    {"green", 0x008000FFu},
    {"greenyellow", 0xADFF2FFFu},
    {"grey", 0x808080FFu},
    {"honeydew", 0xF0FFF0FFu},
    {"hotpink", 0xFF69B4FFu},
    {"indianred", 0xCD5C5CFFu},
    {"indigo", 0x4B0082FFu},
    {"ivory", 0xFFFFF0FFu},
    {"khaki", 0xF0E68CFFu},
    {"lavender", 0xE6E6FAFFu},
    {"lavenderblush", 0xFFF0F5FFu},
    {"lawngreen", 0x7CFC00FFu},
    {"lemonchiffon", 0xFFFACDFFu},
    {"lightblue", 0xADD8E6FFu},
    {"lightcoral", 0xF08080FFu},
    {"lightcyan", 0xE0FFFFFFu},
    {"lightgoldenrodyellow", 0xFAFAD2FFu},
    {"lightgray", 0xD3D3D3FFu},
    {"lightgreen", 0x90EE90FFu},
    {"lightgrey", 0xD3D3D3FFu},
    {"lightpink", 0xFFB6C1FFu},
    {"lightsalmon", 0xFFA07AFFu},
    {"lightseagreen", 0x20B2AAFFu},
    {"lightskyblue", 0x87CEFAFFu},
    {"lightslategray", 0x778899FFu},
    {"lightslategrey", 0x778899FFu},
    {"lightsteelblue", 0xB0C4DEFFu},
    {"lightyellow", 0xFFFFE0FFu},
    {"lime", 0x00FF00FFu},
    {"limegreen", 0x32CD32FFu},
    {"linen", 0xFAF0E6FFu},
    {"magenta", 0xFF00FFFFu},
    {"maroon", 0x800000FFu},
    {"mediumaquamarine", 0x66CDAAFFu},
    {"mediumblue", 0x0000CDFFu},
    {"mediumorchid", 0xBA55D3FFu},
    {"mediumpurple", 0x9370DBFFu},
    {"mediumseagreen", 0x3CB371FFu},
    {"mediumslateblue", 0x7B68EEFFu},
    {"mediumspringgreen", 0x00FA9AFFu},
    {"mediumturquoise", 0x48D1CCFFu},
    {"mediumvioletred", 0xC71585FFu},
    {"midnightblue", 0x191970FFu},
    {"mintcream", 0xF5FFFAFFu},
    {"mistyrose", 0xFFE4E1FFu},
    {"moccasin", 0xFFE4B5FFu},
    {"navajowhite", 0xFFDEADFFu},
    {"navy", 0x000080FFu},
    {"oldlace", 0xFDF5E6FFu},
    {"olive", 0x808000FFu},
    {"olivedrab", 0x6B8E23FFu},
    {"orange", 0xFFA500FFu},
    {"orangered", 0xFF4500FFu},
    {"orchid", 0xDA70D6FFu},
    {"palegoldenrod", 0xEEE8AAFFu},
    {"palegreen", 0x98FB98FFu},
    {"paleturquoise", 0xAFEEEEFFu},
    {"palevioletred", 0xDB7093FFu},
    {"papayawhip", 0xFFEFD5FFu},
    {"peachpuff", 0xFFDAB9FFu},
    {"peru", 0xCD853FFFu},
    {"pink", 0xFFC0CBFFu},
    {"plum", 0xDDA0DDFFu},
    {"powderblue", 0xB0E0E6FFu},
    {"purple", 0x800080FFu},
    {"rebeccapurple", 0x663399FFu},
    {"red", 0xFF0000FFu},
    {"rosybrown", 0xBC8F8FFFu},
    {"royalblue", 0x4169E1FFu},
    {"saddlebrown", 0x8B4513FFu},
    {"salmon", 0xFA8072FFu},
    {"sandybrown", 0xF4A460FFu},
    {"seagreen", 0x2E8B57FFu},
    {"seashell", 0xFFF5EEFFu},
    {"sienna", 0xA0522DFFu},
    {"silver", 0xC0C0C0FFu},
    {"skyblue", 0x87CEEBFFu},
    {"slateblue", 0x6A5ACDFFu},
    {"slategray", 0x708090FFu},
    {"slategrey", 0x708090FFu},
    {"snow", 0xFFFAFAFFu},
    {"springgreen", 0x00FF7FFFu},
    {"steelblue", 0x4682B4FFu},
    {"tan", 0xD2B48CFFu},
    {"teal", 0x008080FFu},
    {"thistle", 0xD8BFD8FFu},
    {"tomato", 0xFF6347FFu},
    {"transparent", 0x00000000u},
    {"turquoise", 0x40E0D0FFu},
    {"violet", 0xEE82EEFFu},
    {"wheat", 0xF5DEB3FFu},
    {"white", 0xFFFFFFFFu},
    {"whitesmoke", 0xF5F5F5FFu},
    {"yellow", 0xFFFF00FFu},
    {"yellowgreen", 0x9ACD32FFu},
};

bool ParseColor(std::string_view s, Color& out) {
    s = TrimAscii(s);
    for (const NamedColor& n : kNamedColors) {
        if (s == n.name) {
            out = {float((n.rgba >> 24) & 255) / 255.0f, float((n.rgba >> 16) & 255) / 255.0f, float((n.rgba >> 8) & 255) / 255.0f, float(n.rgba & 255) / 255.0f};
            return true;
        }
    }
    if (s == "currentColor") { out = {0, 0, 0, -1}; return true; } // sentinel: ResolveCurrentColor swaps it for color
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
    if (s.starts_with("rgb(") || s.starts_with("rgba(") || s.starts_with("hsl(") || s.starts_with("hsla(")) {
        if (s.back() != ')') { return false; }
        const bool hsl = s.starts_with("hsl(") || s.starts_with("hsla(");
        std::string_view inner = s.substr(s.find('(') + 1);
        inner.remove_suffix(1);
        // legacy "rgb(1, 2, 3, 0.5)" and modern "rgb(255 0 0 / 50%)": channels at commas or spaces, alpha after /
        std::string_view alphaPart;
        const std::size_t slash = inner.find('/');
        if (slash != std::string_view::npos) {
            alphaPart = TrimAscii(inner.substr(slash + 1));
            inner = TrimAscii(inner.substr(0, slash));
        }
        const std::vector<std::string_view> parts = inner.find(',') != std::string_view::npos ? SplitCommas(inner) : SplitSpaces(inner);
        if (parts.size() < 3 || parts.size() > 4) { return false; }
        float c[3] = {0, 0, 0}, a = 1;
        bool alphaPercent = false;
        const std::string_view alpha = parts.size() == 4 ? parts[3] : alphaPart;
        if (!alpha.empty()) {
            alphaPercent = alpha.ends_with("%");
            const std::string_view num = alphaPercent ? alpha.substr(0, alpha.size() - 1) : alpha;
            if (!ParseNumber(num, a)) { return false; }
            if (alphaPercent) { a /= 100.0f; }
        }
        for (int i = 0; i < 3; ++i) {
            std::string_view p = TrimAscii(parts[i]);
            if (hsl) {
                if (i == 0) { // hue: a number (deg) or an angle
                    if (!ParseNumber(p, c[0]) && !ParseAngle(p, c[0])) { return false; }
                    continue;
                }
                bool percent = p.ends_with("%");
                if (percent) { p.remove_suffix(1); }
                if (!ParseNumber(p, c[i])) { return false; }
                if (!percent) { c[i] = std::clamp(c[i], 0.0f, 100.0f); } // (a bare number counts as its percentage)
                c[i] = std::clamp(c[i], 0.0f, 100.0f) / 100.0f;
                continue;
            }
            const bool percent = p.ends_with("%");
            if (percent) { p.remove_suffix(1); }
            if (!ParseNumber(p, c[i])) { return false; }
            if (percent) { c[i] = std::clamp(c[i], 0.0f, 100.0f) / 100.0f * 255.0f; }
        }
        if (hsl) {
            out = HslToRgb(c[0], c[1], c[2]);
        } else {
            out = {std::clamp(c[0], 0.0f, 255.0f) / 255.0f, std::clamp(c[1], 0.0f, 255.0f) / 255.0f, std::clamp(c[2], 0.0f, 255.0f) / 255.0f, 1};
        }
        out.a = std::clamp(a, 0.0f, 1.0f);
        return true;
    }
    return false;
}

bool ParseEdges(std::string_view s, Edges& out, const CssEnv& env) {
    const auto parts = SplitSpaces(s);
    float v[4];
    if (parts.empty() || parts.size() > 4) { return false; }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (!ParsePxEnv(parts[i], v[i], env)) { return false; }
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
        if (i == s.size() || (s[i] == ',' && depth == 0)) { out.push_back(TrimAscii(s.substr(start, i - start))), start = i + 1; }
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
bool ParseBorderShorthand(std::string_view value, float& width, Color& color, BorderStyle& style, const CssEnv& env) {
    bool none = false;
    for (std::string_view part : SplitSpaces(value)) {
        bool partNone = false;
        if (ParsePxEnv(part, width, env) || ParseBorderStyle(part, style, partNone) || ParseColor(part, color)) { none = none || partNone; continue; }
        if (part == "thin") { width = 1; } else if (part == "medium") { width = 3; } else if (part == "thick") { width = 5; } else { return false; }
    }
    if (none) { width = 0; }
    return true;
}
bool ParseShadows(std::string_view value, std::vector<Shadow>& out, bool box, const CssEnv& env) {
    out.clear();
    if (value == "none") { return true; }
    for (std::string_view one : SplitCommas(value)) {
        Shadow s;
        float len[4];
        int n = 0;
        for (std::string_view part : SplitSpaces(one)) {
            if (part == "inset") { NoteUnsupported("box-shadow: inset"); return false; }
            if (n < 4 && ParsePxEnv(part, len[n], env)) { ++n; }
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
        a = TrimAscii(a);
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
bool ParseShadows(std::string_view value, std::vector<Shadow>& out, bool box, const CssEnv& env);
/// filter / backdrop-filter: the colour functions as one matrix; blur() and drop-shadow() into `blur` / `drops`.
bool ParseFilter(std::string_view value, std::array<float, 20>& m, bool& any, float* blur = nullptr, std::vector<Shadow>* drops = nullptr, const CssEnv* env = nullptr) {
    m = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    any = false;
    if (blur) { *blur = 0; }
    if (drops) { drops->clear(); }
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
        const std::string_view name = fn.substr(0, open), arg = TrimAscii(fn.substr(open + 1, fn.size() - open - 2));
        if (name == "blur" && blur && env) { float px = 0; if (!ParsePxEnv(arg, px, *env)) { return false; } *blur = std::max(0.0f, px); continue; }
        if (name == "drop-shadow" && drops && env) { std::vector<Shadow> one; if (!ParseShadows(arg, one, false, *env)) { return false; } drops->insert(drops->end(), one.begin(), one.end()); continue; }
        if (name != "brightness" && name != "contrast" && name != "opacity" && name != "invert" && name != "grayscale" && name != "saturate" &&
            name != "sepia" && name != "hue-rotate") { NoteUnsupported("filter: " + std::string(name)); return false; }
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
bool ParseTracks(std::string_view value, std::vector<Track>& out, const CssEnv& env) {
    out.clear();
    if (value == "none") { return true; }
    for (std::string_view p : SplitSpaces(value)) {
        if (const std::string_view a = Args(p, "repeat"); !a.empty()) {
            const std::size_t comma = a.find(',');
            float n = 0;
            std::vector<Track> inner;
            if (comma == std::string_view::npos || !ParseNumber(TrimAscii(a.substr(0, comma)), n) || n < 1 || n > 64 || !ParseTracks(TrimAscii(a.substr(comma + 1)), inner, env)) { return false; } // (auto-fill / auto-fit: no)
            for (int i = 0; i < int(n); ++i) { out.insert(out.end(), inner.begin(), inner.end()); }
            continue;
        }
        if (const std::string_view a = Args(p, "minmax"); !a.empty()) { // the max side (an fr max: fr)
            const auto mm = SplitCommas(a);
            std::vector<Track> one;
            if (mm.size() != 2 || !ParseTracks(mm[1], one, env) || one.size() != 1) { return false; }
            out.push_back(one[0]);
            continue;
        }
        Track t;
        float v = 0;
        Length l;
        if (p.ends_with("fr") && ParseNumber(p.substr(0, p.size() - 2), v) && v >= 0) { t = {Track::Kind::Fr, v}; }
        else if (p == "auto" || p == "min-content" || p == "max-content") { t = {Track::Kind::Auto, 0}; }
        else if (ParseLength(p, l) && !l.IsAuto()) {
            if (l.unit == Length::Unit::Percent) { t = {Track::Kind::Percent, l.value}; }
            else { t = {Track::Kind::Px, l.Resolve(-1, -1, env)}; } // em / rem / vw / ... and calc() resolve here
            if (!std::isfinite(t.value)) { return false; }
        }
        else { return false; }
        out.push_back(t);
    }
    return true;
}
/// grid-column / grid-row: "2", "span 2", "1 / 3", "1 / span 2", "1 / -1", "auto".
bool ParseGridLine(std::string_view value, int& start, int& span) {
    const std::size_t slash = value.find('/');
    const std::string_view a = TrimAscii(value.substr(0, slash)), b = slash == std::string_view::npos ? std::string_view() : TrimAscii(value.substr(slash + 1));
    float n = 0;
    start = 0, span = 1;
    if (a.starts_with("span ")) { if (!ParseNumber(TrimAscii(a.substr(5)), n) || n < 1) { return false; } span = int(n); return b.empty(); }
    if (a != "auto") { if (!ParseNumber(a, n) || n == 0) { return false; } start = int(n); }
    if (b.empty()) { return true; }
    if (b.starts_with("span ")) { if (!ParseNumber(TrimAscii(b.substr(5)), n) || n < 1) { return false; } span = int(n); return true; }
    if (!ParseNumber(b, n) || n == 0) { return false; }
    const int end = int(n);
    if (start > 0 && end > start) { span = end - start; }
    else if (start > 0 && end < 0) { span = end; } // a negative span: up to that line from the end (SolveGrid)
    return true;
}

std::string FirstFamily(std::string_view list) {
    std::string_view f = TrimAscii(list.substr(0, list.find(',')));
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

/// The index of the ')' matching the '(' at `open`, or npos.
std::size_t MatchingParen(std::string_view s, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < s.size(); ++i) {
        depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
        if (depth == 0) { return i; }
    }
    return std::string_view::npos;
}

/// var(--name, fallback) substituted from the element's custom properties (inherited ones and the ones declared so
/// far, in cascade order). Returns "" when a var() cannot be resolved and has no fallback: the declaration is then
/// dropped, as CSS does (invalid at computed-value time). A substituted value may itself contain var().
std::string SubstituteVars(std::string_view value, const Style& st, int depth = 0) {
    if (depth > 8) { return {}; }
    std::string out;
    std::size_t i = 0;
    while (i <= value.size()) {
        const std::size_t at = value.find("var(", i);
        if (at == std::string_view::npos) { out += value.substr(i); break; }
        out += value.substr(i, at - i);
        const std::size_t end = MatchingParen(value, at + 3); // (the index OF the '(' - depth 1 -> 0)
        if (end == std::string_view::npos) { return {}; }
        const std::string_view inner = value.substr(at + 4, end - at - 4);
        const std::size_t comma = inner.find(','); // (a fallback with commas: everything after the first one)
        const std::string_view name = TrimAscii(comma == std::string_view::npos ? inner : inner.substr(0, comma));
        std::string resolved;
        if (st.custom && name.starts_with("--")) {
            if (const auto it = st.custom->find(name); it != st.custom->end()) { resolved = it->second; }
        }
        if (resolved.empty()) {
            if (comma == std::string_view::npos) { return {}; } // unresolved, no fallback
            resolved = SubstituteVars(TrimAscii(inner.substr(comma + 1)), st, depth + 1);
        }
        out += resolved;
        i = end + 1;
    }
    return out;
}

/// The property table (CSS Cascade 4): each property Apply knows, whether it inherits, and how to copy its
/// computed value between styles - what inheritance and the CSS-wide keywords (inherit / initial / unset / revert)
/// need. Shorthands copy all their longhands.
struct CssProperty {
    std::string_view name;
    bool inherited;
    void (*copy)(Style& d, const Style& s);
};
#define P(name, inherited, ...) CssProperty{name, inherited, [](Style& d, const Style& s) { __VA_ARGS__; }}
const CssProperty kProperties[] = {
    P("-webkit-user-select", false, d.userSelect = s.userSelect),
    P("accent-color", true, d.accentColor = s.accentColor),
    P("align-content", false, d.alignContent = s.alignContent, d.alignContentStretch = s.alignContentStretch),
    P("align-items", false, d.alignItems = s.alignItems),
    P("align-self", false, d.alignSelf = s.alignSelf),
    P("animation", false, d.animationName = s.animationName, d.animationDuration = s.animationDuration, d.animationDelay = s.animationDelay, d.animationIterations = s.animationIterations, d.animationAlternate = s.animationAlternate, d.animationReverse = s.animationReverse, d.animationForwards = s.animationForwards, d.animationPaused = s.animationPaused, d.animationEasing = s.animationEasing),
    P("animation-delay", false, d.animationDelay = s.animationDelay),
    P("animation-direction", false, d.animationAlternate = s.animationAlternate, d.animationReverse = s.animationReverse),
    P("animation-duration", false, d.animationDuration = s.animationDuration),
    P("animation-fill-mode", false, d.animationForwards = s.animationForwards),
    P("animation-iteration-count", false, d.animationIterations = s.animationIterations),
    P("animation-name", false, d.animationName = s.animationName),
    P("animation-play-state", false, d.animationPaused = s.animationPaused),
    P("animation-timing-function", false, d.animationEasing = s.animationEasing),
    P("aspect-ratio", false, d.aspectRatio = s.aspectRatio),
    P("background", false, d.background = s.background, d.backgrounds = s.backgrounds, d.backgroundSize = s.backgroundSize, d.backgroundSizeX = s.backgroundSizeX, d.backgroundSizeY = s.backgroundSizeY, d.backgroundPosition = s.backgroundPosition, d.repeatX = s.repeatX, d.repeatY = s.repeatY),
    P("background-color", false, d.background = s.background),
    P("background-image", false, d.backgrounds = s.backgrounds),
    P("background-position", false, d.backgroundPosition = s.backgroundPosition),
    P("background-repeat", false, d.repeatX = s.repeatX, d.repeatY = s.repeatY),
    P("background-size", false, d.backgroundSize = s.backgroundSize, d.backgroundSizeX = s.backgroundSizeX, d.backgroundSizeY = s.backgroundSizeY),
    P("border", false, d.border = s.border, d.borderColor = s.borderColor, d.borderStyle = s.borderStyle),
    P("border-bottom", false, d.border.bottom = s.border.bottom, d.borderColor[2] = s.borderColor[2]),
    P("border-bottom-color", false, d.borderColor[2] = s.borderColor[2]),
    P("border-bottom-left-radius", false, d.radius[3] = s.radius[3]),
    P("border-bottom-right-radius", false, d.radius[2] = s.radius[2]),
    P("border-bottom-width", false, d.border.bottom = s.border.bottom),
    P("border-color", false, d.borderColor = s.borderColor),
    P("border-left", false, d.border.left = s.border.left, d.borderColor[3] = s.borderColor[3]),
    P("border-left-color", false, d.borderColor[3] = s.borderColor[3]),
    P("border-left-width", false, d.border.left = s.border.left),
    P("border-radius", false, d.radius = s.radius),
    P("border-right", false, d.border.right = s.border.right, d.borderColor[1] = s.borderColor[1]),
    P("border-right-color", false, d.borderColor[1] = s.borderColor[1]),
    P("border-right-width", false, d.border.right = s.border.right),
    P("border-style", false, d.borderStyle = s.borderStyle),
    P("border-top", false, d.border.top = s.border.top, d.borderColor[0] = s.borderColor[0]),
    P("border-top-color", false, d.borderColor[0] = s.borderColor[0]),
    P("border-top-left-radius", false, d.radius[0] = s.radius[0]),
    P("border-top-right-radius", false, d.radius[1] = s.radius[1]),
    P("border-top-width", false, d.border.top = s.border.top),
    P("border-width", false, d.border = s.border),
    P("bottom", false, d.bottom = s.bottom),
    P("box-shadow", false, d.boxShadows = s.boxShadows),
    P("box-sizing", false, d.contentBox = s.contentBox),
    P("caret-color", true, d.caretColor = s.caretColor),
    P("clip-path", false, d.clipInset = s.clipInset, d.hasClip = s.hasClip, d.clipShape = s.clipShape, d.clipCx = s.clipCx, d.clipCy = s.clipCy, d.clipRx = s.clipRx, d.clipRy = s.clipRy, d.clipPoints = s.clipPoints),
    P("backdrop-filter", false, d.backdropBlur = s.backdropBlur, d.backdropMatrix = s.backdropMatrix, d.hasBackdrop = s.hasBackdrop),
    P("mask-image", false, d.mask = s.mask, d.hasMask = s.hasMask),
    P("mix-blend-mode", false, d.mixBlend = s.mixBlend),
    P("resize", false, d.resize = s.resize),
    P("writing-mode", true, d.writing = s.writing),
    P("color", true, d.color = s.color),
    P("column-gap", false, d.columnGap = s.columnGap),
    P("content", false, d.content = s.content, d.contentRaw = s.contentRaw),
    P("counter-reset", false, d.counterReset = s.counterReset),
    P("counter-increment", false, d.counterIncrement = s.counterIncrement),
    P("counter-set", false, d.counterSet = s.counterSet),
    P("quotes", true, d.quotes = s.quotes),
    P("cursor", true, d.cursor = s.cursor),
    P("direction", true, d.rtl = s.rtl),
    P("display", false, d.display = s.display, d.inlineLevel = s.inlineLevel),
    P("filter", false, d.filter = s.filter, d.hasFilter = s.hasFilter, d.filterBlur = s.filterBlur, d.dropShadows = s.dropShadows),
    P("flex", false, d.grow = s.grow, d.shrink = s.shrink, d.flexBasis = s.flexBasis),
    P("flex-basis", false, d.flexBasis = s.flexBasis),
    P("flex-direction", false, d.direction = s.direction, d.reverse = s.reverse),
    P("flex-grow", false, d.grow = s.grow),
    P("flex-shrink", false, d.shrink = s.shrink),
    P("flex-wrap", false, d.wrap = s.wrap),
    P("font", true, d.fontSize = s.fontSize, d.fontFamily = s.fontFamily, d.fontWeight = s.fontWeight, d.italic = s.italic, d.lineHeight = s.lineHeight, d.lineHeightPx = s.lineHeightPx),
    P("font-family", true, d.fontFamily = s.fontFamily),
    P("font-size", true, d.fontSize = s.fontSize),
    P("font-style", true, d.italic = s.italic),
    P("font-weight", true, d.fontWeight = s.fontWeight),
    P("font-variant", true, d.smallCaps = s.smallCaps),
    P("font-variant-caps", true, d.smallCaps = s.smallCaps),
    P("gap", false, d.rowGap = s.rowGap, d.columnGap = s.columnGap),
    P("grid-column", false, d.gridColumnStart = s.gridColumnStart, d.gridColumnSpan = s.gridColumnSpan),
    P("grid-gap", false, d.rowGap = s.rowGap, d.columnGap = s.columnGap),
    P("grid-row", false, d.gridRowStart = s.gridRowStart, d.gridRowSpan = s.gridRowSpan),
    P("grid-template-columns", false, d.gridColumns = s.gridColumns),
    P("grid-template-rows", false, d.gridRows = s.gridRows),
    P("grid-auto-rows", false, d.gridAutoRows = s.gridAutoRows),
    P("grid-template-areas", false, d.gridAreas = s.gridAreas),
    P("grid-area", false, d.gridArea = s.gridArea, d.gridRowStart = s.gridRowStart, d.gridRowSpan = s.gridRowSpan, d.gridColumnStart = s.gridColumnStart, d.gridColumnSpan = s.gridColumnSpan),
    P("text-decoration-thickness", false, d.decorationThickness = s.decorationThickness),
    P("text-underline-offset", true, d.underlineOffset = s.underlineOffset),
    P("text-align-last", true, d.textAlignLast = s.textAlignLast),
    P("tab-size", true, d.tabSize = s.tabSize),
    P("line-clamp", false, d.lineClamp = s.lineClamp),
    P("object-fit", false, d.objectFit = s.objectFit),
    P("font-synthesis", true, d.noSynthesis = s.noSynthesis),
    P("clip", false, d.hasClipRect = s.hasClipRect, d.clipRect[0] = s.clipRect[0], d.clipRect[1] = s.clipRect[1], d.clipRect[2] = s.clipRect[2], d.clipRect[3] = s.clipRect[3]),
    P("column-count", false, d.columnCount = s.columnCount),
    P("column-width", false, d.columnWidth = s.columnWidth),
    P("columns", false, d.columnCount = s.columnCount, d.columnWidth = s.columnWidth),
    P("container-type", false, d.containerType = s.containerType),
    P("container", false, d.containerType = s.containerType, d.containerName = s.containerName),
    P("background-clip", false, d.backgroundClip = s.backgroundClip),
    P("background-origin", false, d.backgroundOrigin = s.backgroundOrigin),
    P("list-style-position", true, d.listInside = s.listInside),
    P("list-style-image", true, (void)d, (void)s),
    P("scrollbar-width", false, d.scrollbarWidth = s.scrollbarWidth),
    P("scrollbar-color", true, d.scrollbarThumb = s.scrollbarThumb, d.scrollbarTrack = s.scrollbarTrack),
    P("scroll-margin", false, d.scrollMarginTop = s.scrollMarginTop),
    P("scroll-padding", false, d.scrollPaddingTop = s.scrollPaddingTop),
    P("object-position", false, d.objectPosition = s.objectPosition),
    P("text-wrap", true, d.textBalance = s.textBalance),
    P("grid-auto-flow", false, d.gridColumnFlow = s.gridColumnFlow, d.gridDense = s.gridDense),
    P("rotate", false, d.rotate = s.rotate),
    P("scale", false, d.scale = s.scale),
    P("translate", false, d.translate = s.translate),
    P("grid-auto-columns", false, d.gridAutoColumns = s.gridAutoColumns),
    P("height", false, d.height = s.height),
    P("inset", false, d.top = s.top, d.right = s.right, d.bottom = s.bottom, d.left = s.left),
    P("justify-content", false, d.justify = s.justify),
    P("justify-items", false, d.justifyItems = s.justifyItems),
    P("justify-self", false, d.justifySelf = s.justifySelf),
    P("left", false, d.left = s.left),
    P("letter-spacing", true, d.letterSpacing = s.letterSpacing),
    P("line-height", true, d.lineHeight = s.lineHeight, d.lineHeightPx = s.lineHeightPx),
    P("list-style", true, d.listStyle = s.listStyle),
    P("list-style-type", true, d.listStyle = s.listStyle),
    P("margin", false, d.margin = s.margin, d.marginAuto = s.marginAuto),
    P("margin-bottom", false, d.margin.bottom = s.margin.bottom, d.marginAuto = std::uint8_t((d.marginAuto & ~4) | (s.marginAuto & 4))),
    P("margin-left", false, d.margin.left = s.margin.left, d.marginAuto = std::uint8_t((d.marginAuto & ~8) | (s.marginAuto & 8))),
    P("margin-right", false, d.margin.right = s.margin.right, d.marginAuto = std::uint8_t((d.marginAuto & ~2) | (s.marginAuto & 2))),
    P("margin-top", false, d.margin.top = s.margin.top, d.marginAuto = std::uint8_t((d.marginAuto & ~1) | (s.marginAuto & 1))),
    P("float", false, d.floatSide = s.floatSide),
    P("clear", false, d.clearSide = s.clearSide),
    P("border-spacing", true, d.borderSpacingX = s.borderSpacingX, d.borderSpacingY = s.borderSpacingY),
    P("max-height", false, d.maxHeight = s.maxHeight),
    P("max-width", false, d.maxWidth = s.maxWidth),
    P("min-height", false, d.minHeight = s.minHeight),
    P("min-width", false, d.minWidth = s.minWidth),
    P("opacity", false, d.opacity = s.opacity),
    P("order", false, d.order = s.order),
    P("outline", false, d.outlineWidth = s.outlineWidth, d.outlineColor = s.outlineColor, d.outlineStyle = s.outlineStyle),
    P("outline-color", false, d.outlineColor = s.outlineColor),
    P("outline-offset", false, d.outlineOffset = s.outlineOffset),
    P("outline-style", false, d.outlineStyle = s.outlineStyle),
    P("outline-width", false, d.outlineWidth = s.outlineWidth),
    P("overflow", false, d.overflow = s.overflow),
    P("overflow-wrap", true, d.breakWords = s.breakWords),
    P("overflow-x", false, d.overflow = s.overflow),
    P("overflow-y", false, d.overflow = s.overflow),
    P("padding", false, d.padding = s.padding),
    P("padding-bottom", false, d.padding.bottom = s.padding.bottom),
    P("padding-left", false, d.padding.left = s.padding.left),
    P("padding-right", false, d.padding.right = s.padding.right),
    P("padding-top", false, d.padding.top = s.padding.top),
    P("place-items", false, d.alignItems = s.alignItems, d.justifyItems = s.justifyItems),
    P("pointer-events", true, d.pointerEvents = s.pointerEvents),
    P("position", false, d.position = s.position),
    P("right", false, d.right = s.right),
    P("row-gap", false, d.rowGap = s.rowGap),
    P("text-align", true, d.textAlign = s.textAlign, d.textJustify = s.textJustify),
    P("text-decoration", false, d.decoration = s.decoration, d.decorationColor = s.decorationColor),
    P("text-decoration-color", false, d.decorationColor = s.decorationColor),
    P("text-decoration-line", false, d.decoration = s.decoration),
    P("text-indent", true, d.textIndent = s.textIndent),
    P("text-overflow", false, d.ellipsis = s.ellipsis),
    P("text-shadow", true, d.textShadows = s.textShadows),
    P("text-transform", true, d.textTransform = s.textTransform),
    P("top", false, d.top = s.top),
    P("transform", false, d.translate = s.translate, d.scale = s.scale, d.rotate = s.rotate),
    P("transform-origin", false, d.originX = s.originX, d.originY = s.originY),
    P("transition", false, d.transitionDuration = s.transitionDuration, d.transitionDelay = s.transitionDelay, d.transitionMask = s.transitionMask, d.transitionEasing = s.transitionEasing),
    P("transition-delay", false, d.transitionDelay = s.transitionDelay),
    P("transition-duration", false, d.transitionDuration = s.transitionDuration),
    P("transition-property", false, d.transitionMask = s.transitionMask),
    P("transition-timing-function", false, d.transitionEasing = s.transitionEasing),
    P("user-select", false, d.userSelect = s.userSelect),
    P("visibility", true, d.visible = s.visible),
    P("white-space", true, d.whiteSpace = s.whiteSpace),
    P("vertical-align", false, d.verticalAlign = s.verticalAlign, d.verticalAlignPx = s.verticalAlignPx),
    P("width", false, d.width = s.width),
    P("word-break", true, d.breakWords = s.breakWords),
    P("word-spacing", true, d.wordSpacing = s.wordSpacing),
    P("word-wrap", true, d.breakWords = s.breakWords),
    P("z-index", false, d.zIndex = s.zIndex),
};
#undef P
const CssProperty* FindProperty(std::string_view name) {
    for (const CssProperty& p : kProperties) { if (p.name == name) { return &p; } } // (only for the CSS-wide keywords: rare)
    return nullptr;
}
const Style& InitialStyle() { static const Style s; return s; }

/// Properties that change nothing a 2D screen renderer draws: print / fragmentation, 3D-only, and hints.
bool NoVisualEffect(std::string_view p) {
    static constexpr std::string_view kNames[] = {
        "backface-visibility", "transform-style", "perspective", "perspective-origin", "contain", "will-change", "text-rendering",
        "font-kerning", "orphans", "widows", "break-inside", "break-before", "break-after", "page-break-inside", "page-break-before",
        "page-break-after", "hanging-punctuation", "overscroll-behavior", "overscroll-behavior-x", "overscroll-behavior-y", "touch-action",
        "interpolate-size", "view-transition-name", "isolation", "color-scheme", "print-color-adjust", "-webkit-print-color-adjust",
        "forced-color-adjust", "hyphens", "-webkit-hyphens", "mask-type", "-webkit-font-smoothing", "-moz-osx-font-smoothing",
        "text-size-adjust", "-webkit-text-size-adjust", "-webkit-tap-highlight-color", "speak", "scroll-behavior", "content-visibility",
        "font-optical-sizing", "image-orientation"};
    for (std::string_view n : kNames) { if (p == n) { return true; } }
    return false;
}

void Apply(Style& st, std::string_view property, std::string_view value, CssEnv& env);

/// Logical properties and shorthands that are other properties: rewritten (horizontal writing; inline-start = left,
/// or right when direction: rtl). Returns true when handled.
bool ApplyAlias(Style& st, std::string_view property, std::string_view value, CssEnv& env) {
    const char* start = st.rtl ? "right" : "left";
    const char* end = st.rtl ? "left" : "right";
    struct Map { std::string_view from; const char* to; };
    static const Map kSimple[] = {{"block-size", "height"}, {"inline-size", "width"}, {"min-block-size", "min-height"}, {"max-block-size", "max-height"},
                                  {"min-inline-size", "min-width"}, {"max-inline-size", "max-width"}, {"margin-block-start", "margin-top"},
                                  {"margin-block-end", "margin-bottom"}, {"padding-block-start", "padding-top"}, {"padding-block-end", "padding-bottom"},
                                  {"inset-block-start", "top"}, {"inset-block-end", "bottom"}, {"border-block-start", "border-top"},
                                  {"border-block-end", "border-bottom"}, {"-webkit-line-clamp", "line-clamp"}, {"word-wrap", "overflow-wrap"},
                                  {"grid-row-gap", "row-gap"}, {"grid-column-gap", "column-gap"}, {"grid-gap", "gap"}};
    for (const Map& m : kSimple) { if (property == m.from) { Apply(st, m.to, value, env); return true; } }
    auto side = [&](std::string_view prefix, const char* which) { return std::string(prefix) + which; };
    if (property == "margin-inline-start" || property == "padding-inline-start" || property == "border-inline-start") { Apply(st, side(property.substr(0, property.find('-') + 1), start), value, env); return true; }
    if (property == "margin-inline-end" || property == "padding-inline-end" || property == "border-inline-end") { Apply(st, side(property.substr(0, property.find('-') + 1), end), value, env); return true; }
    if (property == "inset-inline-start") { Apply(st, start, value, env); return true; }
    if (property == "inset-inline-end") { Apply(st, end, value, env); return true; }
    const auto parts = SplitSpaces(value);
    auto two = [&](const std::string& a, const std::string& b, bool) { // "x [y]": a gets x, b gets y (or x)
        if (parts.empty()) { return; }
        Apply(st, a, parts[0], env);
        Apply(st, b, parts.size() > 1 ? parts[1] : parts[0], env);
    };
    if (property == "margin-block" || property == "padding-block") { const std::string p(property.substr(0, property.find('-') + 1)); two(p + "top", p + "bottom", false); return true; }
    if (property == "margin-inline" || property == "padding-inline") { const std::string p(property.substr(0, property.find('-') + 1)); two(p + start, p + end, false); return true; }
    if (property == "inset-block") { two("top", "bottom", false); return true; }
    if (property == "inset-inline") { two(start, end, false); return true; }
    if (property == "border-block" || property == "border-inline") { // (the same border on both sides)
        const bool block = property == "border-block";
        Apply(st, block ? "border-top" : "border-left", value, env), Apply(st, block ? "border-bottom" : "border-right", value, env);
        return true;
    }
    if (property == "place-content") { two("align-content", "justify-content", false); return true; }
    if (property == "place-self") { two("align-self", "justify-self", false); return true; }
    if (property == "flex-flow") {
        for (std::string_view w : parts) { Apply(st, w.find("wrap") != std::string_view::npos ? "flex-wrap" : "flex-direction", w, env); }
        return true;
    }
    if (property == "grid-area") { // row-start / column-start / row-end / column-end
        std::vector<std::string> lines;
        std::size_t at = 0;
        const std::string v(value);
        while (true) { const std::size_t slash = v.find('/', at); lines.emplace_back(TrimAscii(std::string_view(v).substr(at, slash == std::string::npos ? std::string::npos : slash - at))); if (slash == std::string::npos) { break; } at = slash + 1; }
        if (lines.size() == 1 && !lines[0].empty() && !std::isdigit(static_cast<unsigned char>(lines[0][0])) && lines[0] != "auto" && !lines[0].starts_with("span")) { st.gridArea = lines[0]; return true; }
        Apply(st, "grid-row", lines[0] + (lines.size() > 2 ? " / " + lines[2] : ""), env);
        if (lines.size() > 1) { Apply(st, "grid-column", lines[1] + (lines.size() > 3 ? " / " + lines[3] : ""), env); }
        return true;
    }
    if (property == "rotate") { // individual transform properties (on top of transform)
        float a = 0;
        if (value == "none") { return true; }
        const std::string_view angle = parts.empty() ? value : parts.back();
        if (ParseAngle(angle, a)) { st.rotate += a; }
        return true;
    }
    if (property == "scale") {
        float a = 1, b = 1;
        if (value == "none" || parts.empty()) { return true; }
        auto num = [](std::string_view t, float& o) { if (t.ends_with("%")) { const bool ok = ParseNumber(t.substr(0, t.size() - 1), o); o /= 100; return ok; } return ParseNumber(t, o); };
        if (num(parts[0], a)) { b = parts.size() > 1 && num(parts[1], b) ? b : a; st.scale.x *= a, st.scale.y *= b; }
        return true;
    }
    if (property == "translate") {
        float a = 0, b = 0;
        if (value == "none" || parts.empty()) { return true; }
        if (ParsePxEnv(parts[0], a, env)) { st.translate.x += a; if (parts.size() > 1 && ParsePxEnv(parts[1], b, env)) { st.translate.y += b; } }
        return true;
    }
    return false;
}

void Apply(Style& st, std::string_view property, std::string_view value, CssEnv& env) {
    property = TrimAscii(property), value = TrimAscii(value);
    if (NoVisualEffect(property)) { return; }
    if (value != "inherit" && value != "initial" && value != "unset" && value != "revert" && value != "revert-layer" && value.find("var(") == std::string_view::npos &&
        ApplyAlias(st, property, value, env)) { return; }
    if (property == "all") { // every property but direction / unicode-bidi / custom ones
        if (value == "inherit" || value == "initial" || value == "unset" || value == "revert" || value == "revert-layer") {
            for (const CssProperty& p : kProperties) { if (p.name != "direction") { Apply(st, p.name, value, env); } }
        }
        return;
    }
    // CSS-wide keywords: the value comes from the parent (inherit), the initial style (initial), either by the property's
    // inheritance (unset), or the user-agent rules (revert: the cascade without the author's declarations)
    if (value == "inherit" || value == "initial" || value == "unset" || value == "revert" || value == "revert-layer") {
        const CssProperty* p = FindProperty(property);
        if (!p) { if (!property.starts_with("--")) { NoteUnsupported(property); } return; }
        const bool inherit = value == "inherit" || (value == "unset" && p->inherited);
        const Style* from = inherit ? (env.parent ? env.parent : &InitialStyle()) : (value == "initial" || value == "unset") ? &InitialStyle() : (env.ua ? env.ua : &InitialStyle());
        p->copy(st, *from);
        if (property == "font-size" || property == "font") { env.fontSize = st.fontSize; }
        return;
    }
    if (value.ends_with("!important")) { value = TrimAscii(value.substr(0, value.size() - 10)); } // accepted, not ranked
    if (property.starts_with("--")) { // a custom property: stored raw for var() (and inherited by the children)
        auto own = std::make_shared<std::map<std::string, std::string, std::less<>>>();
        if (st.custom) { *own = *st.custom; }
        (*own)[std::string(property)] = std::string(value);
        st.custom = std::move(own);
        return;
    }
    const std::string vars = SubstituteVars(value, st);
    if (vars.empty() && value.find("var(") != std::string_view::npos) { return; } // var() without a value: drop
    if (value.find("var(") != std::string_view::npos) { value = vars; }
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
    else if (property == "row-gap") { ParsePxEnv(value, st.rowGap, env); }
    else if (property == "column-gap") { ParsePxEnv(value, st.columnGap, env); }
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
        else if (ParseNumber(value, f) && f > 0) { st.lineHeight = f, st.lineHeightPx = 0; } // unitless: a multiple
        else if (ParsePxEnv(value, f, env) && f > 0) { st.lineHeightPx = f; } // em / rem / vw / vh (em: the own font size)
    }
    else if (property == "letter-spacing") { if (value == "normal") { st.letterSpacing = 0; } else { ParsePxEnv(value, st.letterSpacing, env); } }
    else if (property == "word-spacing") { if (value == "normal") { st.wordSpacing = 0; } else { ParsePxEnv(value, st.wordSpacing, env); } }
    else if (property == "text-indent") { ParsePxEnv(value, st.textIndent, env); }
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
            else if (part == "decimal" || part == "decimal-leading-zero") { st.listStyle = ListStyle::Decimal; }
            else if (part == "lower-alpha" || part == "lower-latin") { st.listStyle = ListStyle::LowerAlpha; }
            else if (part == "upper-alpha" || part == "upper-latin") { st.listStyle = ListStyle::UpperAlpha; }
            else if (part == "lower-roman") { st.listStyle = ListStyle::LowerRoman; }
            else if (part == "upper-roman") { st.listStyle = ListStyle::UpperRoman; }
            else if (part == "inside") { st.listInside = true; }
            else if (part == "outside") { st.listInside = false; }
        }
    }
    else if (property == "font-family") { st.fontFamily = FirstFamily(value); }
    else if (property == "font-weight") { ParseWeight(value, st.fontWeight); }
    else if (property == "font-style") { st.italic = value == "italic" || value.starts_with("oblique"); }
    else if (property == "font-variant" || property == "font-variant-caps") {
        if (value == "small-caps" || value == "all-small-caps") { st.smallCaps = true; }
        else if (value == "normal") { st.smallCaps = false; }
        else { NoteUnsupported("font-variant: " + std::string(value)); }
    }
    else if (property == "font") { // [style] [variant] [weight] size[/line-height] family
        const auto parts = SplitSpaces(value);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const std::string_view p = parts[i];
            if (p == "italic" || p == "oblique") { st.italic = true; continue; }
            if (p == "normal") { continue; }
            if (p == "small-caps") { st.smallCaps = true; continue; }
            if (ParseWeight(p, st.fontWeight)) { continue; }
            const std::size_t slash = p.find('/');
            CssEnv parentEnv = env;
            if (env.parent) { parentEnv.fontSize = env.parent->fontSize; } // (em / % sizes: the parent's, as font-size)
            if (ParsePxEnv(p.substr(0, slash), f, parentEnv, parentEnv.fontSize) && f > 0) {
                st.fontSize = f;
                if (slash != std::string_view::npos) { Apply(st, "line-height", p.substr(slash + 1), env); }
                const std::size_t rest = value.find(p) + p.size();
                st.fontFamily = FirstFamily(value.substr(rest));
                break;
            }
        }
    }
    else if (property == "position") { st.position = value == "absolute" || value == "fixed" ? Position::Absolute : value == "relative" || value == "sticky" ? Position::Relative : Position::Static; }
    else if (property == "top") { ParseLength(value, st.top); }
    else if (property == "left") { ParseLength(value, st.left); }
    else if (property == "right") { ParseLength(value, st.right); }
    else if (property == "bottom") { ParseLength(value, st.bottom); }
    else if (property == "display") { // outer + inner type (Display: in documents without a doctype, flow types act as flex)
        static constexpr std::pair<std::string_view, std::pair<Display, bool>> kDisplays[] = {
            {"none", {Display::None, false}}, {"flex", {Display::Flex, false}}, {"inline-flex", {Display::Flex, true}},
            {"grid", {Display::Grid, false}}, {"inline-grid", {Display::Grid, true}}, {"block", {Display::Block, false}},
            {"inline", {Display::Inline, true}}, {"inline-block", {Display::InlineBlock, true}}, {"list-item", {Display::ListItem, false}},
            {"flow-root", {Display::FlowRoot, false}}, {"contents", {Display::Inline, true}}, {"table", {Display::Table, false}},
            {"table-row", {Display::TableRow, false}}, {"table-cell", {Display::TableCell, false}}, {"inline-table", {Display::Table, true}},
            {"run-in", {Display::Block, false}}, {"table-row-group", {Display::TableRowGroup, false}}, {"table-header-group", {Display::TableRowGroup, false}},
            {"table-footer-group", {Display::TableRowGroup, false}}, {"table-caption", {Display::Block, false}}, {"table-column", {Display::None, false}},
            {"table-column-group", {Display::None, false}},
        };
        for (const auto& [name, d] : kDisplays) {
            if (value == name) { st.display = d.first, st.inlineLevel = d.second; break; }
        }
    }
    else if (property == "border-spacing") {
        const auto parts = SplitSpaces(value);
        float a = 0, b = 0;
        if (parts.size() == 1 && ParsePxEnv(parts[0], a, env)) { st.borderSpacingX = st.borderSpacingY = std::max(0.0f, a); }
        else if (parts.size() == 2 && ParsePxEnv(parts[0], a, env) && ParsePxEnv(parts[1], b, env)) { st.borderSpacingX = std::max(0.0f, a), st.borderSpacingY = std::max(0.0f, b); }
    }
    else if (property == "border-collapse") { if (value == "collapse") { st.borderSpacingX = st.borderSpacingY = 0; } }
    else if (property == "table-layout" || property == "caption-side" || property == "empty-cells") {} // (auto layout; captions on top; cells always drawn)
    else if (property == "float") { st.floatSide = value == "left" || value == "inline-start" ? 1 : value == "right" || value == "inline-end" ? 2 : 0; }
    else if (property == "clear") { st.clearSide = value == "left" || value == "inline-start" ? 1 : value == "right" || value == "inline-end" ? 2 : value == "both" ? 3 : 0; }
    else if (property == "vertical-align") {
        static constexpr std::pair<std::string_view, VerticalAlign> kAligns[] = {
            {"baseline", VerticalAlign::Baseline}, {"middle", VerticalAlign::Middle}, {"top", VerticalAlign::Top}, {"bottom", VerticalAlign::Bottom},
            {"text-top", VerticalAlign::TextTop}, {"text-bottom", VerticalAlign::TextBottom}, {"sub", VerticalAlign::Sub}, {"super", VerticalAlign::Super},
        };
        bool known = false;
        for (const auto& [name, a] : kAligns) { if (value == name) { st.verticalAlign = a, known = true; } }
        Length l;
        if (!known && ParseLength(value, l) && !l.IsAuto()) { st.verticalAlign = VerticalAlign::Length, st.verticalAlignPx = l.Resolve(st.lineHeightPx > 0 ? st.lineHeightPx : st.fontSize * (st.lineHeight > 0 ? st.lineHeight : 1.2f), 0, env); }
    }
    else if (property == "grid-template-columns") { ParseTracks(value, st.gridColumns, env); }
    else if (property == "grid-template-rows") { ParseTracks(value, st.gridRows, env); }
    else if (property == "grid-auto-rows") { ParseTracks(value, st.gridAutoRows, env); }
    else if (property == "text-decoration-thickness") { st.decorationThickness = value == "auto" || value == "from-font" ? -1.0f : ParsePxEnv(value, f, env, st.fontSize) ? f : st.decorationThickness; }
    else if (property == "text-underline-offset") { st.underlineOffset = value == "auto" ? -1.0f : ParsePxEnv(value, f, env, st.fontSize) ? f : st.underlineOffset; }
    else if (property == "text-align-last") { st.textAlignLast = value == "start" || value == "left" ? 1 : value == "center" ? 2 : value == "end" || value == "right" ? 3 : value == "justify" ? 4 : 0; }
    else if (property == "tab-size" || property == "-moz-tab-size") { if (ParseNumber(value, f)) { st.tabSize = std::uint8_t(std::clamp(f, 0.0f, 32.0f)); } }
    else if (property == "background-clip" || property == "-webkit-background-clip" || property == "background-origin") {
        const auto first = SplitCommas(value).empty() ? value : TrimAscii(SplitCommas(value)[0]);
        const std::uint8_t v = first == "padding-box" ? 1 : first == "content-box" ? 2 : first == "text" ? 3 : 0;
        if (property == "background-origin") { st.backgroundOrigin = std::min<std::uint8_t>(v, 2); } else { st.backgroundClip = v; }
    }
    else if (property == "list-style-position") { st.listInside = value == "inside"; }
    else if (property == "list-style-image") { if (value != "none") { NoteUnsupported("list-style-image: url"); } }
    else if (property == "scrollbar-width") { st.scrollbarWidth = value == "none" ? 0.0f : value == "thin" ? 2.0f : 4.0f; }
    else if (property == "scrollbar-color") {
        const auto p = SplitSpaces(value);
        if (p.size() == 2) { ParseColor(p[0], st.scrollbarThumb), ParseColor(p[1], st.scrollbarTrack); }
        else if (value == "auto") { st.scrollbarThumb = {1, 1, 1, 0.35f}, st.scrollbarTrack = {}; }
    }
    else if (property == "scroll-margin" || property == "scroll-margin-top" || property == "scroll-margin-block-start" || property == "scroll-margin-block") {
        const auto p = SplitSpaces(value);
        if (!p.empty() && ParsePxEnv(p[0], f, env, st.fontSize)) { st.scrollMarginTop = f; }
    }
    else if (property == "scroll-padding" || property == "scroll-padding-top" || property == "scroll-padding-block-start" || property == "scroll-padding-block") {
        const auto p = SplitSpaces(value);
        if (!p.empty() && ParsePxEnv(p[0], f, env, st.fontSize)) { st.scrollPaddingTop = f; }
    }
    else if (property.starts_with("scroll-margin-") || property.starts_with("scroll-padding-")) {} // (the other sides: ScrollIntoView aligns the top)
    else if (property == "font-synthesis") { st.noSynthesis = value.find("weight") == std::string_view::npos; } // (only faux bold is synthesised)
    else if (property == "font-synthesis-weight") { st.noSynthesis = value == "none"; }
    else if (property == "font-synthesis-style" || property == "font-synthesis-small-caps") {}
    else if (property == "clip") { // (legacy, absolutely positioned boxes) rect(t, r, b, l) / rect(t r b l); auto = that edge of the box
        st.hasClipRect = false;
        if (value.starts_with("rect(") && value.back() == ')') {
            std::string_view in = value.substr(5, value.size() - 6);
            auto parts = in.find(',') != std::string_view::npos ? SplitCommas(in) : SplitSpaces(in);
            if (parts.size() == 4) {
                bool ok = true;
                for (int k = 0; k < 4; ++k) {
                    const std::string_view w = TrimAscii(parts[std::size_t(k)]);
                    if (w == "auto") { st.clipRect[k] = Length{}; } else { ok = ok && ParseLength(w, st.clipRect[k]); }
                }
                st.hasClipRect = ok;
            }
        }
    }
    else if (property == "column-count") { st.columnCount = value == "auto" ? 0 : ParseNumber(value, f) ? std::uint8_t(std::clamp(f, 0.0f, 32.0f)) : st.columnCount; }
    else if (property == "column-width") { st.columnWidth = value == "auto" ? -1.0f : ParsePxEnv(value, f, env, st.fontSize) ? f : st.columnWidth; }
    else if (property == "columns") {
        st.columnCount = 0, st.columnWidth = -1;
        for (std::string_view w : SplitSpaces(value)) {
            if (w == "auto") { continue; }
            if (ParsePxEnv(w, f, env, st.fontSize) && !std::isdigit(static_cast<unsigned char>(w.back()))) { st.columnWidth = f; }
            else if (ParseNumber(w, f)) { st.columnCount = std::uint8_t(std::clamp(f, 0.0f, 32.0f)); }
        }
    }
    else if (property == "column-rule" || property == "column-rule-color" || property == "column-rule-width" || property == "column-rule-style" || property == "column-fill" || property == "column-span") {} // (rules between columns: not drawn)
    else if (property == "container-type") { st.containerType = value == "inline-size" ? 1 : value == "size" ? 2 : 0; }
    else if (property == "container-name") { st.containerName = value == "none" ? std::string() : std::string(value); }
    else if (property == "container") { // name / type
        const std::size_t slash = value.find('/');
        st.containerName = std::string(TrimAscii(value.substr(0, slash)));
        if (st.containerName == "none") { st.containerName.clear(); }
        const std::string_view type = slash == std::string_view::npos ? std::string_view{} : TrimAscii(value.substr(slash + 1));
        st.containerType = type == "inline-size" ? 1 : type == "size" ? 2 : 0;
    }
    else if (property == "background-blend-mode" || property == "box-decoration-break" || property == "-webkit-box-decoration-break" || property == "field-sizing" ||
             property == "font-feature-settings" || property == "font-variant-numeric" || property == "font-stretch" || property == "font-width" || property == "image-rendering" ||
             property == "scroll-snap-type" || property == "scroll-snap-align" || property == "shape-outside" || property == "text-emphasis" || property == "text-emphasis-style" ||
             property == "unicode-bidi" || property == "anchor-name" || property == "position-anchor" || property == "border-image" || property == "border-image-source" ||
             property == "font-variant-ligatures" || property == "font-variant-east-asian") {
        // known but not drawn: their initial values are what the engine does anyway, other values are reported
        static constexpr std::string_view kDefault[] = {"normal", "none", "auto", "slice", "fixed", "isolate", "100%", "initial"};
        bool initial = false;
        for (std::string_view d : kDefault) { initial = initial || value == d; }
        if (!initial) { NoteUnsupported(std::string(property) + ": " + std::string(value.substr(0, 24))); }
    }
    else if (property == "background-attachment") { if (value.find("fixed") != std::string_view::npos) { NoteUnsupported("background-attachment: fixed"); } }
    else if (property == "object-fit") { st.objectFit = value == "contain" ? 1 : value == "cover" ? 2 : value == "none" ? 3 : value == "scale-down" ? 4 : 0; }
    else if (property == "object-position") {
        const auto p = SplitSpaces(value);
        auto frac = [&](std::string_view w, bool vertical, float& out) {
            if (w == "center") { out = 0.5f; return true; }
            if (w == (vertical ? "top" : "left")) { out = 0; return true; }
            if (w == (vertical ? "bottom" : "right")) { out = 1; return true; }
            if (w.ends_with("%") && ParseNumber(w.substr(0, w.size() - 1), out)) { out /= 100; return true; }
            return false;
        };
        Vec2 pos{0.5f, 0.5f};
        if (!p.empty()) {
            const bool swap = p[0] == "top" || p[0] == "bottom";
            if (!frac(p[0], swap, swap ? pos.y : pos.x)) { /* keep */ }
            if (p.size() > 1) { (void)frac(p[1], !swap, swap ? pos.x : pos.y); }
        }
        st.objectPosition = pos;
    }
    else if (property == "line-clamp") { st.lineClamp = value == "none" ? 0 : ParseNumber(value, f) ? std::uint16_t(std::clamp(f, 0.0f, 1000.0f)) : st.lineClamp; }
    else if (property == "text-wrap" || property == "text-wrap-style") { st.textBalance = value.find("balance") != std::string_view::npos; if (value.find("nowrap") != std::string_view::npos) { st.whiteSpace = WhiteSpace::NoWrap; } }
    else if (property == "text-wrap-mode") { if (value == "nowrap") { st.whiteSpace = WhiteSpace::NoWrap; } }
    else if (property == "grid-auto-flow") { st.gridColumnFlow = value.find("column") != std::string_view::npos, st.gridDense = value.find("dense") != std::string_view::npos; }
    else if (property == "grid-template-areas") { // "a a" "b c": quoted rows
        st.gridAreas.clear();
        for (std::size_t at = 0; (at = value.find_first_of("\"'", at)) != std::string_view::npos;) {
            const std::size_t close = value.find(value[at], at + 1);
            if (close == std::string_view::npos) { break; }
            st.gridAreas.emplace_back(value.substr(at + 1, close - at - 1));
            at = close + 1;
        }
    }
    else if (property == "grid-auto-columns") { ParseTracks(value, st.gridAutoColumns, env); }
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
        if (!p.empty() && ParsePxEnv(p[0], st.rowGap, env)) { st.columnGap = st.rowGap; if (p.size() > 1) { ParsePxEnv(p[1], st.columnGap, env); } }
    }
    else if (property == "margin") { // "auto" sides: 0 px plus a marginAuto bit
        const auto parts = SplitSpaces(value);
        std::string fixed;
        std::uint8_t autos = 0;
        static constexpr std::uint8_t kSideBits[4][4] = {{15, 0, 0, 0}, {5, 10, 0, 0}, {1, 10, 4, 0}, {1, 2, 4, 8}}; // (1..4 values)
        for (std::size_t k = 0; k < parts.size() && k < 4; ++k) {
            if (parts[k] == "auto") { autos |= kSideBits[parts.size() - 1][k], fixed += "0 "; } else { fixed += std::string(parts[k]) + " "; }
        }
        if (parts.size() >= 1 && parts.size() <= 4 && ParseEdges(fixed, st.margin, env)) { st.marginAuto = autos; }
    }
    else if (property == "padding") { ParseEdges(value, st.padding, env); }
    else if (property == "margin-top") { if (value == "auto") { st.margin.top = 0, st.marginAuto |= 1; } else if (ParsePxEnv(value, st.margin.top, env)) { st.marginAuto &= std::uint8_t(~1); } }
    else if (property == "margin-right") { if (value == "auto") { st.margin.right = 0, st.marginAuto |= 2; } else if (ParsePxEnv(value, st.margin.right, env)) { st.marginAuto &= std::uint8_t(~2); } }
    else if (property == "margin-bottom") { if (value == "auto") { st.margin.bottom = 0, st.marginAuto |= 4; } else if (ParsePxEnv(value, st.margin.bottom, env)) { st.marginAuto &= std::uint8_t(~4); } }
    else if (property == "margin-left") { if (value == "auto") { st.margin.left = 0, st.marginAuto |= 8; } else if (ParsePxEnv(value, st.margin.left, env)) { st.marginAuto &= std::uint8_t(~8); } }
    else if (property == "padding-top") { ParsePxEnv(value, st.padding.top, env); }
    else if (property == "padding-right") { ParsePxEnv(value, st.padding.right, env); }
    else if (property == "padding-bottom") { ParsePxEnv(value, st.padding.bottom, env); }
    else if (property == "padding-left") { ParsePxEnv(value, st.padding.left, env); }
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
                    else if (part.find("repeat") != std::string_view::npos) { Apply(st, "background-repeat", part, env); }
                }
            }
        }
        st.backgrounds = std::move(images);
    }
    else if (property == "color") { ParseColor(value, st.color); }
    else if (property == "border") { // "2px solid #fff": any order; "none"
        float w = st.border.top;
        Color col = st.borderColor[0];
        if (ParseBorderShorthand(value, w, col, st.borderStyle, env)) { st.border = {w, w, w, w}, st.borderColor = {col, col, col, col}; }
    }
    else if (property == "border-top" || property == "border-right" || property == "border-bottom" || property == "border-left") {
        const int side = property == "border-top" ? 0 : property == "border-right" ? 1 : property == "border-bottom" ? 2 : 3;
        float* widths[4] = {&st.border.top, &st.border.right, &st.border.bottom, &st.border.left};
        float w = *widths[side];
        Color col = st.borderColor[side];
        if (ParseBorderShorthand(value, w, col, st.borderStyle, env)) { *widths[side] = w, st.borderColor[side] = col; }
    }
    else if (property == "border-width") { ParseEdges(value, st.border, env); }
    else if (property == "border-top-width") { ParsePxEnv(value, st.border.top, env); }
    else if (property == "border-right-width") { ParsePxEnv(value, st.border.right, env); }
    else if (property == "border-bottom-width") { ParsePxEnv(value, st.border.bottom, env); }
    else if (property == "border-left-width") { ParsePxEnv(value, st.border.left, env); }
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
        if (ParseEdges(TrimAscii(value.substr(0, value.find('/'))), e, env)) { st.radius = {e.top, e.right, e.bottom, e.left}; }
    }
    else if (property == "border-top-left-radius") { ParsePxEnv(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[0], env); }
    else if (property == "border-top-right-radius") { ParsePxEnv(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[1], env); }
    else if (property == "border-bottom-right-radius") { ParsePxEnv(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[2], env); }
    else if (property == "border-bottom-left-radius") { ParsePxEnv(SplitSpaces(value).empty() ? value : SplitSpaces(value)[0], st.radius[3], env); }
    else if (property == "outline") { ParseBorderShorthand(value, st.outlineWidth, st.outlineColor, st.outlineStyle, env); }
    else if (property == "outline-width") { ParsePxEnv(value, st.outlineWidth, env); }
    else if (property == "outline-color") { ParseColor(value, st.outlineColor); }
    else if (property == "outline-style") { bool none = false; if (ParseBorderStyle(value, st.outlineStyle, none) && none) { st.outlineWidth = 0; } }
    else if (property == "outline-offset") { ParsePxEnv(value, st.outlineOffset, env); }
    else if (property == "box-shadow") { std::vector<Shadow> s; if (ParseShadows(value, s, true, env)) { st.boxShadows = std::move(s); } }
    else if (property == "text-shadow") { std::vector<Shadow> s; if (ParseShadows(value, s, false, env)) { st.textShadows = std::move(s); } }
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
    else if (property == "filter") { ParseFilter(value, st.filter, st.hasFilter, &st.filterBlur, &st.dropShadows, &env); }
    else if (property == "backdrop-filter" || property == "-webkit-backdrop-filter") {
        std::vector<Shadow> ignored;
        st.hasBackdrop = ParseFilter(value, st.backdropMatrix, st.hasBackdrop, &st.backdropBlur, &ignored, &env) && value != "none";
    }
    else if (property == "clip-path") {
        st.hasClip = false, st.clipShape = 0, st.clipPoints.clear();
        auto at = [&](std::string_view rest) { // "... at x y"
            const std::size_t a = rest.find(" at ");
            if (a == std::string_view::npos && !rest.starts_with("at ")) { return rest; }
            const auto pos = SplitSpaces(rest.substr(rest.starts_with("at ") ? 3 : a + 4));
            auto frac = [](std::string_view w, Length& l) {
                if (w == "left" || w == "top") { l = Length::Percent(0); } else if (w == "right" || w == "bottom") { l = Length::Percent(100); }
                else if (w == "center") { l = Length::Percent(50); } else { (void)ParseLength(w, l); }
            };
            if (!pos.empty()) { frac(pos[0], st.clipCx); }
            if (pos.size() > 1) { frac(pos[1], st.clipCy); } else { st.clipCy = Length::Percent(50); }
            return rest.starts_with("at ") ? std::string_view{} : rest.substr(0, a);
        };
        if (value == "none") {}
        else if (const std::string_view a = Args(value, "inset"); !a.empty() && ParseEdges(TrimAscii(a.substr(0, a.find(" round"))), st.clipInset, env)) { st.hasClip = true; }
        else if (std::string_view c = Args(value, "circle"); !c.empty() || value == "circle()") {
            st.clipCx = st.clipCy = Length::Percent(50), st.clipRx = {};
            c = TrimAscii(at(c));
            if (!c.empty() && c != "closest-side") { if (c == "farthest-side") { st.clipRx = Length::Percent(-1); } else { (void)ParseLength(c, st.clipRx); } }
            st.clipRy = st.clipRx, st.clipShape = 1;
        }
        else if (std::string_view e = Args(value, "ellipse"); !e.empty() || value == "ellipse()") {
            st.clipCx = st.clipCy = Length::Percent(50), st.clipRx = st.clipRy = {};
            const auto r = SplitSpaces(TrimAscii(at(e)));
            if (r.size() >= 1) { (void)ParseLength(r[0], st.clipRx); }
            if (r.size() >= 2) { (void)ParseLength(r[1], st.clipRy); }
            st.clipShape = 2;
        }
        else if (std::string_view g = Args(value, "polygon"); !g.empty()) {
            for (std::string_view pt : SplitCommas(g)) {
                const auto xy = SplitSpaces(pt);
                if (xy.size() != 2) { continue; } // ("nonzero" / "evenodd" fill rules: ignored)
                Length x, y;
                if (ParseLength(xy[0], x) && ParseLength(xy[1], y)) { st.clipPoints.push_back({x, y}); }
            }
            st.clipShape = st.clipPoints.size() >= 3 ? 3 : 0;
        }
        else { NoteUnsupported("clip-path: " + std::string(value.substr(0, value.find('(')))); }
    }
    else if (property == "mask-image" || property == "-webkit-mask-image" || property == "mask") {
        st.hasMask = false;
        BackgroundLayer layer;
        if (value == "none") {}
        else if (ParseBackgroundLayer(value, layer) && layer.kind != BackgroundLayer::Kind::Image) { st.mask = std::move(layer), st.hasMask = true; }
        else { NoteUnsupported(std::string(property) + ": " + std::string(value.substr(0, value.find('(')))); }
    }
    else if (property == "mix-blend-mode") {
        if (value == "normal") { st.mixBlend = 0; }
        else if (value == "screen" || value == "lighten" || value == "plus-lighter" || value == "color-dodge" || value == "plus") { st.mixBlend = 1; }
        else if (value == "multiply" || value == "darken" || value == "color-burn") { st.mixBlend = 2; }
        else { NoteUnsupported("mix-blend-mode: " + std::string(value)); }
    }
    else if (property == "resize") {
        st.resize = value == "both" ? 1 : (value == "horizontal" || value == "inline") ? 2 : (value == "vertical" || value == "block") ? 3 : 0;
    }
    else if (property == "writing-mode") {
        st.writing = (value == "vertical-rl" || value == "sideways-rl" || value == "tb-rl" || value == "tb") ? 1 : (value == "vertical-lr" || value == "sideways-lr") ? 2 : 0;
    }
    else if (property == "transform") {
        st.translate = {}, st.scale = {1, 1}, st.rotate = 0;
        if (value != "none") {
            for (std::string_view fn : SplitSpaces(value)) {
                const std::size_t open = fn.find('(');
                if (open == std::string_view::npos || fn.back() != ')') { break; }
                const std::string_view name = fn.substr(0, open);
                const auto args = SplitCommas(fn.substr(open + 1, fn.size() - open - 2));
                float a = 0, b = 0;
                if ((name == "translate" || name == "translateX") && ParsePxEnv(args[0], a, env)) { st.translate.x += a; if (args.size() > 1 && ParsePxEnv(args[1], b, env)) { st.translate.y += b; } }
                else if (name == "translateY" && ParsePxEnv(args[0], a, env)) { st.translate.y += a; }
                else if (name == "scale" && ParseNumber(args[0], a)) { st.scale.x *= a, st.scale.y *= args.size() > 1 && ParseNumber(args[1], b) ? b : a; }
                else if (name == "scaleX" && ParseNumber(args[0], a)) { st.scale.x *= a; }
                else if (name == "scaleY" && ParseNumber(args[0], a)) { st.scale.y *= a; }
                else if (name == "rotate" || name == "rotateZ") { st.rotate += ParseAngle(args[0], f) ? f : 0.0f; } // (degrees; composed translate -> rotate -> scale)
                else { NoteUnsupported("transform: " + std::string(name)); } // rotateX / rotateY / skew / matrix / 3D: no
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
    else if (property == "font-size") { // em / % here are the parent's size (CSS): env.fontSize still holds the inherited one
        Length l;
        if (ParseLength(value, l) && !l.IsAuto()) {
            // (the parent's size, not this element's current one: a user-agent "h1 { font-size: 2em }" followed by an
            // author "h1 { font-size: 2em }" is 2em of the parent, not 4em)
            const float base = env.parent ? env.parent->fontSize : st.fontSize;
            const float px = l.unit == Length::Unit::Percent ? base * l.value * 0.01f : l.Resolve(-1, -1, CssEnv{base, env.rootFontSize, env.viewport});
            if (px > 0 && std::isfinite(px)) { st.fontSize = px; }
        }
    }
    else if (property == "text-align") {
        st.textAlign = value == "center" ? TextAlign::Center : (value == "right" || value == "end") ? TextAlign::End : TextAlign::Start;
        st.textJustify = value == "justify";
    }
    else if (property == "content") { // ::before / ::after text; ComputeStyles moves it onto the generated box
        st.contentRaw.clear();
        if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front() && value.find(value.front(), 1) == value.size() - 1) { st.content = std::string(value.substr(1, value.size() - 2)); }
        else if (value == "none" || value == "normal") { st.content.clear(); }
        else { st.content.clear(), st.contentRaw = std::string(value); } // (strings, counter(), counters(), attr(), quotes: in document order)
    }
    else if (property == "counter-reset" || property == "counter-increment" || property == "counter-set") {
        auto& list = property == "counter-reset" ? st.counterReset : property == "counter-increment" ? st.counterIncrement : st.counterSet;
        list.clear();
        if (value != "none") {
            const auto p = SplitSpaces(value);
            for (std::size_t k = 0; k < p.size(); ++k) {
                int n = property == "counter-increment" ? 1 : 0;
                if (k + 1 < p.size() && ParseNumber(p[k + 1], f)) { n = int(f); list.push_back({std::string(p[k]), n}); ++k; }
                else { list.push_back({std::string(p[k]), n}); }
            }
        }
    }
    else if (property == "quotes") {
        st.quotes.clear();
        if (value != "auto" && value != "none") {
            for (std::size_t at = 0; (at = value.find_first_of("\"'", at)) != std::string_view::npos;) {
                const std::size_t close = value.find(value[at], at + 1);
                if (close == std::string_view::npos) { break; }
                st.quotes.emplace_back(value.substr(at + 1, close - at - 1));
                at = close + 1;
            }
        } else if (value == "none") { st.quotes = {"", ""}; }
    }
    else if (property == "opacity") { if (ParseNumber(value, f)) { st.opacity = std::clamp(f, 0.0f, 1.0f); } }
    else { NoteUnsupported(property); }
}

/// One declaration block, parsed (CssSyntax). A font-size declaration in the block is applied first and updates
/// `env`, so the lengths in em below it resolve against the element's own size (CSS); a font-size in em resolves
/// against the parent. `important`: apply only the !important declarations (the cascade's second pass), else only
/// the normal ones.
template <class D>
void ApplyDecls(Style& st, const std::vector<D>& decls, CssEnv& env, bool important) {
    const D* fontSize = nullptr;
    for (const D& d : decls) { if (d.important == important && d.name == "font-size") { fontSize = &d; } }
    if (fontSize) {
        Apply(st, "font-size", fontSize->value, env);
        env.fontSize = st.fontSize;
    }
    for (const D& d : decls) {
        if (d.important == important && d.name != "font-size") { Apply(st, d.name, d.value, env); }
    }
}

struct ParsedDecl { std::string name, value; bool important = false; };
/// Declarations as CSS text (a style attribute): tokenised and parsed as a browser does; names lower-cased
/// (custom properties keep their case), values in canonical text.
std::vector<ParsedDecl> ToParsed(std::vector<css::Declaration> decls) {
    std::vector<ParsedDecl> out;
    for (css::Declaration& d : decls) {
        ParsedDecl p;
        p.name = std::move(d.name);
        if (!p.name.starts_with("--")) { for (char& c : p.name) { c = char(std::tolower(static_cast<unsigned char>(c))); } }
        p.value = css::Serialize(d.value), p.important = d.important;
        out.push_back(std::move(p));
    }
    return out;
}
std::vector<ParsedDecl> ParseDecls(std::string_view text) { return ToParsed(css::ParseDeclarationList(text)); }

/// Atoms of a compound selector run until one of these (names, :not(...), [attr=value] contents skipped by callers).
bool IsSelectorBreak(char c) {
    return c == '.' || c == '#' || c == ':' || c == '[' || c == ']' || c == '(' || c == ')' || c == '>' || c == ',' ||
           std::isspace(static_cast<unsigned char>(c)) != 0;
}
std::size_t SkipSelectorAtom(std::string_view sel, std::size_t i) {
    while (i < sel.size() && !IsSelectorBreak(sel[i])) { ++i; }
    return i;
}
/// The index of the ')' matching the '(' at `open`, or npos.
std::size_t MatchParenSel(std::string_view s, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < s.size(); ++i) {
        depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
        if (depth == 0) { return i; }
    }
    return std::string_view::npos;
}

/// Specificity of one complex selector: (ids, classes + attribute selectors + pseudo-classes, tags) packed in one
/// number. A pseudo-element (::before / ::after) counts as a tag; :not() as its most specific argument (CSS).
int Specificity(std::string_view sel) {
    int ids = 0, classes = 0, tags = 0;
    bool start = true; // at the start of a compound a bare name is a tag
    for (std::size_t i = 0; i < sel.size();) {
        const char c = sel[i];
        if (c == '#') { ++ids, i = SkipSelectorAtom(sel, i + 1); }
        else if (c == '.') { ++classes, i = SkipSelectorAtom(sel, i + 1); }
        else if (c == '[') { const std::size_t close = sel.find(']', i); ++classes, i = close == std::string_view::npos ? sel.size() : close + 1; }
        else if (c == ':') {
            if (i + 1 < sel.size() && sel[i + 1] == ':') { ++tags, i = SkipSelectorAtom(sel, i + 2); continue; } // pseudo-element
            const std::size_t nameEnd = SkipSelectorAtom(sel, i + 1);
            const std::string_view name = sel.substr(i + 1, nameEnd - i - 1);
            if ((name == "not" || name == "is" || name == "has" || name == "matches") && nameEnd < sel.size() && sel[nameEnd] == '(') { // the most specific argument counts (CSS)
                const std::size_t close = MatchParenSel(sel, nameEnd);
                int best = 0;
                for (std::string_view arg : SplitCommas(close == std::string_view::npos ? std::string_view{} : sel.substr(nameEnd + 1, close - nameEnd - 1))) { best = std::max(best, Specificity(TrimAscii(arg))); }
                ids += best / 10000, classes += best / 100 % 100, tags += best % 100;
                i = close == std::string_view::npos ? sel.size() : close + 1;
            } else if (name == "where" && nameEnd < sel.size() && sel[nameEnd] == '(') { // :where(): no specificity
                const std::size_t close = MatchParenSel(sel, nameEnd);
                i = close == std::string_view::npos ? sel.size() : close + 1;
            } else if (nameEnd < sel.size() && sel[nameEnd] == '(') { // :nth-child(an+b): one class
                const std::size_t close = MatchParenSel(sel, nameEnd);
                ++classes;
                i = close == std::string_view::npos ? sel.size() : close + 1;
            } else { ++classes, i = nameEnd; }
        }
        else if (c == ' ' || c == '>' || c == '+' || c == '~') { start = true, ++i; continue; }
        else { if (start && c != '*') { ++tags; } i = SkipSelectorAtom(sel, i + 1); }
        start = false;
    }
    return ids * 10000 + classes * 100 + tags;
}

/// Defaults per tag (the user-agent style sheet).
/// The user-agent style sheet (CSS Cascade 4's first origin): the tag defaults, under every author rule.
constexpr std::string_view kUserAgentCss = R"css(
h1 { font-size: 72px }
h2 { font-size: 52px }
h3 { font-size: 40px }
small { font-size: 24px }
button { padding: 12px 24px; text-align: center }
row, span { flex-direction: row }
ul, ol { padding-left: 48px }
ol { list-style-type: decimal }
b, strong { font-weight: 700 }
i, em { font-style: italic }
u { text-decoration: underline }
input, textarea { padding: 8px 12px; border: 2px solid rgba(255, 255, 255, 0.35); background: rgba(255, 255, 255, 0.08) }
audio { display: none }
audio[controls] { display: flex; width: 300px; height: 32px }
video { object-fit: contain }
)css";
/// Standards mode adds the HTML rendering defaults (WHATWG HTML 15.3, the parts a game UI uses) after the sheet above.
constexpr std::string_view kStandardsUserAgentCss = R"css(
video, canvas, model, splat, audio[controls] { display: inline-block }
root, html, body, address, blockquote, center, dialog, div, figure, figcaption, footer, form, header, hr, legend, main, p,
pre, article, aside, h1, h2, h3, h4, h5, h6, hgroup, nav, section, dl, dd, dt, ol, ul, menu, details, summary, fieldset,
caption { display: block }
table { display: table; border-spacing: 2px }
thead, tbody, tfoot { display: table-row-group }
tr { display: table-row }
td, th { display: table-cell; padding: 1px; vertical-align: middle }
th { font-weight: bold; text-align: center }
caption { text-align: center }
col, colgroup { display: none }
li { display: list-item }
ul, ol, menu { padding-left: 40px }
ul ul, ol ul, menu ul { list-style-type: circle }
ul ul ul, ul ol ul, ol ul ul, ol ol ul { list-style-type: square }
head, script, style, title, meta, link, template, datalist { display: none }
button, input, textarea, select, img, progress, meter { display: inline-block }
textarea { resize: both }
body { margin: 8px }
p, blockquote, figure, dl, ol, ul, menu, pre { margin-top: 1em; margin-bottom: 1em }
blockquote, figure { margin-left: 40px; margin-right: 40px }
dd { margin-left: 40px }
h1 { font-size: 2em; margin-top: 0.67em; margin-bottom: 0.67em; font-weight: bold }
h2 { font-size: 1.5em; margin-top: 0.83em; margin-bottom: 0.83em; font-weight: bold }
h3 { font-size: 1.17em; margin-top: 1em; margin-bottom: 1em; font-weight: bold }
h4 { margin-top: 1.33em; margin-bottom: 1.33em; font-weight: bold }
h5 { font-size: 0.83em; margin-top: 1.67em; margin-bottom: 1.67em; font-weight: bold }
h6 { font-size: 0.67em; margin-top: 2.33em; margin-bottom: 2.33em; font-weight: bold }
small { font-size: 0.83em }
th, b, strong { font-weight: bold }
pre, code, kbd, samp { font-family: monospace }
pre { white-space: pre }
sub { vertical-align: sub; font-size: 0.83em }
sup { vertical-align: super; font-size: 0.83em }
hr { border: 1px solid rgba(128, 128, 128, 1); margin-top: 0.5em; margin-bottom: 0.5em }
)css";

} // namespace



// ------------------------------------------------------------------------------------------------- tree

Document::Document() {
    Node root;
    root.tag = "root";
    m_nodes.push_back(std::move(root));
}

void Document::ClearChildren(NodeId id) {
    if (id >= m_nodes.size()) { return; }
    std::vector<NodeId> stack = std::move(m_nodes[id].children);
    m_nodes[id].children.clear();
    while (!stack.empty()) {
        const NodeId c = stack.back();
        stack.pop_back();
        Node& n = m_nodes[c];
        for (NodeId k : n.children) { stack.push_back(k); }
        if (m_focused == c) { m_focused = kNoNode; }
        if (m_pressed == c) { m_pressed = kNoNode; }
        if (m_clicked == c) { m_clicked = kNoNode; }
        n = Node{};
        n.tag = "#removed";
        n.style.display = Display::None;
        m_freeNodes.push_back(c);
    }
    m_styleInputsValid = false, m_layoutValid = false;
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
    NodeId id;
    if (!m_freeNodes.empty()) { id = m_freeNodes.back(); m_freeNodes.pop_back(); m_nodes[id] = std::move(n); }
    else { id = static_cast<NodeId>(m_nodes.size()); m_nodes.push_back(std::move(n)); }
    m_nodes[parent].children.push_back(id);
    m_styleInputsValid = false, m_layoutValid = false;
    return id;
}

NodeId Document::FindById(std::string_view id) const {
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        if (m_nodes[i].id == id) { return static_cast<NodeId>(i); }
    }
    return kNoNode;
}

// ------------------------------------------------------------------------------------------------- cascade

const std::vector<Document::Rule>& Document::UserAgentRules(bool standards) {
    static const std::vector<Rule> rules = [] {
        Document d;
        d.AddStyleSheet(kUserAgentCss);
        return d.m_rules;
    }();
    static const std::vector<Rule> standardsRules = [] {
        Document d;
        d.AddStyleSheet(kUserAgentCss);
        d.AddStyleSheet(kStandardsUserAgentCss);
        for (std::size_t k = 0; k < d.m_rules.size(); ++k) { d.m_rules[k].layer = 0; } // (one origin: specificity, then order)
        return d.m_rules;
    }();
    return standards ? standardsRules : rules;
}

namespace {
/// "16/9" or "1.5" -> ratio
bool ParseRatio(std::string_view t, float& out) {
    const std::size_t slash = t.find('/');
    float a = 0, b = 1;
    if (!ParseNumber(TrimAscii(t.substr(0, slash)), a)) { return false; }
    if (slash != std::string_view::npos && (!ParseNumber(TrimAscii(t.substr(slash + 1)), b) || b == 0)) { return false; }
    out = a / b;
    return true;
}
} // namespace

/// @container: each condition against the nearest ancestor container (container-type, and container-name when the
/// rule names one), using its content box from the last layout (Layout restyles again when a container's size moved).
bool Document::ContainerMatches(NodeId id, const Rule& r) const {
    for (const auto& [name, cond] : r.containers) {
        NodeId c = m_nodes[id].parent;
        for (; c != kNoNode; c = m_nodes[c].parent) {
            const Style& cs = m_nodes[c].style;
            if (cs.containerType == 0) { continue; }
            if (name.empty()) { break; }
            bool named = false;
            for (std::string_view w : SplitSpaces(cs.containerName)) { named = named || w == name; }
            if (named) { break; }
        }
        if (c == kNoNode) { return false; }
        const Node& cn = m_nodes[c];
        const Vec2 size{std::max(0.0f, cn.box.max.x - cn.box.min.x - cn.style.padding.Horizontal() - cn.style.border.Horizontal()),
                        cn.style.containerType == 2 ? std::max(0.0f, cn.box.max.y - cn.box.min.y - cn.style.padding.Vertical() - cn.style.border.Vertical()) : 0.0f};
        m_containerSizes.push_back({c, size});
        m_queryBox = size;
        const bool ok = cond.empty() || MediaMatches(cond);
        m_queryBox = {-1, -1};
        if (!ok) { return false; }
    }
    return true;
}

bool Document::MediaMatches(std::string_view query) const {
    const Vec2 vp = m_queryBox.x >= 0 ? m_queryBox : m_viewport.x > 0 ? m_viewport : Vec2{1920, 1080}; // (a container's box for @container)
    // one media feature "(name: value)" / "(name)" / range "(width >= 600px)" / "(400px < width < 800px)"
    auto feature = [&](std::string_view f) -> bool {
        f = TrimAscii(f);
        auto value = [&](std::string_view name, float& out) -> bool { // the viewport's value for a range feature
            if (name == "width" || name == "device-width" || name == "inline-size") { out = vp.x; return true; }
            if (name == "block-size") { out = vp.y; return true; }
            if (name == "height" || name == "device-height") { out = vp.y; return true; }
            if (name == "aspect-ratio" || name == "device-aspect-ratio") { out = vp.x / std::max(1.0f, vp.y); return true; }
            if (name == "resolution") { out = 1; return true; }
            if (name == "color") { out = 8; return true; }
            if (name == "monochrome" || name == "grid") { out = 0; return true; }
            return false;
        };
        auto number = [&](std::string_view name, std::string_view t, float& out) -> bool {
            t = TrimAscii(t);
            if (name.find("aspect-ratio") != std::string_view::npos) { return ParseRatio(t, out); }
            if (name == "resolution") { if (t.ends_with("dppx") || t.ends_with("x")) { return ParseNumber(t.substr(0, t.find_first_of("dx")), out); } if (t.ends_with("dpi")) { const bool ok = ParseNumber(t.substr(0, t.size() - 3), out); out /= 96; return ok; } return false; }
            if (name == "color" || name == "monochrome" || name == "grid") { return ParseNumber(t, out); }
            if (t.ends_with("em")) { const bool ok = ParseNumber(t.substr(0, t.size() - (t.ends_with("rem") ? 3 : 2)), out); out *= 16; return ok; }
            return ParsePx(t, out);
        };
        if (const std::size_t op = f.find_first_of("<>="); op != std::string_view::npos && f.find(':') == std::string_view::npos) { // level 4 ranges
            std::vector<std::string_view> parts; std::vector<std::string_view> ops;
            std::size_t at = 0;
            while (at < f.size()) {
                const std::size_t o = f.find_first_of("<>=", at);
                parts.push_back(TrimAscii(f.substr(at, o == std::string_view::npos ? std::string_view::npos : o - at)));
                if (o == std::string_view::npos) { break; }
                std::size_t e = o + 1;
                if (e < f.size() && f[e] == '=') { ++e; }
                ops.push_back(f.substr(o, e - o));
                at = e;
            }
            if (parts.size() < 2 || ops.size() != parts.size() - 1) { return false; }
            for (std::size_t k = 0; k < ops.size(); ++k) {
                float a, b, v;
                const bool leftIsName = value(parts[k], v), rightIsName = value(parts[k + 1], v);
                const std::string_view name = leftIsName ? parts[k] : parts[k + 1];
                if (!value(name, v)) { NoteUnsupported("@media (" + std::string(f) + ")"); return false; }
                if (leftIsName) { a = v; if (!number(name, parts[k + 1], b)) { return false; } }
                else if (rightIsName) { b = v; if (!number(name, parts[k], a)) { return false; } }
                else { return false; }
                const std::string_view o = ops[k];
                const bool ok = o == "<" ? a < b : o == "<=" ? a <= b : o == ">" ? a > b : o == ">=" ? a >= b : std::fabs(a - b) < 1e-3f;
                if (!ok) { return false; }
            }
            return true;
        }
        const std::size_t colon = f.find(':');
        const std::string_view name = TrimAscii(f.substr(0, colon));
        const std::string_view val = colon == std::string_view::npos ? std::string_view{} : TrimAscii(f.substr(colon + 1));
        if (name == "orientation") { return val == (vp.y >= vp.x ? "portrait" : "landscape"); }
        if (name == "prefers-color-scheme") { return val.empty() || val == (m_darkScheme ? "dark" : "light"); }
        if (name == "prefers-reduced-motion") { return val.empty() ? m_reducedMotion : val == (m_reducedMotion ? "reduce" : "no-preference"); }
        if (name == "prefers-contrast" || name == "forced-colors" || name == "prefers-reduced-transparency" || name == "prefers-reduced-data" || name == "inverted-colors") {
            return val == "no-preference" || val == "none";
        }
        if (name == "hover" || name == "any-hover") { return val.empty() || val == "hover"; }
        if (name == "pointer" || name == "any-pointer") { return val.empty() || val == "fine"; }
        if (name == "scripting") { return val == "enabled"; }
        if (name == "update") { return val.empty() || val == "fast"; }
        if (name == "display-mode") { return val == "browser" || val == "standalone"; }
        if (name == "dynamic-range" || name == "video-dynamic-range") { return val == "standard"; }
        if (name == "color-gamut") { return val == "srgb"; }
        const bool isMin = name.starts_with("min-"), isMax = name.starts_with("max-");
        const std::string_view base = isMin || isMax ? name.substr(4) : name;
        float have = 0, want = 0;
        if (!value(base, have)) { NoteUnsupported("@media (" + std::string(name) + ")"); return false; }
        if (val.empty()) { return have != 0; }
        if (!number(base, val, want)) { NoteUnsupported("@media (" + std::string(f) + ")"); return false; }
        return isMin ? have >= want - 1e-3f : isMax ? have <= want + 1e-3f : std::fabs(have - want) < 1e-3f;
    };
    // a condition: features joined by "and" / "or", "not (...)", nested parentheses
    std::function<bool(std::string_view)> condition = [&](std::string_view c) -> bool {
        c = TrimAscii(c);
        if (c.starts_with("not ") || c.starts_with("not(")) { return !condition(c.substr(3)); }
        // split at top-level " and " / " or "
        int depth = 0;
        for (std::size_t k = 0; k < c.size(); ++k) {
            depth += c[k] == '(' ? 1 : c[k] == ')' ? -1 : 0;
            if (depth == 0 && c.compare(k, 5, " and ") == 0) { return condition(c.substr(0, k)) && condition(c.substr(k + 5)); }
            if (depth == 0 && c.compare(k, 4, " or ") == 0) { return condition(c.substr(0, k)) || condition(c.substr(k + 4)); }
        }
        if (c.size() >= 2 && c.front() == '(' && c.back() == ')') {
            const std::string_view inner = c.substr(1, c.size() - 2);
            const std::string_view t = TrimAscii(inner);
            if (t.starts_with("(") || t.starts_with("not ") || t.find(" and ") != std::string_view::npos || t.find(" or ") != std::string_view::npos) { return condition(inner); }
            return feature(inner);
        }
        return false;
    };
    for (std::string_view one : SplitCommas(query)) { // a list: any query matches
        one = TrimAscii(one);
        bool negate = false;
        if (one.starts_with("only ")) { one = TrimAscii(one.substr(5)); }
        if (one.starts_with("not ")) { negate = true, one = TrimAscii(one.substr(4)); }
        bool ok = true;
        if (!one.empty() && one.front() != '(') { // a media type, then "and" conditions
            const std::size_t sp = one.find(' ');
            const std::string_view type = one.substr(0, sp);
            ok = type == "all" || type == "screen";
            one = sp == std::string_view::npos ? std::string_view{} : TrimAscii(one.substr(sp));
            if (one.starts_with("and ")) { one = TrimAscii(one.substr(4)); }
        }
        if (ok && !one.empty()) { ok = condition(one); }
        if (ok != negate) { return true; }
    }
    return false;
}

/// @supports: (property: value) is supported when the property is known; not / and / or; selector(...) is.
bool SupportsCondition(std::string_view c) {
    c = TrimAscii(c);
    if (c.starts_with("not ") || c.starts_with("not(")) { return !SupportsCondition(c.substr(3)); }
    int depth = 0;
    for (std::size_t k = 0; k < c.size(); ++k) {
        depth += c[k] == '(' ? 1 : c[k] == ')' ? -1 : 0;
        if (depth == 0 && c.compare(k, 5, " and ") == 0) { return SupportsCondition(c.substr(0, k)) && SupportsCondition(c.substr(k + 5)); }
        if (depth == 0 && c.compare(k, 4, " or ") == 0) { return SupportsCondition(c.substr(0, k)) || SupportsCondition(c.substr(k + 4)); }
    }
    if (c.starts_with("selector(")) { return true; }
    if (c.size() >= 2 && c.front() == '(' && c.back() == ')') {
        const std::string_view inner = TrimAscii(c.substr(1, c.size() - 2));
        const std::size_t colon = inner.find(':');
        if (colon == std::string_view::npos || inner.front() == '(' || inner.starts_with("not")) { return SupportsCondition(inner); }
        const std::string_view prop = TrimAscii(inner.substr(0, colon));
        return prop.starts_with("--") || FindProperty(prop) != nullptr;
    }
    return false;
}

std::string Document::FontFaceUrl(std::string_view families, int weight, bool italic) const {
    auto lowerTrim = [](std::string_view t) {
        t = TrimAscii(t);
        if (t.size() >= 2 && (t.front() == '"' || t.front() == '\'') && t.back() == t.front()) { t = t.substr(1, t.size() - 2); }
        std::string o(t);
        for (char& ch : o) { ch = char(std::tolower(static_cast<unsigned char>(ch))); }
        return o;
    };
    for (std::string_view fam : SplitCommas(families)) {
        const std::string want = lowerTrim(fam);
        const FontFace* best = nullptr;
        int bestScore = 1 << 30;
        for (const FontFace& f : m_fontFaces) {
            if (lowerTrim(f.family) != want) { continue; }
            const int score = std::abs(f.weight - weight) + (f.italic != italic ? 1000 : 0);
            if (score < bestScore) { bestScore = score, best = &f; }
        }
        if (!best) { continue; }
        for (std::string_view src : SplitCommas(best->src)) { // the first url(...) (format() hints ignored)
            src = TrimAscii(src);
            const std::size_t at = src.find("url(");
            if (at == std::string_view::npos) { continue; }
            const std::size_t close = src.find(')', at);
            std::string_view u = TrimAscii(src.substr(at + 4, close == std::string_view::npos ? std::string_view::npos : close - at - 4));
            if (u.size() >= 2 && (u.front() == '"' || u.front() == '\'') && u.back() == u.front()) { u = u.substr(1, u.size() - 2); }
            std::string full(u);
            if (full.find("://") == std::string::npos && !m_baseUrl.empty()) { const std::size_t slash = m_baseUrl.find_last_of('/'); full = m_baseUrl.substr(0, slash + 1) + full; }
            return full;
        }
    }
    return {};
}

bool Document::ImportStyleSheet(std::string_view url) {
    if (!m_sheetLoader || url.empty() || m_importDepth > 8) { return false; }
    std::string full(url);
    if (full.find("://") == std::string::npos && !m_baseUrl.empty()) { // relative: next to the base
        const std::size_t slash = m_baseUrl.find_last_of('/');
        full = (slash == std::string::npos ? std::string() : m_baseUrl.substr(0, slash + 1)) + full;
    }
    const std::optional<std::string> text = m_sheetLoader(full);
    if (!text) { return false; }
    const std::string savedBase = m_baseUrl;
    m_baseUrl = full, ++m_importDepth; // (imports inside resolve against the imported sheet)
    AddStyleSheet(*text);
    m_baseUrl = savedBase, --m_importDepth;
    return true;
}

void Document::AddStyleSheet(std::string_view cssText) {
    // CSS Syntax 3 (CssSyntax.hpp): rules, blocks, strings, comments and error recovery as in a browser. Selectors and
    // values are kept as canonical text for the matching and value code below.
    auto toDecls = [](const std::vector<css::ComponentValue>& block) {
        std::vector<Decl> out;
        for (ParsedDecl& d : ToParsed(css::ParseDeclarationList(block))) { out.push_back({std::move(d.name), std::move(d.value), d.important}); }
        return out;
    };
    auto lower = [](std::string s) { for (char& c : s) { c = char(std::tolower(static_cast<unsigned char>(c))); } return s; };
    // @layer (CSS Cascade 5): a layer's place is where its name is first seen; nested names join with '.'.
    auto layerIndex = [&](const std::string& name) {
        for (std::size_t k = 0; k < m_layers.size(); ++k) { if (m_layers[k] == name) { return int(k); } }
        m_layers.push_back(name);
        return int(m_layers.size() - 1);
    };
    int anonymous = 0;
    std::function<void(const std::vector<css::Rule>&, const Rule&, const std::string&)> add = [&](const std::vector<css::Rule>& rules, const Rule& media, const std::string& layer) {
        auto qualified = [&](const std::string& name) { return layer.empty() ? name : layer + "." + name; };
        for (const css::Rule& r : rules) {
            if (r.at && lower(r.name) == "layer") {
                if (!r.hasBlock) { // "@layer a, b;" only fixes the order
                    for (const auto& part : css::SplitCommas(r.prelude)) { if (!part.empty()) { layerIndex(qualified(css::Serialize(part))); } }
                    continue;
                }
                const std::string name = qualified(r.prelude.empty() ? "\x01anonymous" + std::to_string(anonymous++) : css::Serialize(r.prelude));
                Rule inLayer = media;
                inLayer.layer = layerIndex(name);
                add(css::ParseRuleList(r.block), inLayer, name);
                continue;
            }
            if (!r.hasBlock && r.at && lower(r.name) == "import") { // @import url("x.css") | "x.css" [media]
                std::string pre = css::Serialize(r.prelude);
                std::string_view v = TrimAscii(pre);
                if (v.starts_with("url(")) { const std::size_t close = v.find(')'); v = v.substr(4, close == std::string_view::npos ? std::string_view::npos : close - 4); }
                else { const std::size_t sp = v.find(' ', v.find_first_of("\"'") == 0 ? v.find(v[0], 1) : 0); v = v.substr(0, sp); }
                v = TrimAscii(v);
                if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) { v = v.substr(1, v.size() - 2); }
                if (!ImportStyleSheet(v)) { NoteUnsupported("@import"); }
                continue;
            }
            if (!r.hasBlock) { if (r.at && lower(r.name) != "charset" && lower(r.name) != "namespace") { NoteUnsupported("@" + lower(r.name)); } continue; }
            if (r.at) {
                const std::string name = lower(r.name);
                if (name == "keyframes" || name == "-webkit-keyframes") {
                    std::vector<std::pair<float, std::vector<Decl>>> frames;
                    for (const css::Rule& k : css::ParseRuleList(r.block)) {
                        if (k.at) { continue; }
                        const std::vector<Decl> decls = toDecls(k.block);
                        for (const auto& part : css::SplitCommas(k.prelude)) {
                            const std::string sel = lower(css::Serialize(part));
                            float pct = 0;
                            if (sel == "from") { pct = 0; } else if (sel == "to") { pct = 100; }
                            else if (!sel.ends_with("%") || !ParseNumber(std::string_view(sel).substr(0, sel.size() - 1), pct)) { continue; }
                            frames.push_back({std::clamp(pct / 100, 0.0f, 1.0f), decls});
                        }
                    }
                    std::stable_sort(frames.begin(), frames.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
                    const std::string kfName = css::Serialize(r.prelude);
                    std::erase_if(m_keyframes, [&](const auto& kf) { return kf.first == kfName; });
                    m_keyframes.push_back({kfName, std::move(frames)});
                } else if (name == "media") { // evaluated at restyle time (the viewport changes): kept on the rules
                    Rule inner = media;
                    inner.media.push_back(lower(css::Serialize(r.prelude)));
                    (void)MediaMatches(inner.media.back()); // (reports unknown features once)
                    add(css::ParseRuleList(r.block), inner, layer);
                } else if (name == "container") { // "@container [name] (condition)": checked against the nearest container at restyle
                    const std::string head = lower(css::Serialize(r.prelude));
                    std::string_view h = TrimAscii(head), cname;
                    if (!h.empty() && h.front() != '(' && !h.starts_with("not ") && !h.starts_with("style(")) {
                        const std::size_t sp = h.find_first_of(" (");
                        cname = h.substr(0, sp), h = sp == std::string_view::npos ? std::string_view{} : TrimAscii(h.substr(sp));
                    }
                    Rule inner = media;
                    inner.containers.push_back({std::string(cname), std::string(h)});
                    add(css::ParseRuleList(r.block), inner, layer);
                } else if (name == "supports") {
                    if (SupportsCondition(lower(css::Serialize(r.prelude)))) { add(css::ParseRuleList(r.block), media, layer); }
                } else if (name == "page") { // (print only)
                } else if (name == "font-face") {
                    FontFace face;
                    for (const Decl& dc : toDecls(r.block)) {
                        std::string v = dc.value;
                        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) { v = v.substr(1, v.size() - 2); }
                        if (dc.name == "font-family") { face.family = v; }
                        else if (dc.name == "src") { face.src = v; }
                        else if (dc.name == "font-weight") { face.weight = v == "bold" ? 700 : std::max(1, std::atoi(v.c_str())); }
                        else if (dc.name == "font-style") { face.italic = v == "italic" || v == "oblique"; }
                    }
                    if (!face.family.empty()) { m_fontFaces.push_back(std::move(face)); }
                } else if (name == "property") {
                    const std::string prop(TrimAscii(css::Serialize(r.prelude)));
                    for (const Decl& dc : toDecls(r.block)) { if (dc.name == "initial-value") { m_propertyInitial.push_back({prop, dc.value}); } }
                } else {
                    NoteUnsupported("@" + name);
                }
                continue;
            }
            const std::vector<Decl> decls = toDecls(r.block);
            for (const auto& part : css::SplitCommas(r.prelude)) {
                // normalise "a > b" -> "a>b" and runs of spaces -> one
                std::string norm; // combinators ' ' '>' '+' '~' without spaces around them (inside ( ) / [ ]: spaces dropped)
                int depth = 0;
                for (char c : css::Serialize(part)) {
                    depth += (c == '(' || c == '[') ? 1 : (c == ')' || c == ']') ? -1 : 0;
                    const bool combinator = depth == 0 && (c == '>' || c == '+' || c == '~');
                    if (std::isspace(static_cast<unsigned char>(c))) {
                        if (depth == 0 && !norm.empty() && norm.back() != ' ' && norm.back() != '>' && norm.back() != '+' && norm.back() != '~') { norm += ' '; }
                    } else if (combinator) {
                        if (!norm.empty() && norm.back() == ' ') { norm.back() = c; } else { norm += c; }
                    } else {
                        norm += c;
                    }
                }
                if (norm.empty()) { continue; }
                Rule rule = media;
                rule.selector = norm, rule.declarations = decls, rule.specificity = Specificity(norm), rule.order = static_cast<int>(m_rules.size());
                m_rules.push_back(std::move(rule));
            }
        }
    };
    add(css::ParseStylesheet(cssText), Rule{}, std::string());
    std::stable_sort(m_rules.begin(), m_rules.end(), [](const Rule& a, const Rule& b) { // normal declarations: later layers win, unlayered last
        if (a.layer != b.layer) { return a.layer < b.layer; }
        return a.specificity != b.specificity ? a.specificity < b.specificity : a.order < b.order;
    });
    m_ruleIndex.reset();
    ++m_rulesVersion;
}

// ------------------------------------------------------------------------------------------------- rule index
// Restyling matched every rule against every element (a selector string walk each time). Rules are now bucketed by
// the most selective simple selector of their last compound (id, else a class, else the tag, else "universal"), so an
// element only tries the rules of its id, its classes, its tag and the universal ones; and a rule whose ancestor
// compounds need an id / class / tag that no ancestor has (the ancestors' 128-bit Bloom filter says so) is skipped
// before the string walk. Both are exact filters: a rule they keep still goes through Matches.

namespace {
std::uint64_t FeatureHash(char kind, std::string_view name) {
    std::uint64_t h = 1469598103934665603ull ^ std::uint64_t(static_cast<unsigned char>(kind));
    for (char c : name) { h = (h ^ std::uint64_t(static_cast<unsigned char>(c))) * 1099511628211ull; }
    return h;
}
void BloomAdd(std::array<std::uint64_t, 2>& b, std::uint64_t h) { b[0] |= 1ull << (h & 63), b[1] |= 1ull << ((h >> 6) & 63); }
bool BloomHas(const std::array<std::uint64_t, 2>& b, std::uint64_t h) { return (b[0] >> (h & 63) & 1) && (b[1] >> ((h >> 6) & 63) & 1); }
/// The simple selectors of one compound that an element must have: '#' id, '.' classes, 't' tag (top level only:
/// :not(...) / [...] arguments skipped).
std::vector<std::pair<char, std::string_view>> CompoundFeatures(std::string_view c) {
    std::vector<std::pair<char, std::string_view>> out;
    const std::size_t first = c.find_first_of(".#:[");
    if (const std::string_view tag = c.substr(0, first); !tag.empty() && tag != "*") { out.push_back({'t', tag}); }
    for (std::size_t i = first; i != std::string_view::npos && i < c.size();) {
        const char kind = c[i];
        std::size_t next = i + 1;
        if (kind == '(' || kind == '[') { // skip to the matching close
            const char open = kind, close = kind == '(' ? ')' : ']';
            int depth = 0;
            for (; next <= c.size(); ++next) {
                const char ch = c[next - 1];
                depth += ch == open ? 1 : ch == close ? -1 : 0;
                if (depth == 0) { break; }
            }
            i = std::min(c.size(), next);
            continue;
        }
        std::size_t end = c.find_first_of(".#:[(", i + 1);
        if (end == std::string_view::npos) { end = c.size(); }
        if ((kind == '#' || kind == '.') && end > i + 1) { out.push_back({kind, c.substr(i + 1, end - i - 1)}); }
        i = end;
    }
    return out;
}
} // namespace

std::size_t LastCombinator(std::string_view sel); // (below: Matches)

struct Document::RuleIndex {
    struct Entry { std::array<std::uint64_t, 4> ancestors{}, self{}; int count = 0, selfCount = 0; };
    std::unordered_map<std::string, std::vector<std::uint32_t>> ids, classes, tags;
    std::vector<std::uint32_t> universal;
    std::vector<Entry> entries; // per rule
    std::vector<char> revert;   // per rule: a declaration uses revert / revert-layer (needs the user-agent style kept)
    explicit RuleIndex(const std::vector<Rule>& rules) {
        entries.resize(rules.size());
        revert.resize(rules.size());
        std::unordered_map<std::string_view, int> classUse; // (a compound with several classes is filed under its rarest one)
        for (const Rule& r : rules) {
            const std::size_t cut = LastCombinator(r.selector);
            for (const auto& [kind, name] : CompoundFeatures(cut == std::string::npos ? std::string_view(r.selector) : std::string_view(r.selector).substr(cut + 1))) {
                if (kind == '.') { ++classUse[name]; }
            }
        }
        for (std::uint32_t k = 0; k < rules.size(); ++k) {
            for (const Decl& dc : rules[k].declarations) { revert[k] = revert[k] || dc.value.starts_with("revert"); }
            const std::string_view sel = rules[k].selector;
            if (sel.ends_with("::before") || sel.ends_with("::after")) { continue; } // (generated boxes: their own pass)
            const std::size_t cut = LastCombinator(sel);
            const auto features = CompoundFeatures(cut == std::string_view::npos ? sel : sel.substr(cut + 1));
            Entry& e = entries[k];
            char kind = 0;
            std::string_view name;
            for (const auto& [fk, fn] : features) {
                if (e.selfCount < 4) { e.self[std::size_t(e.selfCount++)] = FeatureHash(fk, fn); }
                const int rank = fk == '#' ? 3 : fk == '.' ? 2 : 1;
                const int have = kind == '#' ? 3 : kind == '.' ? 2 : kind == 't' ? 1 : 0;
                if (rank > have || (fk == '.' && kind == '.' && classUse[fn] < classUse[name])) { kind = fk, name = fn; }
            }
            (kind == '#' ? ids[std::string(name)] : kind == '.' ? classes[std::string(name)] : kind == 't' ? tags[std::string(name)] : universal).push_back(k);
            if (cut == std::string_view::npos) { continue; }
            std::string_view rest = sel.substr(0, cut);
            char right = sel[cut]; // the combinator to the right of `rest`'s last compound
            while (!rest.empty() && e.count < 4) { // the ancestor compounds' simple selectors must be on some ancestor
                const std::size_t c2 = LastCombinator(rest);
                const std::string_view compound = c2 == std::string_view::npos ? rest : rest.substr(c2 + 1);
                if (right == ' ' || right == '>') { // (a compound left of '+' / '~' is a sibling, not an ancestor)
                    for (const auto& [k2, n2] : CompoundFeatures(compound)) { if (e.count < 4) { e.ancestors[std::size_t(e.count++)] = FeatureHash(k2, n2); } }
                }
                if (c2 == std::string_view::npos) { break; }
                right = rest[c2];
                rest = rest.substr(0, c2);
            }
        }
    }
    /// The rules that may match node n (in rule order), given its ancestors' Bloom filter.
    void Candidates(const Node& n, const std::array<std::uint64_t, 2>& bloom, std::vector<std::uint32_t>& out) const {
        out.clear();
        std::array<std::uint64_t, 2> own{}; // the element's own id / classes / tag
        BloomAdd(own, FeatureHash('t', n.tag));
        if (!n.id.empty()) { BloomAdd(own, FeatureHash('#', n.id)); }
        for (const std::string& c : n.classes) { BloomAdd(own, FeatureHash('.', c)); }
        auto add = [&](const std::vector<std::uint32_t>& v) { out.insert(out.end(), v.begin(), v.end()); };
        auto find = [&](const std::unordered_map<std::string, std::vector<std::uint32_t>>& m, const std::string& key) {
            if (const auto it = m.find(key); it != m.end()) { add(it->second); }
        };
        if (!n.id.empty()) { find(ids, n.id); }
        for (const std::string& c : n.classes) { find(classes, c); }
        find(tags, n.tag);
        add(universal);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        out.erase(std::remove_if(out.begin(), out.end(), [&](std::uint32_t k) {
            const Entry& e = entries[k];
            for (int a = 0; a < e.count; ++a) { if (!BloomHas(bloom, e.ancestors[std::size_t(a)])) { return true; } }
            for (int a = 0; a < e.selfCount; ++a) { if (!BloomHas(own, e.self[std::size_t(a)])) { return true; } }
            return false;
        }), out.end());
    }
};

bool MatchSelector(const std::vector<Node>& nodes, NodeId id, std::string_view selector); // (below)

namespace {

/// [attr], [attr=v], [attr~=v] (a word), [attr|=v] (v or v-...), [attr^=v], [attr$=v], [attr*=v]; "v" i: ASCII case-insensitive.
bool MatchAttribute(const Node& n, std::string_view expr) {
    std::size_t eq = expr.find('=');
    if (eq == std::string_view::npos) {
        const std::string_view attr = TrimAscii(expr);
        if (attr == "id") { return !n.id.empty(); }
        if (attr == "class") { return !n.classes.empty(); }
        for (const auto& [name, have] : n.attributes) { if (name == attr) { return true; } }
        return false;
    }
    char op = '=';
    std::size_t nameEnd = eq;
    if (eq > 0 && std::string_view("~|^$*").find(expr[eq - 1]) != std::string_view::npos) { op = expr[eq - 1], nameEnd = eq - 1; }
    const std::string_view attr = TrimAscii(expr.substr(0, nameEnd));
    std::string_view v = TrimAscii(expr.substr(eq + 1));
    bool ci = false;
    if (v.size() >= 2 && std::string_view("iIsS").find(v.back()) != std::string_view::npos && (v[v.size() - 2] == ' ' || v[v.size() - 2] == '"' || v[v.size() - 2] == '\'')) {
        ci = v.back() == 'i' || v.back() == 'I'; // (the flag after the value; normalisation may have dropped the space)
        v = TrimAscii(v.substr(0, v.size() - 1));
    }
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) { v = v.substr(1, v.size() - 2); }
    auto lower = [&](std::string_view t) { std::string o(t); if (ci) { for (char& ch : o) { ch = char(std::tolower(static_cast<unsigned char>(ch))); } } return o; };
    const std::string want = lower(v);
    auto test = [&](std::string_view haveRaw) {
        const std::string have = lower(haveRaw);
        switch (op) {
            case '~': { for (std::string_view w : SplitSpaces(have)) { if (w == want) { return true; } } return false; }
            case '|': return have == want || (have.size() > want.size() && have.starts_with(want) && have[want.size()] == '-');
            case '^': return !want.empty() && have.starts_with(want);
            case '$': return !want.empty() && have.ends_with(want);
            case '*': return !want.empty() && have.find(want) != std::string::npos;
            default: return have == want;
        }
    };
    for (const auto& [name, have] : n.attributes) { if (name == attr && test(have)) { return true; } }
    if (attr == "id" && n.attributes.empty()) { return test(n.id); }
    return false;
}

/// :first-child / :last-child / :nth-child(an+b) among the element children of the parent (generated boxes excluded;
/// the root is its own first and last child).
bool MatchChild(const std::vector<Node>& nodes, NodeId self, std::string_view fn, std::string_view arg) {
    const NodeId parent = nodes[self].parent;
    const bool ofType = fn.ends_with("of-type"), fromEnd = fn.starts_with("last") || fn.starts_with("nth-last");
    std::vector<NodeId> siblings; // element siblings (text and generated boxes excluded), of the same tag for *-of-type
    if (parent == kNoNode) { siblings.push_back(self); }
    else {
        for (NodeId k : nodes[parent].children) {
            if (nodes[k].pseudo != 0 || nodes[k].tag == "#text" || (ofType && nodes[k].tag != nodes[self].tag)) { continue; }
            siblings.push_back(k);
        }
    }
    if (siblings.empty()) { return false; }
    if (fn == "first-child" || fn == "first-of-type") { return siblings.front() == self; }
    if (fn == "last-child" || fn == "last-of-type") { return siblings.back() == self; }
    if (fn == "only-child" || fn == "only-of-type") { return siblings.size() == 1; }
    // nth-*: odd / even / b / an / an+b / an-b / -an+b
    float a = 0, b = 0;
    arg = TrimAscii(arg);
    if (const std::size_t of = arg.find(" of "); of != std::string_view::npos) { arg = TrimAscii(arg.substr(0, of)); } // ("of S": not filtered)
    if (arg == "odd") { a = 2, b = 1; }
    else if (arg == "even") { a = 2, b = 0; }
    else if (!arg.empty()) {
        std::string compact; // (spaces inside an+b are allowed)
        for (char ch : arg) { if (ch != ' ') { compact += ch; } }
        const std::string_view t = compact;
        const std::size_t at = t.find_first_of("nN");
        if (at == std::string_view::npos) {
            if (!ParseNumber(t, b)) { return false; }
        } else {
            std::string_view aPart = t.substr(0, at), bPart = t.substr(at + 1);
            if (aPart.empty() || aPart == "+") { a = 1; }
            else if (aPart == "-") { a = -1; }
            else if (!ParseNumber(aPart, a)) { return false; }
            if (!bPart.empty()) {
                if (bPart.front() == '+') { bPart.remove_prefix(1); }
                if (!ParseNumber(bPart, b)) { return false; }
            }
        }
    }
    std::size_t index = 0;
    for (std::size_t k = 0; k < siblings.size(); ++k) { if (siblings[k] == self) { index = fromEnd ? siblings.size() - k : k + 1; break; } }
    if (index == 0) { return false; }
    if (a == 0) { return float(index) == b; }
    const float d = (float(index) - b) / a;
    return d >= 0 && std::fabs(d - std::round(d)) < 1e-4f;
}

bool HasAttr(const Node& n, std::string_view attr) {
    for (const auto& [name, v] : n.attributes) { if (name == attr) { return true; } }
    return false;
}

/// The state pseudo-classes and the structural / logical ones that need more than the node itself.
bool MatchPseudo(const std::vector<Node>& nodes, NodeId self, std::string_view fn, std::string_view arg, bool& known) {
    const Node& n = nodes[self];
    known = true;
    if (fn == "hover") { return n.hovered; }
    if (fn == "focus" || fn == "focus-visible") { return n.focused; }
    if (fn == "active") { return n.pressed; }
    if (fn == "focus-within") {
        std::vector<NodeId> stack{self};
        while (!stack.empty()) {
            const NodeId k = stack.back();
            stack.pop_back();
            if (nodes[k].focused) { return true; }
            for (NodeId c : nodes[k].children) { stack.push_back(c); }
        }
        return false;
    }
    if (fn == "not") {
        for (std::string_view one : SplitCommas(arg)) { if (MatchSelector(nodes, self, TrimAscii(one))) { return false; } }
        return true;
    }
    if (fn == "is" || fn == "where" || fn == "matches" || fn == "-webkit-any") {
        for (std::string_view one : SplitCommas(arg)) { if (MatchSelector(nodes, self, TrimAscii(one))) { return true; } }
        return false;
    }
    if (fn == "has") { // relative selectors: "> x" a child, "+ x" / "~ x" a later sibling, else a descendant
        for (std::string_view one : SplitCommas(arg)) {
            one = TrimAscii(one);
            const char lead = one.empty() ? 0 : one.front();
            const std::string_view rest = TrimAscii(lead == '>' || lead == '+' || lead == '~' ? one.substr(1) : one);
            if (lead == '+' || lead == '~') {
                if (n.parent == kNoNode) { continue; }
                const auto& sibs = nodes[n.parent].children;
                bool after = false;
                for (NodeId k : sibs) {
                    if (k == self) { after = true; continue; }
                    if (!after || nodes[k].tag == "#text" || nodes[k].pseudo != 0) { continue; }
                    if (MatchSelector(nodes, k, rest)) { return true; }
                    if (lead == '+') { break; }
                }
                continue;
            }
            std::vector<NodeId> stack(n.children.begin(), n.children.end());
            while (!stack.empty()) {
                const NodeId k = stack.back();
                stack.pop_back();
                if (nodes[k].tag == "#text" || nodes[k].pseudo != 0) { continue; }
                if (MatchSelector(nodes, k, rest)) { return true; }
                if (lead != '>') { for (NodeId c : nodes[k].children) { stack.push_back(c); } }
            }
        }
        return false;
    }
    if (fn.find("child") != std::string_view::npos || fn.find("of-type") != std::string_view::npos) { return MatchChild(nodes, self, fn, arg); }
    if (fn == "root") { return self == 0 || n.tag == "html"; }
    if (fn == "empty") {
        if (!n.text.empty() || n.edit) { return false; }
        for (NodeId c : n.children) { if (nodes[c].pseudo == 0 && (nodes[c].tag != "#text" || !nodes[c].text.empty())) { return false; } }
        return true;
    }
    if (fn == "checked") { return HasAttr(n, "checked") || HasAttr(n, "selected"); }
    if (fn == "disabled") { return HasAttr(n, "disabled"); }
    if (fn == "enabled") { return (n.focusable || n.edit || n.tag == "button" || n.tag == "input" || n.tag == "select" || n.tag == "textarea") && !HasAttr(n, "disabled"); }
    if (fn == "required") { return HasAttr(n, "required"); }
    if (fn == "optional") { return (n.edit || n.tag == "select") && !HasAttr(n, "required"); }
    if (fn == "read-only") { return !n.edit || HasAttr(n, "readonly"); }
    if (fn == "read-write") { return n.edit && !HasAttr(n, "readonly"); }
    if (fn == "placeholder-shown") { return n.edit && !n.placeholder.empty() && n.edit->Text().empty(); }
    if (fn == "link" || fn == "any-link") { return (n.tag == "a" || n.tag == "area") && HasAttr(n, "href"); }
    if (fn == "playing") { return n.media && n.media->playing; }
    if (fn == "paused") { return n.media && !n.media->playing && n.media->embed != nullptr; }
    if (fn == "ended") { return n.media && n.media->ended; }
    if (fn == "exiting") { return n.media && n.media->exiting; }
    if (fn == "entering") { return n.media && n.media->entering; }
    if (fn == "visited" || fn == "target" || fn == "indeterminate" || fn == "invalid" || fn == "user-invalid") { return false; }
    if (fn == "valid") { return n.edit != nullptr; }
    if (fn == "defined" || fn == "scope") { return true; }
    if (fn == "lang") {
        const std::string_view want = TrimAscii(arg);
        for (NodeId k = self; k != kNoNode; k = nodes[k].parent) {
            for (const auto& [name, v] : nodes[k].attributes) {
                if (name == "lang") { return v == want || (v.size() > want.size() && std::string_view(v).starts_with(want) && v[want.size()] == '-'); }
            }
        }
        return false;
    }
    known = false;
    return false;
}

/// One compound selector ("button.primary:hover", "li:nth-child(2n+1)", "[action=start]:not(.off)") against one node.
bool MatchCompound(const std::vector<Node>& nodes, NodeId self, std::string_view c) {
    const Node& n = nodes[self];
    std::size_t i = 0;
    // tag
    std::size_t end = c.find_first_of(".#:[");
    const std::string_view tag = c.substr(0, end);
    if (!tag.empty() && tag != "*" && tag != n.tag) { return false; }
    i = end == std::string_view::npos ? c.size() : end;
    while (i < c.size()) {
        const char kind = c[i];
        std::size_t next = c.find_first_of(".#:[", i + 1);
        if (kind == '[') { // an attribute selector's value may contain . # : ("[href$='.pdf']"): skip to its ']'
            char quote = 0;
            std::size_t close = i + 1;
            for (; close < c.size(); ++close) {
                if (quote) { if (c[close] == quote) { quote = 0; } }
                else if (c[close] == '"' || c[close] == '\'') { quote = c[close]; }
                else if (c[close] == ']') { break; }
            }
            next = close < c.size() ? close + 1 : c.size();
        }
        if (kind == ':') { // a functional pseudo-class's argument may contain . # [ (":not(.off)"): skip to its ')'
            const std::size_t paren = c.find('(', i);
            if (paren != std::string_view::npos && (next == std::string_view::npos || paren < next)) {
                int depth = 0;
                std::size_t close = paren;
                for (; close < c.size(); ++close) { depth += c[close] == '(' ? 1 : c[close] == ')' ? -1 : 0; if (depth == 0) { break; } }
                if (close < c.size()) { next = close + 1; }
            }
        }
        if (next == std::string_view::npos) { next = c.size(); }
        std::string_view name = c.substr(i + 1, next - i - 1);
        if (kind == '.') {
            if (std::find(n.classes.begin(), n.classes.end(), name) == n.classes.end()) { return false; }
        } else if (kind == '#') {
            if (n.id != name) { return false; }
        } else if (kind == '[') {
            if (!name.empty() && name.back() == ']') { name.remove_suffix(1); }
            if (!MatchAttribute(n, name)) { return false; }
        } else if (kind == ':') { // a pseudo-class (or pseudo-element: never matches here, ComputeStyles handles those)
            const std::size_t paren = name.find('(');
            const std::string_view fn = TrimAscii(paren == std::string_view::npos ? name : name.substr(0, paren));
            const std::string_view arg = paren == std::string_view::npos ? std::string_view{}
                                        : name.substr(paren + 1, name.size() - paren - (name.back() == ')' ? 2u : 1u));
            if (name.starts_with(":")) { return false; } // (a pseudo-element: ComputeStyles handles ::before / ::after)
            bool known = false;
            if (!MatchPseudo(nodes, self, fn, arg, known)) { return false; } // (an unknown pseudo-class never matches, like a browser's)
        }
        i = next;
    }
    return true;
}

} // namespace

/// The last combinator (' ', '>', '+', '~') outside ( ) and [ ], or npos.
std::size_t LastCombinator(std::string_view sel) {
    int depth = 0;
    for (std::size_t i = sel.size(); i-- > 0;) {
        const char c = sel[i];
        depth += (c == ')' || c == ']') ? 1 : (c == '(' || c == '[') ? -1 : 0;
        if (depth == 0 && (c == ' ' || c == '>' || c == '+' || c == '~')) { return i; }
    }
    return std::string_view::npos;
}

bool Document::Matches(NodeId id, std::string_view selector) const { return MatchSelector(m_nodes, id, selector); }

bool MatchSelector(const std::vector<Node>& m_nodes, NodeId id, std::string_view selector) {
    if (m_nodes[id].tag == "#text") { return false; } // (text nodes: no rules, they inherit)
    // Split at combinators from the right: the last compound must match the node, earlier ones ancestors
    // (' ' any ancestor, '>' the parent) or earlier siblings ('+' the previous element, '~' any earlier one).
    std::size_t cut = LastCombinator(selector);
    const std::string_view last = cut == std::string_view::npos ? selector : selector.substr(cut + 1);
    if (!MatchCompound(m_nodes, id, last)) { return false; }
    if (cut == std::string_view::npos) { return true; }
    const char combinator = selector[cut];
    const std::string_view before = selector.substr(0, cut);
    if (combinator == '+' || combinator == '~') {
        const NodeId parent = m_nodes[id].parent;
        if (parent == kNoNode) { return false; }
        const auto& sibs = m_nodes[parent].children;
        const auto self = std::find(sibs.begin(), sibs.end(), id);
        for (auto it = self; it != sibs.begin();) {
            const NodeId s = *--it;
            if (m_nodes[s].tag == "#text" || m_nodes[s].pseudo != 0) { continue; }
            if (MatchSelector(m_nodes, s, before)) { return true; }
            if (combinator == '+') { return false; }
        }
        return false;
    }
    NodeId p = m_nodes[id].parent;
    while (p != kNoNode) {
        if (MatchSelector(m_nodes, p, before)) { return true; }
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
PaintProps PaintOf(const Style& s) { return {s.opacity, s.background, s.color, s.outlineColor, s.borderColor, s.translate, s.scale, s.rotate}; }
void PaintTo(const PaintProps& p, Style& s) {
    s.opacity = p.opacity, s.background = p.background, s.color = p.color, s.outlineColor = p.outline, s.borderColor = p.border, s.translate = p.translate, s.scale = p.scale, s.rotate = p.rotate;
}
Color Mix(Color a, Color b, float f) { return {a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f, a.a + (b.a - a.a) * f}; }
bool Same(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
bool Same(const PaintProps& a, const PaintProps& b) {
    bool same = a.opacity == b.opacity && Same(a.background, b.background) && Same(a.color, b.color) && Same(a.outline, b.outline) &&
                a.translate.x == b.translate.x && a.translate.y == b.translate.y && a.scale.x == b.scale.x && a.scale.y == b.scale.y && a.rotate == b.rotate;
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
    if (mask & kPaintTransform) { o.translate = a.translate + (b.translate - a.translate) * f, o.scale = a.scale + (b.scale - a.scale) * f, o.rotate = a.rotate + (b.rotate - a.rotate) * f; }
    return o;
}
template <class D>
std::uint32_t DeclaredMask(const std::vector<D>& decls) { // the PaintBits a declaration block sets
    std::uint32_t m = 0;
    for (const D& d : decls) { m |= PaintMask(d.name); }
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
                std::vector<std::pair<float, const std::vector<Decl>*>> frames;
                const std::vector<Decl> empty;
                if (kf->second.front().first > 0) { frames.push_back({0.0f, &empty}); }
                for (const auto& [at, decl] : kf->second) { frames.push_back({at, &decl}); }
                if (kf->second.back().first < 1) { frames.push_back({1.0f, &empty}); }
                std::size_t i = 1;
                while (i + 1 < frames.size() && frames[i].first < f) { ++i; }
                const auto& [t0, d0] = frames[i - 1];
                const auto& [t1, d1] = frames[i];
                Style s0 = st, s1 = st;
                {
                    CssEnv kfEnv{st.fontSize, m_rootFontSize, m_viewport.x > 0 ? m_viewport : Vec2{1920, 1080}};
                    ApplyDecls(s0, *d0, kfEnv, false), ApplyDecls(s1, *d1, kfEnv, false);
                    for (Style* s : {&s0, &s1}) { // keyframe values may use currentColor: resolve against the element's
                        auto fix = [&](Color& c) { if (c.a < 0) { c = st.color; } };
                        fix(s->background), fix(s->outlineColor);
                        for (Color& c : s->borderColor) { fix(c); }
                    }
                }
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

/// What the cascade reads, hashed: rules, viewport, mode, and per node its tag, id, classes, attributes, style
/// attribute, state flags, place in the tree and resize. Equal hashes (and no running transition / animation): the
/// styles of the last restyle still hold.
std::uint64_t Document::StyleInputs() const {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto str = [&](std::string_view t) { for (char c : t) { mix(static_cast<unsigned char>(c)); } mix(0xFF); };
    mix(m_rulesVersion), mix(m_standards), mix(m_nodes.size());
    float f[4] = {m_viewport.x, m_viewport.y, m_rootFontSize, 0};
    for (float v : f) { std::uint32_t b; std::memcpy(&b, &v, 4); mix(b); }
    for (const Node& n : m_nodes) {
        str(n.tag), str(n.id), str(n.inlineStyle);
        for (const std::string& c : n.classes) { str(c); }
        for (const auto& [k, v] : n.attributes) { str(k), str(v); }
        mix(std::uint64_t(n.parent) << 8 | std::uint64_t(n.hovered) | std::uint64_t(n.focused) << 1 | std::uint64_t(n.pressed) << 2 | std::uint64_t(n.pseudo) << 3);
        if (n.media) {
            mix(0x100000000ull | std::uint64_t(n.media->active) | std::uint64_t(n.media->playing) << 1 | std::uint64_t(n.media->ended) << 2 | std::uint64_t(n.media->exiting) << 3);
            mix(std::uint64_t(n.media->fade * 1000.0f) | std::uint64_t(n.media->entering) << 20);
        }
        for (NodeId c : n.children) { mix(c); }
        std::uint32_t a, b;
        std::memcpy(&a, &n.userSize.x, 4), std::memcpy(&b, &n.userSize.y, 4);
        mix(std::uint64_t(a) << 32 | b);
    }
    return h;
}

/// What Layout reads beyond the computed styles (those count through m_styleGeneration).
std::uint64_t Document::LayoutInputs(Vec2 viewport, const TextMeasure& measure) const {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto num = [&](float v) { std::uint32_t b; std::memcpy(&b, &v, 4); mix(b); };
    auto str = [&](std::string_view t) { mix(std::hash<std::string_view>{}(t)); };
    mix(m_styleGeneration), mix(m_nodes.size()), num(viewport.x), num(viewport.y), num(measure.lineHeight);
    mix(std::uint64_t(bool(measure.width)) | std::uint64_t(bool(measure.fontWidth)) << 1);
    if (measure.width) { num(measure.width("Mg0 ", 16.0f)); } // (a font that loaded or changed measures differently)
    for (const Node& n : m_nodes) {
        str(n.text), str(n.src);
        num(n.scrollX), num(n.scrollY), num(n.imageSize.x), num(n.imageSize.y), mix(n.image.value);
        if (n.edit) { str(n.edit->Text()), mix(n.edit->Caret()); }
        if (n.media) { mix(std::uint64_t(n.media->embedTried) | std::uint64_t(n.media->ready) << 1); }
    }
    return h;
}

void Document::ComputeStyles() {
    { // nothing the cascade reads changed and nothing is animating: keep the styles
        bool animating = false;
        for (const Node& n : m_nodes) { if (n.anim && (n.anim->transitionStart >= 0 || !n.anim->name.empty())) { animating = true; break; } }
        const std::uint64_t inputs = StyleInputs();
        if (!animating && m_styleInputsValid && inputs == m_styleInputs) { return; }
        m_styleInputs = inputs, m_styleInputsValid = !animating, ++m_styleGeneration;
    }
    // ::before / ::after: every element a content-bearing pseudo rule matches gets its generated box (created once;
    // boxes that no rule matches any more are hidden in the cascade below).
    {
        std::vector<std::pair<NodeId, int>> wanted; // (origin, 1 = ::before / 2 = ::after)
        for (const Rule& r : m_rules) {
            const std::string_view sel = r.selector;
            const bool before = sel.ends_with("::before"), after = !before && sel.ends_with("::after");
            if (!before && !after) { continue; }
            const std::string_view base = sel.substr(0, sel.size() - (before ? 8u : 7u));
            for (std::size_t i = 0; i < m_nodes.size(); ++i) {
                if (m_nodes[i].pseudo == 0 && Matches(NodeId(i), base)) { wanted.emplace_back(NodeId(i), before ? 1 : 2); }
            }
        }
        for (const auto& [origin, kind] : wanted) {
            const auto& kids = m_nodes[origin].children;
            if (std::any_of(kids.begin(), kids.end(), [&](NodeId k) { return m_nodes[k].pseudo == kind; })) { continue; }
            Node p;
            p.tag = kind == 1 ? "before" : "after";
            p.pseudo = std::uint8_t(kind);
            p.parent = origin;
            const NodeId id = static_cast<NodeId>(m_nodes.size());
            m_nodes.push_back(std::move(p));
            if (kind == 1) { m_nodes[origin].children.insert(m_nodes[origin].children.begin(), id); }
            else { m_nodes[origin].children.push_back(id); }
        }
    }
    if (!m_ruleIndex) { m_ruleIndex = std::make_shared<const RuleIndex>(m_rules); }
    m_containerSizes.clear();
    static const RuleIndex uaIndex(UserAgentRules(false)), uaStandardsIndex(UserAgentRules(true));
    const RuleIndex& uaIdx = m_standards ? uaStandardsIndex : uaIndex;
    const std::vector<Rule>& uaRules = UserAgentRules(m_standards);
    m_bloom.assign(m_nodes.size(), {});
    m_inlineCache.resize(m_nodes.size());
    std::vector<std::uint32_t> candidates;
    std::vector<char> mediaOk(m_rules.size(), 1); // @media: evaluated once per restyle
    for (std::size_t k = 0; k < m_rules.size(); ++k) {
        for (const std::string& q : m_rules[k].media) { if (!MediaMatches(q)) { mediaOk[k] = 0; break; } }
    }
    std::vector<NodeId> textStyleOf(m_nodes.size(), kNoNode); // per parent: a #text child styled already (text only inherits: siblings share it)
    // Tree order guarantees parents before children (Add appends), so inheritance is one pass.
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        Node& n = m_nodes[i];
        if (n.parent != kNoNode) { // the ancestors' ids / classes / tags: the parent's filter plus the parent itself
            const Node& pn = m_nodes[n.parent];
            auto& b = m_bloom[i];
            b = m_bloom[n.parent];
            BloomAdd(b, FeatureHash('t', pn.tag));
            if (!pn.id.empty()) { BloomAdd(b, FeatureHash('#', pn.id)); }
            for (const std::string& c : pn.classes) { BloomAdd(b, FeatureHash('.', c)); }
        }
        if (n.tag == "#text" && n.parent != kNoNode && textStyleOf[n.parent] != kNoNode) { n.style = m_nodes[textStyleOf[n.parent]].style; continue; }
        // Initial values; the inherited properties from the parent (the property table says which); then the cascade:
        // user-agent rules (tag defaults), author rules, the style attribute, !important in reverse origin order.
        Style st;
        if (m_standards) { st.display = i == 0 ? Display::Block : Display::Inline, st.inlineLevel = i != 0, st.direction = Direction::Row; } // (CSS initial: inline)
        const Style* parentStyle = n.parent != kNoNode ? &m_nodes[n.parent].style : nullptr;
        if (parentStyle) {
            for (const CssProperty& p : kProperties) { if (p.inherited) { p.copy(st, *parentStyle); } }
            st.decoration |= parentStyle->decoration; // decorations propagate to descendants' text (not inheritance)
            if (parentStyle->decorationColor.a > 0) { st.decorationColor = parentStyle->decorationColor; }
            st.custom = parentStyle->custom;      // custom properties inherit (a node that declares one gets its own map in Apply)
        } else if (!m_propertyInitial.empty()) { // @property initial values: the root's custom properties
            auto seeded = std::make_shared<std::map<std::string, std::string, std::less<>>>();
            for (const auto& [name, value] : m_propertyInitial) { (*seeded)[name] = value; }
            st.custom = std::move(seeded);
        }
        CssEnv env{st.fontSize, m_rootFontSize, m_viewport.x > 0 ? m_viewport : Vec2{1920, 1080}, parentStyle, nullptr};
        std::vector<const Rule*> uaMatched;
        uaIdx.Candidates(n, m_bloom[i], candidates);
        for (std::uint32_t k : candidates) { if (Matches(NodeId(i), uaRules[k].selector)) { uaMatched.push_back(&uaRules[k]); } }
        for (const Rule* r : uaMatched) { ApplyDecls(st, r->declarations, env, false); }
        std::optional<Style> uaStyle; // (revert goes back to this: copied only for the elements that use it)
        if (n.pseudo != 0) {
            uaStyle = st, env.ua = &*uaStyle; // a generated box: only its own ::before / ::after rules style it
            const std::string_view suffix = n.pseudo == 1 ? "::before" : "::after";
            bool any = false;
            for (const Rule& r : m_rules) {
                if (!r.selector.ends_with(suffix) || !Matches(NodeId(n.parent), r.selector.substr(0, r.selector.size() - suffix.size()))) { continue; }
                ApplyDecls(st, r.declarations, env, false); // (content lands in st.content; later rules win)
                any = true;
            }
            for (const Rule& r : m_rules) { // !important declarations win over normal ones, whatever the specificity
                if (r.selector.ends_with(suffix) && Matches(NodeId(n.parent), r.selector.substr(0, r.selector.size() - suffix.size()))) { ApplyDecls(st, r.declarations, env, true); }
            }
            if (!any || (st.content.empty() && st.contentRaw.empty())) { st.display = Display::None; } // no rule, or content: none -> no box
            n.text = st.content;
        } else {
            // The cascade (CSS Cascade 4, author origin): normal declarations by specificity then order, the style
            // attribute after them; then the !important ones the same way (an important declaration beats any normal one).
            std::vector<const Rule*> matched;
            m_ruleIndex->Candidates(n, m_bloom[i], candidates);
            bool revert = false;
            for (std::uint32_t k : candidates) {
                const Rule& r = m_rules[k];
                if (m_ruleIndex->revert[k] && Matches(NodeId(i), r.selector)) { revert = true; }
                if (!mediaOk[k]) { continue; } // @media
                if (!r.containers.empty() && !ContainerMatches(NodeId(i), r)) { continue; } // @container
                if (Matches(NodeId(i), r.selector)) { matched.push_back(&r); }
            }
            auto& cached = m_inlineCache[i]; // (the style attribute: parsed again only when it changes)
            if (cached.first != n.inlineStyle) {
                cached.first = n.inlineStyle, cached.second.clear();
                if (!n.inlineStyle.empty()) { for (ParsedDecl& p : ParseDecls(n.inlineStyle)) { cached.second.push_back({std::move(p.name), std::move(p.value), p.important}); } }
            }
            const std::vector<Decl>& inlineDecls = cached.second;
            if (!revert) { for (const Decl& dc : inlineDecls) { revert = revert || dc.value.starts_with("revert"); } }
            if (revert) { uaStyle = st, env.ua = &*uaStyle; }
            for (const Rule* r : matched) { ApplyDecls(st, r->declarations, env, false); }
            ApplyDecls(st, inlineDecls, env, false);
            // !important: layer order reversed (an earlier layer's important declaration wins; unlayered ones lose to layered)
            std::stable_sort(matched.begin(), matched.end(), [](const Rule* a, const Rule* b) { return a->layer > b->layer; });
            for (const Rule* r : matched) { ApplyDecls(st, r->declarations, env, true); }
            ApplyDecls(st, inlineDecls, env, true);
            for (const Rule* r : uaMatched) { ApplyDecls(st, r->declarations, env, true); } // (user-agent !important: last)
        }
        // currentColor (alpha < 0 sentinel) -> the element's own colour, then transitions / animations see real values
        {
            const Color color = st.color;
            auto fix = [&](Color& c) { if (c.a < 0) { c = color; } };
            fix(st.background), fix(st.outlineColor), fix(st.caretColor), fix(st.accentColor), fix(st.decorationColor);
            for (Color& c : st.borderColor) { fix(c); }
            for (BackgroundLayer& layer : st.backgrounds) { for (auto& stop : layer.stops) { fix(stop.first); } }
            for (Shadow& s : st.boxShadows) { fix(s.color); }
            for (Shadow& s : st.textShadows) { fix(s.color); }
        }
        if (n.userSize.x >= 0 && st.resize != 0 && st.resize != 3) { st.width = Length::Px(n.userSize.x); } // (resize: what the user dragged to)
        if (n.userSize.y >= 0 && st.resize != 0 && st.resize != 2) { st.height = Length::Px(n.userSize.y); }
        if (st.contentBox) { // px sizes are of the content box: grow them by the frame
            const float fx = st.padding.Horizontal() + st.border.Horizontal(), fy = st.padding.Vertical() + st.border.Vertical();
            for (Length* l : {&st.width, &st.minWidth, &st.maxWidth}) { if (l->unit == Length::Unit::Px) { l->value += fx; } }
            for (Length* l : {&st.height, &st.minHeight, &st.maxHeight}) { if (l->unit == Length::Unit::Px) { l->value += fy; } }
        }
        if (n.media && !n.media->active) { st.display = Display::None; } // (a timed element before its begin / after its end)
        if (n.media) { st.opacity *= n.media->fade; } // (enter / exit fades)
        if (st.backgroundClip == 3 && st.color.a < 0.5f) { // background-clip: text - the glyphs show the background: its colour (or the first gradient stop)
            Color b = st.background;
            if (b.a <= 0) { for (const BackgroundLayer& l : st.backgrounds) { if (!l.stops.empty()) { b = l.stops.front().first; break; } } }
            if (b.a > 0) { st.color = b; }
        }
        if (st.listInside && st.display == Display::ListItem && st.listStyle != ListStyle::None) { st.textIndent += st.listStyle >= ListStyle::Decimal ? st.fontSize * 1.6f : st.fontSize * 0.9f; } // (room for the marker)
        if (m_standards && st.floatSide != 0) { // floats are block-level (CSS 2 9.7 blockification); absolute ones do not float
            if (st.position == Position::Absolute) { st.floatSide = 0; }
            else if (st.display == Display::Inline || st.display == Display::InlineBlock) { st.display = Display::Block, st.inlineLevel = false; }
            else { st.inlineLevel = false; }
        }
        if (!m_standards) { st.floatSide = 0; }
        if (!m_standards && st.display != Display::None && st.display != Display::Grid) { st.display = Display::Flex; } // (no doctype: flex, as before)
        if (!m_standards) { st.inlineLevel = false; }
        if (i == 0) { m_rootFontSize = st.fontSize; } // rem resolves against the root (its own rem: the previous frame's)
        Animate(n, st);
        n.style = std::move(st);
        if (n.tag == "#text" && n.parent != kNoNode) { textStyleOf[n.parent] = NodeId(i); }
    }
    ResolveGeneratedContent();
}

/// CSS counters and the content of ::before / ::after with counter() / counters() / attr() / quotes, in document
/// order: counter-reset opens a counter on the element (its scope: the element, its later siblings and their
/// descendants), counter-increment / counter-set change the innermost one (implicitly reset at the root if none).
void Document::ResolveGeneratedContent() {
    bool any = false;
    for (const Node& n : m_nodes) { if (!n.style.contentRaw.empty() || !n.style.counterReset.empty() || !n.style.counterIncrement.empty()) { any = true; break; } }
    if (!any || m_nodes.empty()) { return; }
    std::map<std::string, std::vector<int>, std::less<>> counters;
    int quoteDepth = 0;
    auto format = [](int v, std::string_view style) {
        std::string out;
        if ((style == "lower-alpha" || style == "lower-latin" || style == "upper-alpha" || style == "upper-latin") && v > 0) {
            for (int k = v; k > 0; k = (k - 1) / 26) { out.insert(out.begin(), char((style.starts_with("lower") ? 'a' : 'A') + (k - 1) % 26)); }
        } else if ((style == "lower-roman" || style == "upper-roman") && v > 0 && v < 4000) {
            static constexpr std::pair<int, const char*> kRoman[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
            for (int k = v; k > 0;) { for (const auto& [n, t] : kRoman) { if (k >= n) { out += t, k -= n; break; } } }
            if (style == "upper-roman") { for (char& ch : out) { ch = char(ch - 'a' + 'A'); } }
        } else if (style == "decimal-leading-zero" && v >= 0 && v < 10) { out = "0" + std::to_string(v); }
        else if (style == "none") {}
        else { out = std::to_string(v); }
        return out;
    };
    std::function<void(NodeId)> visit = [&](NodeId id) {
        Node& n = m_nodes[id];
        if (n.style.display == Display::None && n.pseudo == 0) { return; }
        for (const auto& [name, v] : n.style.counterReset) { counters[name].push_back(v); } // (closed when the parent's subtree ends, below)
        for (const auto& [name, v] : n.style.counterSet) { auto& c = counters[name]; if (c.empty()) { c.push_back(0); } c.back() = v; }
        for (const auto& [name, v] : n.style.counterIncrement) { auto& c = counters[name]; if (c.empty()) { c.push_back(0); } c.back() += v; }
        if (n.pseudo != 0 && !n.style.contentRaw.empty()) {
            const std::string_view raw = n.style.contentRaw;
            const std::vector<std::string>& q = n.style.quotes;
            static const std::vector<std::string> kQuotes = {"\xE2\x80\x9C", "\xE2\x80\x9D", "\xE2\x80\x98", "\xE2\x80\x99"};
            const std::vector<std::string>& quotes = q.size() >= 2 ? q : kQuotes;
            std::string text;
            for (std::size_t i = 0; i < raw.size();) {
                const char c = raw[i];
                if (c == ' ') { ++i; continue; }
                if (c == '"' || c == '\'') {
                    const std::size_t close = raw.find(c, i + 1);
                    text += raw.substr(i + 1, close == std::string_view::npos ? std::string_view::npos : close - i - 1);
                    i = close == std::string_view::npos ? raw.size() : close + 1;
                    continue;
                }
                std::size_t end = raw.find_first_of(" (", i);
                const std::string_view word = raw.substr(i, end == std::string_view::npos ? std::string_view::npos : end - i);
                std::string_view args;
                if (end != std::string_view::npos && raw[end] == '(') {
                    const std::size_t close = raw.find(')', end);
                    args = raw.substr(end + 1, close == std::string_view::npos ? std::string_view::npos : close - end - 1);
                    end = close == std::string_view::npos ? raw.size() : close + 1;
                }
                i = end == std::string_view::npos ? raw.size() : end;
                const auto a = SplitCommas(args);
                if (word == "open-quote") { const std::size_t k = std::min<std::size_t>(std::size_t(quoteDepth), quotes.size() / 2 - 1) * 2; text += quotes[k]; ++quoteDepth; }
                else if (word == "close-quote") { quoteDepth = std::max(0, quoteDepth - 1); const std::size_t k = std::min<std::size_t>(std::size_t(quoteDepth), quotes.size() / 2 - 1) * 2 + 1; text += quotes[k]; }
                else if (word == "no-open-quote") { ++quoteDepth; }
                else if (word == "no-close-quote") { quoteDepth = std::max(0, quoteDepth - 1); }
                else if (word == "attr" && !a.empty() && n.parent != kNoNode) {
                    const std::string_view name = TrimAscii(a[0]);
                    const Node& origin = m_nodes[n.parent];
                    if (name == "id") { text += origin.id; }
                    else { for (const auto& [k, v] : origin.attributes) { if (k == name) { text += v; break; } } }
                } else if (word == "counter" && !a.empty()) {
                    const auto it = counters.find(TrimAscii(a[0]));
                    text += format(it == counters.end() || it->second.empty() ? 0 : it->second.back(), a.size() > 1 ? TrimAscii(a[1]) : "decimal");
                } else if (word == "counters" && !a.empty()) {
                    const auto it = counters.find(TrimAscii(a[0]));
                    std::string sep = a.size() > 1 ? std::string(TrimAscii(a[1])) : ".";
                    if (sep.size() >= 2 && (sep.front() == '"' || sep.front() == '\'')) { sep = sep.substr(1, sep.size() - 2); }
                    const std::string_view style = a.size() > 2 ? TrimAscii(a[2]) : "decimal";
                    if (it == counters.end() || it->second.empty()) { text += format(0, style); }
                    else { for (std::size_t k = 0; k < it->second.size(); ++k) { text += (k ? sep : "") + format(it->second[k], style); } }
                }
            }
            n.text = text;
            n.style.content = text.empty() ? std::string("\x01") : text; // (non-empty: the box exists)
            if (text.empty()) { n.text.clear(); }
        }
        for (NodeId c : n.children) { visit(c); }
        // the scope of counters reset by this element's children ends with this element
        for (NodeId c : n.children) { for (const auto& [name, v] : m_nodes[c].style.counterReset) { auto& s = counters[name]; if (!s.empty()) { s.pop_back(); } } }
    };
    visit(0);
}

// ------------------------------------------------------------------------------------------------- layout

namespace {

bool BlankText(const Node& n) {
    if (n.tag != "#text") { return false; }
    if (n.style.whiteSpace == WhiteSpace::Pre || n.style.whiteSpace == WhiteSpace::PreWrap) { return n.text.empty(); }
    for (char c : n.text) { if (c != ' ' && c != '\n' && c != '\t' && c != '\r') { return false; } }
    return true;
}
constexpr float kAscent = 0.8f, kDescent = 0.2f; ///< of the font size: the em box around the baseline (TextMeasure has no metrics)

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
/// A word (text between spaces) cut where UAX #14 allows a line to break inside it: after hyphens, between CJK
/// characters (not before 。or after「), around dashes... Plain ASCII words without '-' or '/' stay whole (fast path).
std::vector<std::string_view> BreakPieces(std::string_view word) {
    bool simple = true;
    for (char c : word) { if (static_cast<unsigned char>(c) >= 0x80 || c == '-' || c == '/' || c == '?' || c == '!') { simple = false; break; } }
    if (simple || word.size() < 2) { return {word}; }
    std::vector<text::LineBreak> breaks;
    text::FindLineBreaks(word, breaks);
    std::vector<std::string_view> pieces;
    std::size_t from = 0;
    for (const text::LineBreak& b : breaks) {
        if (b.offset <= from || b.offset >= word.size()) { continue; }
        pieces.push_back(word.substr(from, b.offset - from));
        from = b.offset;
    }
    pieces.push_back(word.substr(from));
    return pieces;
}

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
            const std::vector<std::string_view> pieces = maxWidth > 0 ? BreakPieces(word) : std::vector<std::string_view>{word};
            for (std::size_t q = 0; q < pieces.size(); ++q) {
                const std::string sep = q > 0 ? std::string() : collapse ? (line.empty() || spaces.empty() ? std::string() : std::string(" ")) : std::string(spaces);
                std::string candidate = line + sep + std::string(pieces[q]);
                if (!line.empty() && maxWidth > 0 && width(candidate) > avail() + 0.01f) {
                    lines.push_back(std::move(line));
                    line = std::string(pieces[q]);
                } else {
                    line = std::move(candidate);
                }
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

float Clamp(float v, const Length& mn, const Length& mx, float parent, const CssEnv& env) {
    if (!mx.IsAuto()) { v = std::min(v, mx.Resolve(parent, v, env)); }
    if (!mn.IsAuto()) { v = std::max(v, mn.Resolve(parent, v, env)); }
    return std::max(v, 0.0f);
}

/// The fixed (px-like) size of a length: px, em, rem, vw / vh / vmin / vmax and calc() without a percent; -1 when
/// the length depends on the container (auto / percent / calc with %).
float Fixed(const Length& l, const CssEnv& env) {
    if (l.IsAuto() || l.unit == Length::Unit::Percent) { return -1; }
    if (l.unit == Length::Unit::Expr && l.expr) {
        for (const CalcToken& t : *l.expr) { if (t.kind == CalcToken::Kind::Percent) { return -1; } }
    }
    return l.Resolve(-1, -1, env);
}

} // namespace

float Document::TextWidth(const Style& st, std::string_view text, const TextMeasure& measure) const {
    const Font* font = NodeFont(st);
    float w = 0;
    if (st.smallCaps) { SmallCapsRuns(text, [&](std::string_view run, bool small) { w += measure.Width(run, st.fontSize * (small ? kSmallCaps : 1.0f), font); }); }
    else { w = measure.Width(text, st.fontSize, font); }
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
    // grid-template-areas: each named area is the bounding box of its cells
    const int areaRows = int(st.gridAreas.size());
    int areaCols = 0;
    std::vector<std::vector<std::string_view>> areaCells;
    for (const std::string& row : st.gridAreas) { areaCells.push_back(SplitSpaces(row)); areaCols = std::max(areaCols, int(areaCells.back().size())); }
    auto areaOf = [&](const std::string& name, int& col, int& colSpan, int& row, int& rowSpan) {
        int c0 = 1 << 20, c1 = -1, r0 = 1 << 20, r1 = -1;
        for (int r = 0; r < areaRows; ++r) {
            for (int c = 0; c < int(areaCells[std::size_t(r)].size()); ++c) {
                if (areaCells[std::size_t(r)][std::size_t(c)] == name) { c0 = std::min(c0, c), c1 = std::max(c1, c), r0 = std::min(r0, r), r1 = std::max(r1, r); }
            }
        }
        if (c1 < 0) { return false; }
        col = c0, colSpan = c1 - c0 + 1, row = r0, rowSpan = r1 - r0 + 1;
        return true;
    };
    int nCols = std::max({1, int(st.gridColumns.size()), areaCols});
    for (NodeId k : kids) { // explicit positions beyond the template add (auto) columns
        const Style& cs = m_nodes[k].style;
        if (cs.gridColumnStart > 0 && cs.gridColumnSpan > 0) { nCols = std::max(nCols, std::min(cs.gridColumnStart - 1 + cs.gridColumnSpan, 64)); }
    }
    // grid-auto-flow: column fills the explicit rows column by column: placed on the transposed grid ("lanes" across)
    const bool columnFlow = st.gridColumnFlow;
    const int nRowsFixed = std::max({1, int(st.gridRows.size()), areaRows});
    const int nLanes = columnFlow ? nRowsFixed : nCols;
    // placement: items with both lines first, then the rest line by line (CSS "sparse" auto-placement; dense restarts)
    std::vector<std::vector<char>> used;
    auto taken = [&](int r, int c) { return r < int(used.size()) && used[std::size_t(r)][std::size_t(c)]; };
    auto fits = [&](int r, int c, int rs, int cs) {
        if (c < 0 || c + cs > nLanes) { return false; }
        for (int y = r; y < r + rs; ++y) { for (int x = c; x < c + cs; ++x) { if (taken(y, x)) { return false; } } }
        return true;
    };
    auto mark = [&](const GridSolution::Place& p) {
        while (int(used.size()) < p.row + p.rowSpan) { used.emplace_back(std::size_t(nLanes), char(0)); }
        for (int y = p.row; y < p.row + p.rowSpan; ++y) { for (int x = p.col; x < std::min(nLanes, p.col + p.colSpan); ++x) { used[std::size_t(y)][std::size_t(x)] = 1; } }
    };
    out.places.resize(kids.size());
    std::vector<bool> placed(kids.size(), false);
    auto spans = [&](const Style& cs, int& col, int& colSpan, int& row, int& rowSpan) { // (in lanes / lines)
        int c, cSpan, r, rSpan;
        if (!cs.gridArea.empty() && areaOf(cs.gridArea, c, cSpan, r, rSpan)) {}
        else {
            c = cs.gridColumnStart > 0 ? cs.gridColumnStart - 1 : cs.gridColumnStart < 0 ? std::max(0, nCols + cs.gridColumnStart) : -1;
            cSpan = cs.gridColumnSpan > 0 ? cs.gridColumnSpan : std::max(1, nCols + 2 + cs.gridColumnSpan - (c + 1)); // "a / -1": to the last line
            cSpan = std::clamp(cSpan, 1, nCols);
            if (c >= 0) { c = std::min(c, nCols - cSpan); }
            r = cs.gridRowStart > 0 ? cs.gridRowStart - 1 : -1;
            rSpan = std::clamp(cs.gridRowSpan > 0 ? cs.gridRowSpan : 1, 1, 64);
        }
        if (columnFlow) { col = r, colSpan = std::min(rSpan, nLanes), row = c, rowSpan = cSpan; }
        else { col = c, colSpan = cSpan, row = r, rowSpan = rSpan; }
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
            for (p.col = 0; p.col + colSpan <= nLanes && !fits(row, p.col, rowSpan, colSpan); ++p.col) {}
            if (p.col + colSpan > nLanes) { p.col = 0; } // (no room: overlap)
        } else {
            if (st.gridDense) { curRow = 0, curCol = 0; } // dense: the first hole that fits
            while (!fits(curRow, curCol, rowSpan, colSpan)) {
                if (++curCol + colSpan > nLanes) { curCol = 0, ++curRow; }
            }
            p.row = curRow, p.col = curCol;
            curCol += colSpan;
        }
        out.places[i] = p, mark(p);
    }
    int nRows = std::max<int>(int(used.size()), std::max(int(st.gridRows.size()), areaRows));
    if (columnFlow) { // back from lanes / lines to columns / rows
        nCols = std::max({1, int(st.gridColumns.size()), int(used.size()), areaCols});
        for (GridSolution::Place& p : out.places) { std::swap(p.col, p.row), std::swap(p.colSpan, p.rowSpan); }
        nRows = nRowsFixed;
    }
    // track sizes: px, % of the box, auto = the largest single-span item, fr = shares of what is left
    auto sizeTracks = [&](const std::vector<Track>& explicitTracks, const std::vector<Track>& implicitTracks, int n, float avail, float gap, auto&& content) {
        std::vector<Track> tracks = explicitTracks; // implicit tracks: grid-auto-rows / -columns, repeated
        for (int i = int(tracks.size()); i < n && !implicitTracks.empty(); ++i) { tracks.push_back(implicitTracks[std::size_t(i - int(explicitTracks.size())) % implicitTracks.size()]); }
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
    out.cols = sizeTracks(st.gridColumns, st.gridAutoColumns, nCols, width, st.columnGap, [&](int c) {
        float w = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            if (out.places[i].col != c || out.places[i].colSpan != 1) { continue; }
            const Style& cs = m_nodes[kids[i]].style;
            const float fixed = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
            w = std::max(w, (fixed >= 0 ? fixed : ContentSize(kids[i], -1.0f, measure).x) + cs.margin.Horizontal());
        }
        return w;
    });
    out.rows = sizeTracks(st.gridRows, st.gridAutoRows, nRows, height, st.rowGap, [&](int r) {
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
    const Style& st = m_nodes[id].style;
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
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        float w = !cs.width.IsAuto() ? cs.width.Resolve(cw, aw, env) : justify == Align::Stretch ? aw : std::min(aw, ContentSize(kids[i], aw, measure).x);
        w = Clamp(w, cs.minWidth, cs.maxWidth, cw, env);
        float h = !cs.height.IsAuto() ? cs.height.Resolve(ch, ah, env) : (cs.aspectRatio > 0 && align != Align::Stretch) ? w / cs.aspectRatio
                  : align == Align::Stretch ? ah : ContentSize(kids[i], w, measure).y;
        h = Clamp(h, cs.minHeight, cs.maxHeight, ch, env);
        const float x = cell.min.x + cs.margin.left + (justify == Align::Center ? (aw - w) * 0.5f : justify == Align::End ? aw - w : 0.0f);
        const float y = cell.min.y + cs.margin.top + (align == Align::Center ? (ah - h) * 0.5f : align == Align::End ? ah - h : 0.0f);
        k.box = Rect::FromPosSize({x, y}, {w, h});
        LayoutNode(kids[i], measure);
    }
}

float Document::InlineRunWidth(const std::vector<NodeId>& run, bool maxContent, const TextMeasure& measure) {
    float line = 0, best = 0;
    bool lastSpace = true;
    std::function<void(NodeId)> walk = [&](NodeId k) {
        const Node& node = m_nodes[k];
        if (!InFlow(k)) { return; }
        const Style& s = node.style;
        if (node.tag == "#text") {
            const bool collapse = s.whiteSpace == WhiteSpace::Normal || s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::PreLine;
            const bool newlines = !collapse || s.whiteSpace == WhiteSpace::PreLine;
            const bool nowrap = s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::Pre;
            std::string word;
            auto endWord = [&] {
                if (word.empty()) { return; }
                const float w = TextWidth(s, word, measure);
                line += w;
                if (!maxContent && !nowrap) { best = std::max(best, w), line = 0; }
                word.clear(), lastSpace = false;
            };
            for (char c : node.text) {
                if (c == '\n' && newlines) { endWord(), best = std::max(best, line), line = 0, lastSpace = true; continue; }
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    endWord();
                    if (!collapse || !lastSpace) { if (maxContent || nowrap) { line += TextWidth(s, " ", measure); } }
                    lastSpace = true;
                    continue;
                }
                word += c;
            }
            endWord();
            return;
        }
        if (node.tag == "br") { best = std::max(best, line), line = 0, lastSpace = true; return; }
        if (s.display == Display::Inline) {
            line += s.margin.left + s.border.left + s.padding.left;
            for (NodeId c : node.children) { walk(c); }
            line += s.margin.right + s.border.right + s.padding.right;
            return;
        }
        const float fixed = Fixed(s.width, CssEnv{s.fontSize, m_rootFontSize, m_viewport});
        const float w = (fixed >= 0 ? fixed : FlowContainer(k) ? FlowIntrinsicWidth(k, maxContent, measure) : ContentSize(k, maxContent ? -1.0f : 0.0f, measure).x) + s.margin.Horizontal();
        if (maxContent) { line += w; } else { best = std::max(best, w); }
        lastSpace = false;
    };
    for (NodeId k : run) { walk(k); }
    return std::max(best, line);
}

/// min-content (the widest unbreakable piece) or max-content (nothing wraps) width of a block container, border box.
float Document::FlowIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal();
    const float fixed = Fixed(st.width, CssEnv{st.fontSize, m_rootFontSize, m_viewport});
    if (fixed >= 0) { return fixed; }
    float best = 0;
    std::vector<NodeId> run;
    auto flush = [&] { if (!run.empty()) { best = std::max(best, InlineRunWidth(run, maxContent, measure)), run.clear(); } };
    for (NodeId c : n.children) {
        if (!InFlow(c)) { continue; }
        if (!BlockLevel(c)) { run.push_back(c); continue; }
        flush();
        const Style& cs = m_nodes[c].style;
        const float cf = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
        const float cw = cf >= 0 ? cf : FlowContainer(c) ? FlowIntrinsicWidth(c, maxContent, measure) : ContentSize(c, maxContent ? -1.0f : 0.0f, measure).x;
        best = std::max(best, cw + cs.margin.Horizontal());
    }
    flush();
    return best + frame;
}

Vec2 Document::ContentSize(NodeId id, float availableWidth, const TextMeasure& measure) {
    if (Orthogonal(id)) { // the sideways box: its inline size is the physical height (when given), its content's height our width
        const NodeId saved = m_orthoBusy;
        m_orthoBusy = id;
        SwapAxes(id);
        const Style& s = m_nodes[id].style;
        const float inlineSize = s.width.unit == Length::Unit::Px ? s.width.value : -1.0f;
        const Vec2 z = ContentSize(id, inlineSize, measure);
        m_orthoBusy = saved;
        SwapAxes(id);
        return {z.y, z.x};
    }
    if (m_standards && m_nodes[id].style.display == Display::Table) { // shrink-to-fit between its min- and max-content widths
        const Style& ts = m_nodes[id].style;
        float w = Fixed(ts.width, CssEnv{ts.fontSize, m_rootFontSize, m_viewport});
        if (w < 0) {
            const float maxc = TableIntrinsicWidth(id, true, measure);
            w = availableWidth < 0 ? maxc : std::min(std::max(TableIntrinsicWidth(id, false, measure), availableWidth), maxc);
        }
        const Rect saved = m_nodes[id].box;
        m_nodes[id].box = Rect::FromPosSize(saved.min, {w, 0});
        const float h = LayoutTable(id, w, measure);
        m_nodes[id].box = saved;
        return {w, h};
    }
    if (FlowContainer(id)) { // standards mode: shrink-to-fit width (or the given one), then the height of the flow at it
        Node& f = m_nodes[id];
        const Style& fs = f.style;
        const float fixed = Fixed(fs.width, CssEnv{fs.fontSize, m_rootFontSize, m_viewport});
        float w = fixed;
        if (w < 0) {
            const float maxc = FlowIntrinsicWidth(id, true, measure);
            w = availableWidth < 0 ? maxc : std::min(std::max(FlowIntrinsicWidth(id, false, measure), availableWidth), maxc);
        }
        const Rect saved = f.box;
        f.box = Rect::FromPosSize(saved.min, {w, 0});
        float ch = 0;
        (void)LayoutFlow(id, false, ch, measure, true, true);
        const Vec2 size{w, m_nodes[id].box.max.y - m_nodes[id].box.min.y};
        m_nodes[id].box = saved;
        return size;
    }
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal(), frameV = st.padding.Vertical() + st.border.Vertical();
    float inner = availableWidth < 0 ? -1.0f : std::max(0.0f, availableWidth - frame);
    const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
    const float fixedW = Fixed(st.width, env), fixedH = Fixed(st.height, env);
    if (fixedW >= 0) { inner = std::max(0.0f, fixedW - frame); }
    float w = 0, h = 0;
    if (n.edit) { // fields: about 20 characters wide, `rows` lines tall
        w = inner > 0 && st.width.IsAuto() ? std::min(inner, st.fontSize * 11.0f) : st.fontSize * 11.0f;
        h = float(n.rows) * LineHeight(st);
    } else if (!n.src.empty() || n.image.IsValid() || (n.media && n.media->embedTried)) { // images: natural size, aspect kept when one side is set
        w = n.imageSize.x, h = n.imageSize.y;
        if (fixedW >= 0 && w > 0) {
            h *= inner / w, w = inner;
        } else if (fixedH >= 0 && h > 0) {
            const float ih = std::max(0.0f, fixedH - frameV);
            w *= ih / h, h = ih;
        }
    } else if (!n.text.empty() && !TextInChild(n)) {
        const auto lines = WrapText(st, n.text, inner, measure);
        for (std::size_t i = 0; i < lines.size(); ++i) { w = std::max(w, TextWidth(st, lines[i], measure) + (i == 0 ? st.textIndent : 0.0f)); }
        h = float(lines.size()) * LineHeight(st);
    }
    if (st.aspectRatio > 0) { // one side given: the other follows
        if (fixedW >= 0 && st.height.IsAuto()) { h = std::max(h, fixedW / st.aspectRatio - frameV); }
        else if (fixedH >= 0 && st.width.IsAuto()) { w = std::max(w, fixedH * st.aspectRatio - frame); }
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
    const bool wrapRows = st.direction == Direction::Row && st.wrap && inner > 0;
    float lineW = 0, lineH = 0, wrappedH = 0, widest = 0; // flex-wrap rows: lines break where the next item would overflow
    int lines = 0, onLine = 0;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None || cs.position == Position::Absolute || BlankText(m_nodes[c])) { continue; } // out of the flow
        ++visible;
        Vec2 cz = ContentSize(c, st.direction == Direction::Column ? inner : -1.0f, measure);
        const CssEnv cenv{cs.fontSize, m_rootFontSize, m_viewport};
        const float cw = Fixed(cs.width, cenv), chh = Fixed(cs.height, cenv);
        cz.x = cw >= 0 ? cw : cz.x;
        cz.y = chh >= 0 ? chh : cz.y;
        if (wrapRows && !cs.flexBasis.IsAuto()) { // (lines break on the flex basis, as the layout does)
            const float b = cs.flexBasis.Resolve(inner, -1, cenv);
            if (b >= 0) { cz.x = b; }
        }
        cz.x += cs.margin.Horizontal(), cz.y += cs.margin.Vertical();
        if (st.direction == Direction::Row) { w += cz.x, h = std::max(h, cz.y); }
        else { w = std::max(w, cz.x), h += cz.y; }
        if (wrapRows) {
            if (onLine > 0 && lineW + st.columnGap + cz.x > inner + 0.01f) { wrappedH += lineH + st.rowGap, widest = std::max(widest, lineW), lineW = 0, lineH = 0, onLine = 0, ++lines; }
            lineW += (onLine > 0 ? st.columnGap : 0.0f) + cz.x, lineH = std::max(lineH, cz.y), ++onLine;
        }
    }
    if (visible > 1) { (st.direction == Direction::Row ? w : h) += (st.direction == Direction::Row ? st.columnGap : st.rowGap) * float(visible - 1); }
    if (wrapRows && lines > 0) { w = std::max(widest, lineW), h = wrappedH + lineH; } // (more than one line: their heights stack)
    return {w + frame, h + frameV};
}


// ------------------------------------------------------------------------------------------------- normal flow
// Standards-mode documents (<!DOCTYPE html>): block containers stack their block-level children (CSS 2 block
// formatting: margins collapse between siblings, through empty blocks and with a first / last child), and lay out
// runs of inline-level children in line boxes (inline formatting: text from several elements shares lines, baselines
// align, vertical-align shifts, white-space decides collapsing and wrapping, text-align places each line).


bool Document::InFlow(NodeId c) const {
    const Style& s = m_nodes[c].style;
    return s.display != Display::None && s.position != Position::Absolute;
}
bool Document::BlockLevel(NodeId c) const {
    const Node& n = m_nodes[c];
    return n.tag != "#text" && n.tag != "br" && !n.style.inlineLevel && n.style.display != Display::Inline;
}
/// writing-mode: an element whose writing mode differs from its parent's. It is laid out horizontally in a sideways box
/// (its own axes swapped: width <-> height, edges turned with it) and drawn turned 90 degrees about its centre; to its
/// parent it is an atomic box (like a flex container) with the swapped size.
bool Document::Orthogonal(NodeId id) const {
    const Node& n = m_nodes[id];
    return id != m_orthoBusy && n.style.writing != 0 && n.parent != kNoNode && m_nodes[n.parent].style.writing != n.style.writing && n.tag != "#text";
}

void Document::SwapAxes(NodeId id) { // physical <-> sideways: turning 90 degrees clockwise puts the virtual top on the physical right
    Style& s = m_nodes[id].style;
    std::swap(s.width, s.height), std::swap(s.minWidth, s.minHeight), std::swap(s.maxWidth, s.maxHeight);
    auto turn = [](Edges& e, bool forward) { e = forward ? Edges{e.right, e.bottom, e.left, e.top} : Edges{e.left, e.top, e.right, e.bottom}; };
    const bool forward = m_orthoBusy == id; // (forward when entering the sideways box)
    turn(s.padding, forward), turn(s.border, forward);
}

/// (standards mode) The element's own text lives in its text child (see Layout): it is laid out and drawn there.
bool Document::TextInChild(const Node& n) const {
    if (!m_standards || n.tag == "#text" || n.edit || n.pseudo != 0) { return false; }
    for (NodeId k : n.children) { if (m_nodes[k].tag == "#text" && !m_nodes[k].text.empty()) { return true; } }
    return false;
}

bool Document::FlowContainer(NodeId c) const {
    if (!m_standards || m_nodes[c].tag == "#text" || Orthogonal(c)) { return false; }
    if (!m_nodes[c].src.empty() || m_nodes[c].image.IsValid() || (m_nodes[c].media && m_nodes[c].media->embedTried)) { return false; } // (replaced elements: sized by their content)
    if (m_nodes[c].edit) { return false; } // (fields: `rows` lines of their own text, not a flow of children - in a flex row they collapsed to their padding)
    const Display d = m_nodes[c].style.display;
    return d == Display::Block || d == Display::ListItem || d == Display::FlowRoot || d == Display::InlineBlock || d == Display::TableCell;
}

// ------------------------------------------------------------------------------------------------- tables
// CSS 2 17.5 automatic table layout, separated borders: columns get their cells' min-content / max-content widths
// (spanning cells spread the rest evenly), the table is shrink-to-fit (or its width), extra space goes to the columns
// in proportion to their max-content widths; rows are as tall as their tallest cell, cells are stretched to the row
// and their content placed by vertical-align. Row groups: thead first, tfoot last. Captions above the rows.

struct Document::TableGrid {
    struct Cell { NodeId node; int row, col, span; };
    std::vector<NodeId> rows, captions;
    std::vector<Cell> cells;
    int cols = 0;
};

void Document::BuildTable(NodeId id, TableGrid& g) const {
    std::vector<NodeId> head, body, foot;
    for (NodeId c : m_nodes[id].children) {
        const Node& k = m_nodes[c];
        if (k.style.display == Display::None || k.tag == "#text") { continue; }
        if (k.tag == "caption") { g.captions.push_back(c); continue; }
        if (k.style.display == Display::TableRowGroup) {
            auto& into = k.tag == "thead" ? head : k.tag == "tfoot" ? foot : body;
            for (NodeId r : k.children) { if (m_nodes[r].style.display == Display::TableRow) { into.push_back(r); } }
        } else if (k.style.display == Display::TableRow) {
            body.push_back(c);
        }
    }
    for (auto* part : {&head, &body, &foot}) { g.rows.insert(g.rows.end(), part->begin(), part->end()); }
    for (std::size_t r = 0; r < g.rows.size(); ++r) {
        int col = 0;
        for (NodeId c : m_nodes[g.rows[r]].children) {
            const Node& cell = m_nodes[c];
            if (cell.style.display == Display::None || cell.tag == "#text") { continue; }
            int span = 1;
            for (const auto& [name, value] : cell.attributes) { if (name == "colspan") { span = std::clamp(std::atoi(value.c_str()), 1, 64); } }
            g.cells.push_back({c, int(r), col, span});
            col += span;
        }
        g.cols = std::max(g.cols, col);
    }
}

std::vector<float> Document::TableColumns(NodeId id, const TableGrid& g, float available, bool fixedWidth, float& tableWidth, const TextMeasure& measure) {
    const Style& st = m_nodes[id].style;
    const float sx = st.borderSpacingX, frame = st.padding.Horizontal() + st.border.Horizontal();
    const int n = std::max(g.cols, 1);
    std::vector<float> mn(std::size_t(n), 0.0f), mx(std::size_t(n), 0.0f);
    auto cellWidths = [&](NodeId c, float& lo, float& hi) {
        const Style& cs = m_nodes[c].style;
        lo = FlowIntrinsicWidth(c, false, measure), hi = std::max(lo, FlowIntrinsicWidth(c, true, measure));
        const float fixed = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
        if (fixed >= 0) { lo = std::max(lo, fixed), hi = std::max(lo, fixed); }
    };
    for (const auto& cell : g.cells) {
        if (cell.span != 1) { continue; }
        float lo, hi;
        cellWidths(cell.node, lo, hi);
        mn[std::size_t(cell.col)] = std::max(mn[std::size_t(cell.col)], lo), mx[std::size_t(cell.col)] = std::max(mx[std::size_t(cell.col)], hi);
    }
    for (const auto& cell : g.cells) { // spanning cells: what their columns lack, shared evenly
        if (cell.span == 1) { continue; }
        float lo, hi, haveLo = sx * float(cell.span - 1), haveHi = haveLo;
        cellWidths(cell.node, lo, hi);
        const int end = std::min(cell.col + cell.span, n);
        for (int k = cell.col; k < end; ++k) { haveLo += mn[std::size_t(k)], haveHi += mx[std::size_t(k)]; }
        for (int k = cell.col; k < end; ++k) {
            if (lo > haveLo) { mn[std::size_t(k)] += (lo - haveLo) / float(end - cell.col); }
            if (hi > haveHi) { mx[std::size_t(k)] += (hi - haveHi) / float(end - cell.col); }
            mx[std::size_t(k)] = std::max(mx[std::size_t(k)], mn[std::size_t(k)]);
        }
    }
    float sumMin = sx * float(n + 1), sumMax = sumMin;
    for (int k = 0; k < n; ++k) { sumMin += mn[std::size_t(k)], sumMax += mx[std::size_t(k)]; }
    for (NodeId cap : g.captions) { sumMin = std::max(sumMin, FlowIntrinsicWidth(cap, false, measure)); }
    const float content = fixedWidth ? std::max(available, sumMin) : std::max(sumMin, std::min(sumMax, available < 0 ? sumMax : available));
    tableWidth = content + frame;
    const float space = content - sx * float(n + 1), minCols = sumMin - sx * float(n + 1), maxCols = sumMax - sx * float(n + 1);
    std::vector<float> w(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k) {
        const std::size_t i = std::size_t(k);
        if (space >= maxCols) { w[i] = mx[i] + (space - maxCols) * (maxCols > 0 ? mx[i] / maxCols : 1.0f / float(n)); }
        else if (maxCols > minCols) { w[i] = mn[i] + (mx[i] - mn[i]) * std::max(0.0f, (space - minCols) / (maxCols - minCols)); }
        else { w[i] = mn[i]; }
    }
    return w;
}

float Document::TableIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure) {
    TableGrid g;
    BuildTable(id, g);
    float width = 0;
    (void)TableColumns(id, g, maxContent ? -1.0f : 0.0f, false, width, measure);
    return width;
}

float Document::LayoutTable(NodeId id, float width, const TextMeasure& measure) {
    TableGrid g;
    BuildTable(id, g);
    Node& t = m_nodes[id];
    t.lines.clear(), t.fragments.clear();
    const Style& st = t.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal();
    float tableWidth = 0;
    const std::vector<float> cols = TableColumns(id, g, std::max(0.0f, width - frame), true, tableWidth, measure);
    const float x0 = t.box.min.x + st.border.left + st.padding.left, y0 = t.box.min.y + st.border.top + st.padding.top;
    const float contentW = std::max(0.0f, width - frame), sx = st.borderSpacingX, sy = st.borderSpacingY;
    float y = y0;
    for (NodeId cap : g.captions) {
        m_nodes[cap].box = Rect::FromPosSize({x0, y}, {contentW, 0});
        float ch = 0;
        (void)LayoutFlow(cap, false, ch, measure, true, true);
        y = m_nodes[cap].box.max.y;
    }
    y += sy;
    std::vector<float> colX(cols.size() + 1, x0 + sx);
    for (std::size_t k = 0; k < cols.size(); ++k) { colX[k + 1] = colX[k] + cols[k] + sx; }
    for (std::size_t r = 0; r < g.rows.size(); ++r) {
        const Style& rs = m_nodes[g.rows[r]].style;
        float rowH = Fixed(rs.height, CssEnv{rs.fontSize, m_rootFontSize, m_viewport});
        rowH = std::max(rowH, 0.0f);
        std::vector<std::pair<NodeId, float>> placed; // cell, its content height
        for (const auto& cell : g.cells) {
            if (cell.row != int(r)) { continue; }
            const std::size_t c0 = std::size_t(std::min(cell.col, int(cols.size()))), c1 = std::size_t(std::min(cell.col + cell.span, int(cols.size())));
            const float cw = std::max(0.0f, colX[c1] - colX[c0] - sx);
            m_nodes[cell.node].box = Rect::FromPosSize({colX[c0], y}, {cw, 0});
            float ch = 0;
            (void)LayoutFlow(cell.node, false, ch, measure, true, true);
            const float h = m_nodes[cell.node].box.max.y - m_nodes[cell.node].box.min.y;
            rowH = std::max(rowH, h);
            placed.push_back({cell.node, h});
        }
        for (const auto& [c, h] : placed) { // stretched to the row; the content placed by vertical-align
            Node& cell = m_nodes[c];
            cell.box.max.y = y + rowH;
            const VerticalAlign va = cell.style.verticalAlign;
            const float off = va == VerticalAlign::Middle ? (rowH - h) * 0.5f : va == VerticalAlign::Bottom ? rowH - h : 0.0f;
            if (off > 0.01f) { for (NodeId k : cell.children) { Translate(k, {0, off}); } }
        }
        m_nodes[g.rows[r]].box = Rect::FromPosSize({x0 + sx, y}, {std::max(0.0f, contentW - 2 * sx), rowH});
        y += rowH + sy;
    }
    for (NodeId c : t.children) { // row groups: the union of their rows
        Node& k = m_nodes[c];
        if (k.style.display != Display::TableRowGroup) { continue; }
        Rect u{{1e9f, 1e9f}, {-1e9f, -1e9f}};
        for (NodeId r : k.children) { const Rect& b = m_nodes[r].box; u.min.x = std::min(u.min.x, b.min.x), u.min.y = std::min(u.min.y, b.min.y), u.max.x = std::max(u.max.x, b.max.x), u.max.y = std::max(u.max.y, b.max.y); }
        k.box = u.max.x >= u.min.x ? u : Rect::FromPosSize({x0, y0}, {0, 0});
    }
    const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
    float h = y - y0 + st.padding.Vertical() + st.border.Vertical();
    if (!st.height.IsAuto()) { h = std::max(h, st.height.Resolve(0, 0, env)); }
    return h;
}
bool Document::CollapsesTop(NodeId c) const { // its top margin can merge with its first child's
    const Style& s = m_nodes[c].style;
    return c != 0 && (s.display == Display::Block || s.display == Display::ListItem) && !s.inlineLevel && s.overflow == Overflow::Visible &&
           s.border.top == 0 && s.padding.top == 0;
}
bool Document::CollapsesBottom(NodeId c) const {
    const Style& s = m_nodes[c].style;
    return c != 0 && (s.display == Display::Block || s.display == Display::ListItem) && !s.inlineLevel && s.overflow == Overflow::Visible &&
           s.border.bottom == 0 && s.padding.bottom == 0 && s.height.IsAuto() && s.minHeight.IsAuto();
}
Document::Strut Document::TopStrut(NodeId c) const {
    Strut s;
    s.Add(m_nodes[c].style.margin.top);
    if (FlowContainer(c) && CollapsesTop(c)) {
        for (NodeId k : m_nodes[c].children) {
            if (!InFlow(k) || BlankText(m_nodes[k])) { continue; }
            if (BlockLevel(k)) {
                const Strut inner = TopStrut(k);
                s.pos = std::max(s.pos, inner.pos), s.neg = std::min(s.neg, inner.neg);
            }
            break; // (the first in-flow child decides: inline content stops the collapsing)
        }
    }
    return s;
}

/// Lays out a block container's children inside its box (min, width set). `topAbsorbed`: its first block child's top
/// margin already merged into this box's (the parent applied it). `contentHeight` out. With sizeSelf the box's height
/// is set (auto: the content); returns the margin left below the last child when it collapses through the bottom.
std::pair<float, float> Document::FloatBand(float top, float bottom, float x0, float x1) const {
    float l = x0, r = x1;
    if (m_floats) {
        for (const FloatBox& f : *m_floats) {
            if (f.rect.min.y >= bottom || f.rect.max.y <= top) { continue; }
            if (f.left) { l = std::max(l, f.rect.max.x); } else { r = std::min(r, f.rect.min.x); }
        }
    }
    return {l, r};
}

/// The height percentages of node id's height resolve against (normal flow): the parent's content height when it is
/// definite (a length, a percentage of a definite height, the root / viewport), else -1 (the percentage acts as auto).
float Document::HeightBase(NodeId id) const {
    const NodeId p = m_nodes[id].parent;
    if (p == kNoNode) { return m_viewport.y; }
    const Node& pn = m_nodes[p];
    const Style& ps = pn.style;
    const float frame = ps.padding.Vertical() + ps.border.Vertical();
    if (p == 0) { return std::max(0.0f, pn.box.max.y - pn.box.min.y - frame); }
    const CssEnv env{ps.fontSize, m_rootFontSize, m_viewport};
    if (ps.height.unit == Length::Unit::Percent) {
        const float b = HeightBase(p);
        return b < 0 ? -1.0f : std::max(0.0f, ps.height.Resolve(b, 0, env) - frame);
    }
    if (ps.height.IsAuto() || ps.height.unit == Length::Unit::Expr) { return -1.0f; }
    return std::max(0.0f, ps.height.Resolve(0, 0, env) - frame);
}

bool Document::HeightAuto(NodeId id) const {
    const Length& h = m_nodes[id].style.height;
    return h.IsAuto() || (h.unit == Length::Unit::Percent && HeightBase(id) < 0);
}

/// Multi-column layout (columns / column-count / column-width): the content is laid out at the column width, then its
/// block children and line boxes are dealt into the columns in order, the column height balanced (the smallest that
/// fits them into the column count). Inline boxes spanning a moved line keep their box (their text moves).
Document::Strut Document::LayoutColumns(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf, bool newContext) {
    Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frameX = st.border.Horizontal() + st.padding.Horizontal();
    const float W = std::max(0.0f, n.box.max.x - n.box.min.x - frameX);
    const float gap = st.columnGap > 0 ? st.columnGap : st.fontSize;
    int count = st.columnCount > 0 ? st.columnCount : 1 << 20;
    if (st.columnWidth > 0) { count = std::min(count, std::max(1, int((W + gap) / (st.columnWidth + gap)))); }
    count = std::max(1, std::min(count, 32));
    const float colW = std::max(0.0f, (W - gap * float(count - 1)) / float(count));
    const Rect full = n.box;
    n.box.max.x = n.box.min.x + colW + frameX;
    m_multicolBusy = id;
    float h = 0;
    const Strut strut = LayoutFlow(id, topAbsorbed, h, measure, sizeSelf, newContext);
    m_multicolBusy = kNoNode;
    m_nodes[id].box.min.x = full.min.x, m_nodes[id].box.max.x = full.max.x;
    contentHeight = h;
    if (count == 1) { return strut; }
    // units in order: block children (moved with their subtree) and line boxes (their text fragments)
    struct Unit { float top, bottom; NodeId block; };
    std::vector<Unit> units;
    std::vector<std::pair<NodeId, std::size_t>> frags; // (#text node, fragment index) by line top
    std::vector<float> fragTop;
    const float top = m_nodes[id].box.min.y + st.border.top + st.padding.top;
    std::vector<NodeId> stack(m_nodes[id].children.rbegin(), m_nodes[id].children.rend());
    while (!stack.empty()) {
        const NodeId k = stack.back();
        stack.pop_back();
        const Node& kn = m_nodes[k];
        if (kn.style.display == Display::None || kn.style.position == Position::Absolute) { continue; }
        if (kn.tag == "#text") {
            for (std::size_t f = 0; f < kn.fragments.size(); ++f) {
                const Rect r = kn.fragments[f].rect;
                frags.push_back({k, f}), fragTop.push_back(r.min.y);
                units.push_back({r.min.y, r.max.y + std::max(0.0f, (LineHeight(kn.style) - kn.style.fontSize) * 0.5f), kNoNode}); // (to the line box's bottom)
            }
            continue;
        }
        if (!kn.style.inlineLevel || kn.style.display == Display::InlineBlock) { units.push_back({kn.box.min.y, kn.box.max.y, k}); continue; } // (blocks, atomic inlines)
        for (auto it = kn.children.rbegin(); it != kn.children.rend(); ++it) { stack.push_back(*it); }
    }
    std::stable_sort(units.begin(), units.end(), [](const Unit& a, const Unit& b) { return a.top < b.top; });
    if (units.empty()) { return strut; }
    auto deal = [&](float limit, std::vector<int>* colOf, std::vector<float>* colTops) { // greedy: a new column when the unit would pass the limit
        int col = 0;
        float colTop = top, tallest = 0;
        bool empty = true; // (a column takes at least one unit)
        if (colTops) { colTops->assign(1, top); }
        for (std::size_t u = 0; u < units.size(); ++u) {
            if (!empty && units[u].bottom - colTop > limit + 0.5f && units[u].top > colTop + 0.5f && col < count - 1) {
                ++col, colTop = units[u].top - (units[0].top - top); // (the same leading above the first line of every column)
                if (colTops) { colTops->push_back(colTop); }
            }
            empty = false;
            tallest = std::max(tallest, units[u].bottom - colTop);
            if (colOf) { colOf->push_back(col); }
        }
        return tallest;
    };
    float lo = h / float(count), hi = h;
    for (int it = 0; it < 16; ++it) { const float mid = (lo + hi) * 0.5f; if (deal(mid, nullptr, nullptr) <= mid + 0.5f) { hi = mid; } else { lo = mid; } }
    std::vector<int> colOf;
    std::vector<float> colTops;
    const float tallest = deal(hi, &colOf, &colTops);
    for (std::size_t u = 0; u < units.size(); ++u) {
        const int col = colOf[u];
        if (col == 0) { continue; }
        const Vec2 d{float(col) * (colW + gap), top - colTops[std::size_t(col)]};
        if (units[u].block != kNoNode) { Translate(units[u].block, d); continue; }
        for (std::size_t f = 0; f < frags.size(); ++f) { // (the fragments of this line)
            if (std::fabs(fragTop[f] - units[u].top) < 0.01f) {
                Rect& r = m_nodes[frags[f].first].fragments[frags[f].second].rect;
                if (std::fabs(r.min.y - units[u].top) < 0.01f) { r.min += d, r.max += d; }
            }
        }
    }
    contentHeight = tallest;
    if (sizeSelf && id != 0 && HeightAuto(id)) { m_nodes[id].box.max.y = m_nodes[id].box.min.y + tallest + st.padding.Vertical() + st.border.Vertical(); }
    return strut;
}

Document::Strut Document::LayoutFlow(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf, bool newContext) {
    if (m_multicolBusy != id && m_standards && (m_nodes[id].style.columnCount > 1 || m_nodes[id].style.columnWidth > 0)) { return LayoutColumns(id, topAbsorbed, contentHeight, measure, sizeSelf, newContext); }
    Node& n0 = m_nodes[id];
    n0.lines.clear(), n0.fragments.clear(), n0.flowBaseline = -1;
    const Style& st = n0.style;
    // A new block formatting context (the root, flow-root, inline-block, overflow other than visible, a float, a flex /
    // grid item, anything measured on its own) keeps its floats inside and grows to contain them.
    const bool bfcRoot = newContext || !sizeSelf || id == 0 || st.display == Display::FlowRoot || st.display == Display::InlineBlock ||
                         st.overflow != Overflow::Visible || st.floatSide != 0;
    std::vector<FloatBox> ownFloats;
    std::vector<FloatBox>* const outerFloats = m_floats;
    if (bfcRoot || !m_floats) { m_floats = &ownFloats; }
    const float x = n0.box.min.x + st.border.left + st.padding.left, top = n0.box.min.y + st.border.top + st.padding.top;
    const float width = std::max(0.0f, n0.box.max.x - n0.box.min.x - st.border.Horizontal() - st.padding.Horizontal());
    const CssEnv penv{st.fontSize, m_rootFontSize, m_viewport};
    float y = top;
    Strut strut;
    bool first = true;
    std::vector<NodeId> run;
    auto flushRun = [&] {
        bool content = false;
        for (NodeId c : run) { content = content || !BlankText(m_nodes[c]); }
        if (content) {
            y += strut.Value(), strut = {};
            float used = width;
            if (st.textBalance && width > 0) { // text-wrap: balance - the narrowest width that keeps the line count
                const float h0 = LayoutInline(id, run, x, y, width, measure);
                if (h0 > LineHeight(st) * 1.5f) {
                    float lo = width * 0.3f, hi = width;
                    for (int it = 0; it < 10; ++it) {
                        const float mid = (lo + hi) * 0.5f;
                        if (LayoutInline(id, run, x, y, mid, measure) <= h0 + 0.5f) { hi = mid; } else { lo = mid; }
                    }
                    used = std::ceil(hi);
                }
            }
            y += LayoutInline(id, run, x, y, used, measure);
            first = false;
        } else {
            for (NodeId c : run) { m_nodes[c].fragments.clear(), m_nodes[c].box = Rect::FromPosSize({x, y}, {0, 0}); }
        }
        run.clear();
    };
    const std::vector<NodeId> children = m_nodes[id].children; // (copied: m_nodes is stable, but children reads stay simple)
    for (NodeId c : children) {
        if (!InFlow(c)) { // (an absolute box with auto offsets goes where it would have been: its static position)
            if (m_nodes[c].style.position == Position::Absolute) { m_nodes[c].staticPos = {x, y + (run.empty() ? strut.Value() : 0.0f)}; }
            continue;
        }
        if (!BlockLevel(c)) { run.push_back(c); continue; }
        const bool inRun = m_nodes[c].style.floatSide != 0 && std::any_of(run.begin(), run.end(), [&](NodeId k) { return !BlankText(m_nodes[k]); });
        if (!inRun) { flushRun(); } // (a float among the text: placed at the line it is on - the text around it keeps flowing)
        const Style cs = m_nodes[c].style;
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        if (cs.floatSide != 0) { // a float: shrink-to-fit, at the current line, as far left / right as the other floats allow
            float w = cs.width.IsAuto() ? ContentSize(c, std::max(0.0f, width - cs.margin.Horizontal()), measure).x : cs.width.Resolve(width, width, env);
            w = std::max(0.0f, Clamp(w, cs.minWidth, cs.maxWidth, width, env));
            float h = 0;
            if (FlowContainer(c)) {
                m_nodes[c].box = Rect::FromPosSize({x, y}, {w, 0});
                float ch = 0;
                (void)LayoutFlow(c, false, ch, measure, true, true);
                h = m_nodes[c].box.max.y - m_nodes[c].box.min.y;
            } else {
                h = HeightAuto(c) ? ContentSize(c, w, measure).y : cs.height.Resolve(HeightBase(c), 0, env);
                h = std::max(0.0f, Clamp(h, cs.minHeight, cs.maxHeight, 0, env));
            }
            const float mw = w + cs.margin.Horizontal(), mh = h + cs.margin.Vertical();
            float fy = y + strut.Value();
            for (const FloatBox& f : *m_floats) { fy = std::max(fy, f.rect.min.y); } // (not above an earlier float)
            if (cs.clearSide) { for (const FloatBox& f : *m_floats) { if ((f.left && (cs.clearSide & 1)) || (!f.left && (cs.clearSide & 2))) { fy = std::max(fy, f.rect.max.y); } } }
            float fx = x;
            for (int guard = 0; guard < 64; ++guard) {
                const auto [l, r] = FloatBand(fy, fy + mh, x, x + width);
                fx = cs.floatSide == 1 ? l : r - mw;
                if (r - l + 0.01f >= mw || (l <= x && r >= x + width)) { break; }
                float below = 1e30f;
                for (const FloatBox& f : *m_floats) { if (f.rect.max.y > fy + 0.01f && f.rect.min.y < fy + mh) { below = std::min(below, f.rect.max.y); } }
                if (below >= 1e29f) { break; }
                fy = below;
            }
            const Rect border = Rect::FromPosSize({fx + cs.margin.left, fy + cs.margin.top}, {w, h});
            m_nodes[c].box = border;
            if (FlowContainer(c)) { float ch = 0; (void)LayoutFlow(c, false, ch, measure, false, true); } else { LayoutNode(c, measure); }
            m_floats->push_back({Rect::FromPosSize({fx, fy}, {mw, mh}), cs.floatSide == 1});
            continue;
        }
        Strut topStrut = TopStrut(c);
        if (first && topAbsorbed) { topStrut = {}; } // (merged into this box's own top margin by our parent)
        strut.pos = std::max(strut.pos, topStrut.pos), strut.neg = std::min(strut.neg, topStrut.neg);
        // width: auto fills the containing block minus the margins; lengths resolve against it
        float w = cs.width.IsAuto() ? width - cs.margin.Horizontal() : cs.width.Resolve(width, width, env);
        if ((cs.display == Display::Table || Orthogonal(c)) && cs.width.IsAuto()) { w = ContentSize(c, std::max(0.0f, width - cs.margin.Horizontal()), measure).x; } // (tables: shrink-to-fit)
        w = std::max(0.0f, Clamp(w, cs.minWidth, cs.maxWidth, width, env));
        float left = st.rtl && !cs.width.IsAuto() ? x + width - cs.margin.right - w : x + cs.margin.left;
        if (!cs.width.IsAuto() && (cs.marginAuto & 10)) { // margin: auto centres (both) or pushes (one side)
            const float free = width - w - ((cs.marginAuto & 8) ? 0.0f : cs.margin.left) - ((cs.marginAuto & 2) ? 0.0f : cs.margin.right);
            if ((cs.marginAuto & 10) == 10) { left = x + std::max(0.0f, free) * 0.5f; }
            else if (cs.marginAuto & 8) { left = x + width - cs.margin.right - w; }
        }
        const bool empty = FlowContainer(c) && cs.height.IsAuto() && cs.minHeight.IsAuto() && cs.border.Vertical() == 0 && cs.padding.Vertical() == 0 &&
                           std::none_of(m_nodes[c].children.begin(), m_nodes[c].children.end(), [&](NodeId k) { return InFlow(k) && !BlankText(m_nodes[k]); });
        if (empty) { // its margins collapse through it (CSS 2 8.3.1)
            strut.Add(cs.margin.bottom);
            m_nodes[c].box = Rect::FromPosSize({left, y + strut.Value()}, {w, 0});
            float ch = 0;
            (void)LayoutFlow(c, false, ch, measure);
            m_nodes[c].box = Rect::FromPosSize({left, y + strut.Value()}, {w, 0});
            continue;
        }
        float borderTop = y + strut.Value();
        if (cs.clearSide) { // clear: below the floats on that side
            for (const FloatBox& f : *m_floats) { if ((f.left && (cs.clearSide & 1)) || (!f.left && (cs.clearSide & 2))) { borderTop = std::max(borderTop, f.rect.max.y + cs.margin.top * 0.0f); } }
        }
        m_nodes[c].box = Rect::FromPosSize({left, borderTop}, {w, 0});
        if (FlowContainer(c)) {
            float ch = 0;
            const Strut inner = LayoutFlow(c, CollapsesTop(c), ch, measure); // (sets c's height)
            strut = {};
            if (CollapsesBottom(c)) { strut = inner; }
            strut.Add(cs.margin.bottom);
        } else { // flex / grid / replaced: the height from its own algorithm
            float h = HeightAuto(c) ? ContentSize(c, w, measure).y : cs.height.Resolve(HeightBase(c), 0, env);
            h = std::max(0.0f, Clamp(h, cs.minHeight, cs.maxHeight, std::max(0.0f, HeightBase(c)), env));
            m_nodes[c].box = Rect::FromPosSize({left, borderTop}, {w, h});
            LayoutNode(c, measure);
            strut = {};
            strut.Add(cs.margin.bottom);
        }
        if (m_nodes[c].flowBaseline >= 0) { m_nodes[id].flowBaseline = m_nodes[c].box.min.y + m_nodes[c].flowBaseline - m_nodes[id].box.min.y; }
        y = m_nodes[c].box.max.y;
        first = false;
    }
    flushRun();
    Strut trailing;
    if (CollapsesBottom(id) && !bfcRoot) { trailing = strut; } else { y += strut.Value(); }
    contentHeight = y - top;
    if (st.lineClamp > 0) { // line-clamp: the lines after the n-th go, the n-th ends in an ellipsis
        std::vector<NodeId> texts;
        std::vector<NodeId> stack(m_nodes[id].children.rbegin(), m_nodes[id].children.rend());
        while (!stack.empty()) {
            const NodeId k = stack.back();
            stack.pop_back();
            if (m_nodes[k].tag == "#text") { texts.push_back(k); continue; }
            for (auto it = m_nodes[k].children.rbegin(); it != m_nodes[k].children.rend(); ++it) { stack.push_back(*it); }
        }
        std::vector<float> tops;
        for (NodeId k : texts) { for (const Node::Fragment& f : m_nodes[k].fragments) { tops.push_back(std::round(f.rect.min.y * 2) * 0.5f); } }
        std::sort(tops.begin(), tops.end());
        tops.erase(std::unique(tops.begin(), tops.end(), [](float a, float b) { return std::fabs(a - b) < 1.0f; }), tops.end());
        if (tops.size() > st.lineClamp) {
            const float cut = tops[st.lineClamp] - 0.5f, lastTop = tops[st.lineClamp - 1];
            Node::Fragment* lastFrag = nullptr;
            NodeId lastNode = kNoNode;
            for (NodeId k : texts) {
                auto& fr = m_nodes[k].fragments;
                fr.erase(std::remove_if(fr.begin(), fr.end(), [&](const Node::Fragment& f) { return f.rect.min.y >= cut; }), fr.end());
                for (Node::Fragment& f : fr) { if (std::fabs(f.rect.min.y - lastTop) < 1.0f && (!lastFrag || f.rect.max.x >= lastFrag->rect.max.x)) { lastFrag = &f, lastNode = k; } }
            }
            if (lastFrag) {
                const Style& ts = m_nodes[lastNode].style;
                const float limit = x + width;
                std::string t = lastFrag->text;
                while (!t.empty() && lastFrag->rect.min.x + TextWidth(ts, t + "\xE2\x80\xA6", measure) > limit + 0.01f) {
                    std::size_t lastCp = 0;
                    for (std::size_t c = 0; c < t.size(); c = NextCodepoint(t, c)) { lastCp = c; }
                    t.erase(lastCp);
                }
                while (!t.empty() && t.back() == ' ') { t.pop_back(); }
                lastFrag->text = t + "\xE2\x80\xA6";
                lastFrag->rect.max.x = lastFrag->rect.min.x + TextWidth(ts, lastFrag->text, measure);
            }
            contentHeight = std::max(0.0f, tops[st.lineClamp] - tops[0]); // (the first n line boxes: line tops differ by the leading only)
        }
    }
    if (bfcRoot) { for (const FloatBox& f : ownFloats) { contentHeight = std::max(contentHeight, f.rect.max.y - top); } } // (contains its floats)
    m_floats = outerFloats;
    Node& n = m_nodes[id];
    if (sizeSelf && id != 0) { // (a size given by a flex / grid parent, or the viewport for the root, stays)
        float h = HeightAuto(id) ? contentHeight + st.padding.Vertical() + st.border.Vertical() : st.height.Resolve(HeightBase(id), 0, penv);
        h = std::max(0.0f, Clamp(h, st.minHeight, st.maxHeight, std::max(0.0f, HeightBase(id)), penv));
        n.box.max.y = n.box.min.y + h;
    }
    LayoutAbsolute(id, measure);
    if (st.overflow == Overflow::Scroll) {
        const float bottom = top + contentHeight;
        const float innerBottom = n.box.max.y - st.border.bottom - st.padding.bottom;
        n.scrollMax = std::max(0.0f, bottom - innerBottom);
        n.scrollY = std::clamp(n.scrollY, 0.0f, n.scrollMax);
        if (n.scrollY > 0) { for (NodeId c : children) { Translate(c, {0, -n.scrollY}); } }
    }
    return trailing;
}

namespace {
struct InlineItem {
    enum class Kind : std::uint8_t { Word, Space, Atomic, Open, Close, Break } kind;
    NodeId node;
    std::string text;
    float width = 0;
    bool wrap = true; ///< a line may break before this item (white-space allows it)
};
} // namespace

/// One run of inline-level children in line boxes: returns the height of the lines.
float Document::LayoutInline(NodeId container, const std::vector<NodeId>& run, float x, float y, float width, const TextMeasure& measure) {
    const Style& cst = m_nodes[container].style;
    std::vector<InlineItem> items;
    bool lastSpace = true; // (collapsible spaces at the start of the run go)
    std::vector<NodeId> inlines; // inline elements of the run (their fragments)
    std::function<void(NodeId)> walk = [&](NodeId k) {
        Node& node = m_nodes[k];
        node.fragments.clear(), node.lines.clear();
        if (!InFlow(k)) { return; }
        const Style& s = node.style;
        if (node.tag == "#text") {
            const bool collapse = s.whiteSpace == WhiteSpace::Normal || s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::PreLine;
            const bool newlines = s.whiteSpace != WhiteSpace::Normal && s.whiteSpace != WhiteSpace::NoWrap;
            const bool wrap = s.whiteSpace != WhiteSpace::NoWrap && s.whiteSpace != WhiteSpace::Pre;
            const std::string text = s.textTransform == TextTransform::None ? node.text : Transformed(node.text, s.textTransform);
            std::size_t i = 0;
            while (i < text.size()) {
                const char c = text[i];
                if (c == '\n' && newlines) { items.push_back({InlineItem::Kind::Break, k, {}, 0, true}), lastSpace = collapse, ++i; continue; }
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    std::size_t j = i;
                    while (j < text.size() && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || (text[j] == '\n' && !newlines))) { ++j; }
                    if (collapse) {
                        if (!lastSpace) { items.push_back({InlineItem::Kind::Space, k, " ", TextWidth(s, " ", measure), wrap}); }
                    } else {
                        std::string spaces;
                        for (std::size_t q = i; q < j; ++q) { if (text[q] == '\t') { spaces.append(s.tabSize, ' '); } else { spaces += ' '; } }
                        items.push_back({InlineItem::Kind::Space, k, spaces, TextWidth(s, spaces, measure), wrap});
                    }
                    lastSpace = true, i = j;
                    continue;
                }
                std::size_t j = i;
                while (j < text.size() && text[j] != ' ' && text[j] != '\t' && text[j] != '\n' && text[j] != '\r') { ++j; }
                const std::string_view word = std::string_view(text).substr(i, j - i);
                for (std::string_view piece : wrap ? BreakPieces(word) : std::vector<std::string_view>{word}) { // (break opportunities inside it)
                    items.push_back({InlineItem::Kind::Word, k, std::string(piece), TextWidth(s, piece, measure), wrap});
                }
                lastSpace = false, i = j;
            }
            return;
        }
        if (node.tag == "br") { items.push_back({InlineItem::Kind::Break, k, {}, 0, true}), lastSpace = true; return; }
        if (s.display == Display::Inline) { // an inline box: its left side, its contents, its right side
            inlines.push_back(k);
            items.push_back({InlineItem::Kind::Open, k, {}, s.margin.left + s.border.left + s.padding.left, true});
            for (NodeId c : node.children) { walk(c); }
            items.push_back({InlineItem::Kind::Close, k, {}, s.margin.right + s.border.right + s.padding.right, false});
            return;
        }
        // atomic inline (inline-block, inline-flex / grid, replaced): sized like a shrink-to-fit block
        const CssEnv env{s.fontSize, m_rootFontSize, m_viewport};
        const float avail = std::max(0.0f, width - s.margin.Horizontal());
        float w = s.width.IsAuto() ? ContentSize(k, avail, measure).x : s.width.Resolve(width, width, env);
        w = std::max(0.0f, Clamp(w, s.minWidth, s.maxWidth, width, env));
        node.box = Rect::FromPosSize({0, 0}, {w, 0});
        items.push_back({InlineItem::Kind::Atomic, k, {}, w + s.margin.Horizontal(), cst.whiteSpace != WhiteSpace::NoWrap && cst.whiteSpace != WhiteSpace::Pre});
        lastSpace = false;
    };
    for (NodeId k : run) { walk(k); }
    // atomic heights (their width is known now)
    for (const InlineItem& it : items) {
        if (it.kind != InlineItem::Kind::Atomic) { continue; }
        Node& node = m_nodes[it.node];
        const Style& s = node.style;
        const CssEnv env{s.fontSize, m_rootFontSize, m_viewport};
        const float w = node.box.max.x - node.box.min.x;
        float h = 0;
        if (!s.height.IsAuto()) { h = s.height.Resolve(0, 0, env); }
        else if (FlowContainer(it.node)) { node.box = Rect::FromPosSize({0, 0}, {w, 0}); float ch = 0; (void)LayoutFlow(it.node, false, ch, measure); h = node.box.max.y - node.box.min.y; }
        else { h = ContentSize(it.node, w, measure).y; }
        h = std::max(0.0f, Clamp(h, s.minHeight, s.maxHeight, 0, env));
        node.box = Rect::FromPosSize({0, 0}, {w, h});
    }
    // lines: greedy, breaking before a word / atomic that would overflow (where white-space allows)
    auto breakLine = [&](std::size_t begin, float avail) {
        float used = 0;
        bool hasContent = false;
        for (std::size_t i = begin; i < items.size(); ++i) {
            const InlineItem& it = items[i];
            if (it.kind == InlineItem::Kind::Break) { return i + 1; }
            const bool solid = it.kind == InlineItem::Kind::Word || it.kind == InlineItem::Kind::Atomic;
            if (it.kind == InlineItem::Kind::Word && it.wrap && used + it.width > avail + 0.01f && m_nodes[it.node].style.breakWords && it.text.size() > 1) {
                // overflow-wrap: anywhere / break-word: a word wider than the space left splits where it stops fitting
                const Style& ws = m_nodes[it.node].style;
                std::size_t cut = 0, c = 0;
                while (c < it.text.size()) {
                    const std::size_t nextC = NextCodepoint(it.text, c);
                    if (used + TextWidth(ws, std::string_view(it.text).substr(0, nextC), measure) > avail + 0.01f) { break; }
                    cut = nextC, c = nextC;
                }
                if (cut == 0 && !hasContent) { cut = NextCodepoint(it.text, 0); } // (at least one character per line)
                if (cut > 0 && cut < it.text.size()) {
                    InlineItem rest = it;
                    rest.text = it.text.substr(cut), rest.width = TextWidth(ws, rest.text, measure);
                    items[i].text = it.text.substr(0, cut), items[i].width = TextWidth(ws, items[i].text, measure);
                    items.insert(items.begin() + std::ptrdiff_t(i) + 1, rest);
                    return i + 1;
                }
            }
            if (solid && hasContent && it.wrap && used + it.width > avail + 0.01f) {
                std::size_t cut = i; // (open boxes just before the word move with it)
                while (cut > begin && items[cut - 1].kind == InlineItem::Kind::Open) { --cut; }
                return cut;
            }
            used += it.width;
            hasContent = hasContent || solid;
        }
        return items.size();
    };
    // place each line: widths without the spaces at its ends, the baseline from the tallest parts, then the fragments
    auto shiftOf = [&](NodeId k) { // baseline shift from vertical-align on the inline ancestors up to the container (down = +)
        float shift = 0;
        for (NodeId a = m_nodes[k].parent; a != kNoNode && a != container; a = m_nodes[a].parent) {
            const Style& as = m_nodes[a].style;
            const float pfs = m_nodes[a].parent != kNoNode ? m_nodes[m_nodes[a].parent].style.fontSize : as.fontSize;
            if (as.verticalAlign == VerticalAlign::Sub) { shift += pfs * 0.2f; }
            else if (as.verticalAlign == VerticalAlign::Super) { shift -= pfs * 0.35f; }
            else if (as.verticalAlign == VerticalAlign::Length) { shift -= as.verticalAlignPx; }
        }
        return shift;
    };
    std::vector<std::pair<NodeId, float>> openAt; // inline boxes open at the pen: where their piece on this line starts
    float lineTop = y;
    const float strutHeight = LineHeight(cst);
    for (std::size_t next = 0; next < items.size() || lineTop == y;) {
        // the space beside the floats at this line (moved below them when even the first word does not fit)
        float lineX = x, lineW = width;
        if (m_floats && !m_floats->empty()) {
            float need = 0;
            for (std::size_t i = next; i < items.size(); ++i) {
                if (items[i].kind == InlineItem::Kind::Word || items[i].kind == InlineItem::Kind::Atomic) { need = items[i].width; break; }
            }
            for (int guard = 0; guard < 64; ++guard) {
                const auto [l, r] = FloatBand(lineTop, lineTop + strutHeight, x, x + width);
                lineX = l, lineW = std::max(0.0f, r - l);
                if (lineW + 0.01f >= need || (l <= x && r >= x + width)) { break; }
                float below = 1e30f;
                for (const FloatBox& f : *m_floats) { if (f.rect.max.y > lineTop + 0.01f && f.rect.min.y < lineTop + strutHeight) { below = std::min(below, f.rect.max.y); } }
                if (below >= 1e29f) { break; }
                lineTop = below;
            }
        }
        const std::size_t lb = next, le = breakLine(next, lineW);
        next = le;
        auto collapsibleSpace = [&](std::size_t i) { return items[i].kind == InlineItem::Kind::Space && m_nodes[items[i].node].style.whiteSpace != WhiteSpace::Pre &&
                                                         m_nodes[items[i].node].style.whiteSpace != WhiteSpace::PreWrap; };
        std::vector<bool> skip(items.size(), false);
        for (std::size_t i = lb; i < le && (collapsibleSpace(i) || items[i].kind == InlineItem::Kind::Open); ++i) { if (collapsibleSpace(i)) { skip[i] = true; } }
        for (std::size_t i = le; i > lb; --i) {
            const std::size_t q = i - 1;
            if (items[q].kind == InlineItem::Kind::Close || items[q].kind == InlineItem::Kind::Break) { continue; }
            if (collapsibleSpace(q)) { skip[q] = true; continue; }
            break;
        }
        float lineWidth = 0;
        for (std::size_t i = lb; i < le; ++i) { if (!skip[i]) { lineWidth += items[i].width; } }
        // vertical metrics: the container's strut, then every part (text: em box + half-leading; atomic: margin box)
        const float sfs = cst.fontSize, slh = LineHeight(cst);
        float above = sfs * kAscent + (slh - sfs) * 0.5f, below = sfs * kDescent + (slh - sfs) * 0.5f;
        for (std::size_t i = lb; i < le; ++i) {
            const InlineItem& it = items[i];
            if (skip[i] || it.kind == InlineItem::Kind::Break || it.kind == InlineItem::Kind::Close) { continue; }
            const Node& node = m_nodes[it.node];
            const float shift = shiftOf(it.node);
            if (it.kind == InlineItem::Kind::Atomic) {
                const Style& s = node.style;
                const float h = node.box.max.y - node.box.min.y + s.margin.Vertical();
                if (s.verticalAlign == VerticalAlign::Top || s.verticalAlign == VerticalAlign::Bottom) { below = std::max(below, h - above); continue; }
                // baseline: an inline-block's last line box (overflow visible), else the bottom margin edge
                const bool lineBaseline = node.flowBaseline >= 0 && s.overflow == Overflow::Visible && s.verticalAlign == VerticalAlign::Baseline;
                const float up = s.verticalAlign == VerticalAlign::Middle ? h * 0.5f + cst.fontSize * 0.25f : lineBaseline ? s.margin.top + node.flowBaseline : h;
                above = std::max(above, up - shift), below = std::max(below, h - up + shift);
            } else {
                const Style& s = node.style;
                const float lh = LineHeight(s), fs = s.fontSize;
                above = std::max(above, fs * kAscent + (lh - fs) * 0.5f - shift), below = std::max(below, fs * kDescent + (lh - fs) * 0.5f + shift);
            }
        }
        const float baseline = lineTop + above, lineHeight = above + below;
        m_nodes[container].flowBaseline = baseline - m_nodes[container].box.min.y; // (the last line's wins)
        // text-align: justify - every line but the last (and those ended by <br>) stretches at its spaces
        float perSpace = 0;
        const bool lastLine = le >= items.size() || (le > lb && items[le - 1].kind == InlineItem::Kind::Break);
        if ((lastLine ? cst.textAlignLast == 4 : cst.textJustify) && !(le > lb && items[le - 1].kind == InlineItem::Kind::Break && cst.textAlignLast != 4)) {
            int spaces = 0;
            for (std::size_t i = lb; i < le; ++i) { spaces += !skip[i] && items[i].kind == InlineItem::Kind::Space; }
            if (spaces > 0 && lineW > lineWidth) { perSpace = (lineW - lineWidth) / float(spaces), lineWidth = lineW; }
        }
        TextAlign align = cst.textAlign;
        if (lastLine && cst.textAlignLast >= 1 && cst.textAlignLast <= 3) { align = cst.textAlignLast == 1 ? TextAlign::Start : cst.textAlignLast == 2 ? TextAlign::Center : TextAlign::End; }
        if (cst.rtl) { align = align == TextAlign::Start ? TextAlign::End : align == TextAlign::End ? TextAlign::Start : align; }
        float pen = lineX + (align == TextAlign::Center ? (lineW - lineWidth) * 0.5f : align == TextAlign::End ? lineW - lineWidth : 0.0f);
        for (auto& o : openAt) { o.second = pen; } // (boxes continued from the line above start at this line's edge)
        for (std::size_t i = lb; i < le; ++i) {
            const InlineItem& it = items[i];
            if (it.kind == InlineItem::Kind::Open) {
                const Style& s = m_nodes[it.node].style;
                openAt.push_back({it.node, pen + s.margin.left});
                pen += it.width;
                continue;
            }
            if (it.kind == InlineItem::Kind::Close) {
                const Style& s = m_nodes[it.node].style;
                pen += it.width - s.margin.right;
                for (std::size_t q = openAt.size(); q > 0; --q) {
                    if (openAt[q - 1].first != it.node) { continue; }
                    const float fs = s.fontSize, sh = shiftOf(it.node) + 0.0f;
                    const Rect r{{openAt[q - 1].second, baseline + sh - fs * kAscent - s.padding.top - s.border.top}, {pen, baseline + sh + fs * kDescent + s.padding.bottom + s.border.bottom}};
                    m_nodes[it.node].fragments.push_back({{}, r});
                    openAt.erase(openAt.begin() + std::ptrdiff_t(q - 1));
                    break;
                }
                pen += s.margin.right;
                continue;
            }
            if (skip[i] || it.kind == InlineItem::Kind::Break) { continue; }
            Node& node = m_nodes[it.node];
            const float shift = shiftOf(it.node);
            if (it.kind == InlineItem::Kind::Atomic) {
                const Style& s = node.style;
                const float w = node.box.max.x - node.box.min.x, h = node.box.max.y - node.box.min.y;
                const bool lineBaseline = node.flowBaseline >= 0 && s.overflow == Overflow::Visible && s.verticalAlign == VerticalAlign::Baseline;
                float boxTop = lineBaseline ? baseline + shift - node.flowBaseline : baseline + shift - h - s.margin.bottom; // (baseline: its last line, or the bottom margin edge)
                if (s.verticalAlign == VerticalAlign::Top) { boxTop = lineTop + s.margin.top; }
                else if (s.verticalAlign == VerticalAlign::Bottom) { boxTop = lineTop + lineHeight - s.margin.bottom - h; }
                else if (s.verticalAlign == VerticalAlign::Middle) { boxTop = baseline - cst.fontSize * 0.25f - (h + s.margin.Vertical()) * 0.5f + s.margin.top; }
                node.box = Rect::FromPosSize({pen + s.margin.left, boxTop}, {w, h});
                if (FlowContainer(it.node)) { float ch = 0; (void)LayoutFlow(it.node, false, ch, measure); } else { LayoutNode(it.node, measure); }
                pen += it.width;
                continue;
            }
            // text: join with the previous fragment of the same node on this line
            const Style& s = node.style;
            const float top = baseline + shift - s.fontSize * kAscent;
            if (perSpace > 0 && it.kind == InlineItem::Kind::Space) { pen += it.width + perSpace; continue; } // (justified: words drawn apart)
            if (!node.fragments.empty() && std::fabs(node.fragments.back().rect.min.y - top) < 0.01f && std::fabs(node.fragments.back().rect.max.x - pen) < 0.01f) {
                node.fragments.back().text += it.text, node.fragments.back().rect.max.x += it.width;
            } else {
                node.fragments.push_back({it.text, Rect::FromPosSize({pen, top}, {it.width, s.fontSize})});
            }
            pen += it.width;
        }
        for (const auto& [k, startX] : openAt) { // boxes continuing on the next line: this line's piece
            const Style& s = m_nodes[k].style;
            const float sh = shiftOf(k);
            m_nodes[k].fragments.push_back({{}, Rect{{startX, baseline + sh - s.fontSize * kAscent - s.padding.top - s.border.top}, {pen, baseline + sh + s.fontSize * kDescent + s.padding.bottom + s.border.bottom}}});
        }
        lineTop += lineHeight;
        if (le >= items.size()) { break; }
    }
    // text nodes and inline elements: their box = the union of their fragments (hit tests, scrolling)
    std::function<void(NodeId)> unite = [&](NodeId k) {
        Node& node = m_nodes[k];
        if (node.tag == "#text" || (node.style.display == Display::Inline && node.style.inlineLevel)) {
            Rect u{{1e9f, 1e9f}, {-1e9f, -1e9f}};
            for (const auto& f : node.fragments) { u.min.x = std::min(u.min.x, f.rect.min.x), u.min.y = std::min(u.min.y, f.rect.min.y), u.max.x = std::max(u.max.x, f.rect.max.x), u.max.y = std::max(u.max.y, f.rect.max.y); }
            for (NodeId c : node.children) {
                unite(c);
                const Rect& cb = m_nodes[c].box;
                if (cb.max.x > cb.min.x) { u.min.x = std::min(u.min.x, cb.min.x), u.min.y = std::min(u.min.y, cb.min.y), u.max.x = std::max(u.max.x, cb.max.x), u.max.y = std::max(u.max.y, cb.max.y); }
            }
            node.box = u.max.x >= u.min.x ? u : Rect::FromPosSize({x, y}, {0, 0});
        }
    };
    for (NodeId k : run) { unite(k); }
    return lineTop - y;
}

void Document::LayoutAbsolute(NodeId id, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    std::vector<NodeId> absolute;
    if (!m_standards) { // (no doctype: the parent is the containing block, as before)
        for (NodeId c : n.children) {
            const Style& cs = m_nodes[c].style;
            if (cs.display != Display::None && cs.position == Position::Absolute) { absolute.push_back(c); }
        }
    } else if (id == 0 || st.position != Position::Static) { // standards mode: the nearest positioned ancestor (or the root) places them
        std::vector<NodeId> stack(n.children.rbegin(), n.children.rend());
        while (!stack.empty()) {
            const NodeId c = stack.back();
            stack.pop_back();
            const Style& cs = m_nodes[c].style;
            if (cs.display == Display::None) { continue; }
            if (cs.position == Position::Absolute) { absolute.push_back(c); continue; }
            if (cs.position == Position::Relative) { continue; } // (its own containing block)
            for (auto it = m_nodes[c].children.rbegin(); it != m_nodes[c].children.rend(); ++it) { stack.push_back(*it); }
        }
    }
    // Absolutely positioned children: relative to this node's padding box; left+right (or top+bottom) stretch,
    // otherwise width/height or the content size.
    const Rect pad{{n.box.min.x + st.border.left, n.box.min.y + st.border.top}, {n.box.max.x - st.border.right, n.box.max.y - st.border.bottom}};
    const Vec2 padSize{std::max(0.0f, pad.max.x - pad.min.x), std::max(0.0f, pad.max.y - pad.min.y)};
    for (NodeId a : absolute) {
        Node& c = m_nodes[a];
        const Style& cs = c.style;
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        const Vec2 content = ContentSize(a, cs.width.IsAuto() ? padSize.x : cs.width.Resolve(padSize.x, padSize.x, env), measure);
        auto axis = [](const Length& lo, const Length& hi, const Length& size, float avail, float contentSize, float marginLo, float marginHi,
                       const CssEnv& env, float staticStart, float& start, float& extent) {
            const bool hasLo = !lo.IsAuto(), hasHi = !hi.IsAuto();
            extent = !size.IsAuto() ? size.Resolve(avail, contentSize, env)
                     : hasLo && hasHi ? avail - lo.Resolve(avail, 0, env) - hi.Resolve(avail, 0, env) - marginLo - marginHi
                                      : contentSize;
            extent = std::max(extent, 0.0f);
            start = hasLo ? lo.Resolve(avail, 0, env) + marginLo : hasHi ? avail - hi.Resolve(avail, 0, env) - marginHi - extent
                    : (staticStart > -1e8f ? staticStart : 0.0f) + marginLo;
        };
        float x = 0, y = 0, w = 0, h = 0;
        const bool hasStatic = m_standards && c.staticPos.x > -1e8f;
        axis(cs.left, cs.right, cs.width, padSize.x, content.x, cs.margin.left, cs.margin.right, env, hasStatic ? c.staticPos.x - pad.min.x : -1e9f, x, w);
        axis(cs.top, cs.bottom, cs.height, padSize.y, content.y, cs.margin.top, cs.margin.bottom, env, hasStatic ? c.staticPos.y - pad.min.y : -1e9f, y, h);
        if (cs.aspectRatio > 0 && cs.height.IsAuto() && (cs.top.IsAuto() || cs.bottom.IsAuto())) { h = w / cs.aspectRatio; }
        w = Clamp(w, cs.minWidth, cs.maxWidth, padSize.x, env), h = Clamp(h, cs.minHeight, cs.maxHeight, padSize.y, env);
        c.box = Rect::FromPosSize({pad.min.x + x, pad.min.y + y}, {w, h});
        LayoutNode(a, measure);
    }
}

void Document::LayoutNode(NodeId id, const TextMeasure& measure) {
    if (Orthogonal(id)) { // lay out in the sideways box (same centre, axes swapped), keep the physical box
        Node& n = m_nodes[id];
        const Rect physical = n.box;
        const Vec2 ctr{(physical.min.x + physical.max.x) * 0.5f, (physical.min.y + physical.max.y) * 0.5f};
        const Vec2 half{(physical.max.y - physical.min.y) * 0.5f, (physical.max.x - physical.min.x) * 0.5f};
        const NodeId saved = m_orthoBusy;
        m_orthoBusy = id;
        SwapAxes(id);
        n.box = {{ctr.x - half.x, ctr.y - half.y}, {ctr.x + half.x, ctr.y + half.y}};
        LayoutNode(id, measure);
        m_orthoBusy = saved;
        SwapAxes(id);
        m_nodes[id].box = physical, m_nodes[id].vertical = true;
        return;
    }
    m_nodes[id].vertical = false;
    if (FlowContainer(id)) { float ch = 0; (void)LayoutFlow(id, false, ch, measure, false); return; } // (standards mode: normal flow)
    if (m_standards && m_nodes[id].style.display == Display::Table) { // (the box is given: columns fill its width)
        (void)LayoutTable(id, m_nodes[id].box.max.x - m_nodes[id].box.min.x, measure);
        LayoutAbsolute(id, measure);
        return;
    }
    Node& n = m_nodes[id];
    const Style& st = n.style;
    const Rect content{{n.box.min.x + st.border.left + st.padding.left, n.box.min.y + st.border.top + st.padding.top},
                       {n.box.max.x - st.border.right - st.padding.right, n.box.max.y - st.border.bottom - st.padding.bottom}};
    const Vec2 inner{std::max(0.0f, content.max.x - content.min.x), std::max(0.0f, content.max.y - content.min.y)};
    n.lines = n.text.empty() || TextInChild(n) ? std::vector<std::string>{} : WrapText(st, n.text, inner.x, measure);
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

    std::vector<NodeId> kids;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None || cs.position == Position::Absolute || BlankText(m_nodes[c])) { continue; } // (whitespace-only text: no flex item)
        kids.push_back(c);
    }
    LayoutAbsolute(id, measure);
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
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            if (!cs.flexBasis.IsAuto()) { base = cs.flexBasis.Resolve(mainSize, -1, env); }
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1, env); }
            if (base < 0 && cs.aspectRatio > 0) { // the cross side is known: the main side follows
                const Length& crossLen = row ? cs.height : cs.width;
                const float cross = !crossLen.IsAuto() ? crossLen.Resolve(crossSize, crossAvail, env) : row ? -1.0f : crossAvail;
                if (cross >= 0) { base = row ? cross * cs.aspectRatio : cross / cs.aspectRatio; }
            }
            if (base < 0) {
                const Vec2 c = ContentSize(kids[k], row ? -1.0f : (cs.width.IsAuto() ? crossAvail : cs.width.Resolve(inner.x, crossAvail, env)), measure);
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
                    const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
                    const float share = weight > 0 ? (growing ? cs.grow : cs.shrink * items[k].base) / weight : 0.0f;
                    const float target = items[k].base + ((growing ? space > 0 : space < 0) ? space * share : 0.0f);
                    float limited = Clamp(target, row ? cs.minWidth : cs.minHeight, row ? cs.maxWidth : cs.maxHeight, mainSize, env);
                    if (!growing && (row ? cs.minWidth : cs.minHeight).IsAuto() && cs.overflow == Overflow::Visible) {
                        // CSS automatic minimum size: a flex item does not shrink below its content (or its specified
                        // size, if smaller) - lists overflow (and scroll) instead of squashing their rows.
                        const Vec2 content = ContentSize(kids[k], row ? -1.0f : crossSize, measure);
                        const Length& specified = row ? cs.width : cs.height;
                        float autoMin = row ? content.x : content.y;
                        if (!specified.IsAuto()) { autoMin = std::min(autoMin, specified.Resolve(mainSize, autoMin, env)); }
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
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            const Length& crossLen = row ? cs.height : cs.width;
            Align align = cs.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : cs.alignSelf;
            if (cs.marginAuto & (row ? 5 : 10)) { align = Align::Center; } // (a cross-axis auto margin: no stretching)
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            if (!crossLen.IsAuto()) { it.cross = crossLen.Resolve(crossSize, avail, env); }
            else if (cs.aspectRatio > 0 && row) { it.cross = it.size / cs.aspectRatio; } // (a column item's width is known first)
            else if (align == Align::Stretch) { it.cross = avail; }
            else {
                const Vec2 c = ContentSize(kids[k], row ? it.size : avail, measure);
                it.cross = std::min(row ? c.y : c.x, row ? 1e9f : avail);
            }
            it.cross = Clamp(it.cross, row ? cs.minHeight : cs.minWidth, row ? cs.maxHeight : cs.maxWidth, crossSize, env);
        }
        // main-axis placement
        float total = mainGap * float(kids.size() - 1);
        for (const Item& it : items) { total += it.size + it.marginMain; }
        const float leftover = mainSize - total;
        float pos = 0, between = mainGap;
        const float count = float(kids.size());
        // auto margins on the main axis take the free space first (CSS Flexbox 8.1); then justify-content has none left
        const std::uint8_t startBit = row ? 8 : 1, endBit = row ? 2 : 4;
        int autos = 0;
        for (NodeId k : kids) { const std::uint8_t a = m_nodes[k].style.marginAuto; autos += (a & startBit) ? 1 : 0, autos += (a & endBit) ? 1 : 0; }
        const float perAuto = autos > 0 && leftover > 0 ? leftover / float(autos) : 0.0f;
        if (perAuto > 0) {} else switch (justify) {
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
            Align align = c.style.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : c.style.alignSelf;
            const std::uint8_t crossStart = row ? 1 : 8, crossEnd = row ? 4 : 2, ma = c.style.marginAuto;
            if ((ma & crossStart) && (ma & crossEnd)) { align = Align::Center; } else if (ma & crossStart) { align = Align::End; } else if (ma & crossEnd) { align = Align::Start; } // (auto margins win over align-self)
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            float crossPos = it.marginCross0;
            if (align == Align::Center) { crossPos += (avail - it.cross) * 0.5f; }
            else if (align == Align::End) { crossPos += avail - it.cross; }
            if (ma & startBit) { pos += perAuto; }
            const float mainPos = pos + it.marginMain0;
            if (row) { c.box = Rect::FromPosSize({origin.x + mainPos, origin.y + crossPos}, {it.size, it.cross}); }
            else { c.box = Rect::FromPosSize({origin.x + crossPos, origin.y + mainPos}, {it.cross, it.size}); }
            pos += it.size + it.marginMain + between + ((ma & endBit) ? perAuto : 0.0f);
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
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            float base = !cs.flexBasis.IsAuto() ? cs.flexBasis.Resolve(mainSize, -1, env) : -1;
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1, env); }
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
        auto baseOf = [&](NodeId k) { // (as the line breaking above, margins excluded)
            const Style& cs = m_nodes[k].style;
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            float b = !cs.flexBasis.IsAuto() ? cs.flexBasis.Resolve(mainSize, -1, env) : -1;
            if (b < 0 && !(row ? cs.width : cs.height).IsAuto()) { b = (row ? cs.width : cs.height).Resolve(mainSize, -1, env); }
            if (b < 0) { const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure); b = row ? c.x : c.y; }
            return b;
        };
        for (const auto& line : lines) {
            float lineCross = 0;
            float lineUsed = mainGap * float(line.size() - 1), lineGrow = 0;
            for (NodeId k : line) { lineUsed += baseOf(k) + (row ? m_nodes[k].style.margin.Horizontal() : m_nodes[k].style.margin.Vertical()), lineGrow += m_nodes[k].style.grow; }
            for (NodeId k : line) {
                const Style& cs = m_nodes[k].style;
                const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
                const Length& crossLen = row ? cs.height : cs.width;
                float size = !crossLen.IsAuto() ? crossLen.Resolve(crossTotal, 0, env) : -1;
                if (size < 0 && row && cs.aspectRatio > 0) { // aspect-ratio: the height follows the width it grows to on this line
                    float main = baseOf(k);
                    if (lineGrow > 0 && mainSize > lineUsed) { main += (mainSize - lineUsed) * cs.grow / lineGrow; }
                    main = Clamp(main, cs.minWidth, cs.maxWidth, mainSize, env);
                    size = main / cs.aspectRatio;
                }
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
    for (Node::Fragment& f : n.fragments) { f.rect.min = f.rect.min + by, f.rect.max = f.rect.max + by; }
    for (NodeId c : n.children) { Translate(c, by); }
}

void Document::Layout(Vec2 viewport, const TextMeasure& measure) {
    m_viewport = viewport;
    if (m_standards) { // an element's own text set by the game replaces its text children (textContent): the markup's
                       // "<span id=status>not connected</span>" plus status.text = "..." drew both
        // The text goes into one text child (made once if there is none), so an inline element's text flows with
        // the line like markup text does (a <span> the game filled in a block of text was laid out empty).
        std::vector<NodeId> needText;
        for (std::size_t i = 0; i < m_nodes.size(); ++i) {
            Node& n = m_nodes[i];
            if (n.text.empty() || n.tag == "#text" || n.edit || n.pseudo != 0) { continue; }
            bool placed = false;
            for (NodeId k : n.children) {
                Node& c = m_nodes[k];
                if (c.tag != "#text") { continue; }
                if (!placed) { if (c.text != n.text) { c.text = n.text; } placed = true; }
                else if (!c.text.empty()) { c.text.clear(); }
            }
            if (!placed) { needText.push_back(NodeId(i)); }
        }
        for (NodeId id : needText) { const std::string text = m_nodes[id].text; Add(id, "#text", text); }
        if (!needText.empty()) { InvalidateStyles(); }
    }
    ComputeStyles();
    m_canvasBackground = Color{0, 0, 0, 0};
    if (m_standards && m_nodes[0].tag != "html") { // the canvas takes the html (else body) background (CSS 2 14.2): a body
                                                   // shorter than the window no longer leaves a band of the clear colour
        auto childTag = [&](NodeId parent, std::string_view tag) -> int {
            for (NodeId k : m_nodes[parent].children) { if (m_nodes[k].tag == tag) { return int(k); } }
            return -1;
        };
        const int html = childTag(0, "html");
        const int body = html >= 0 ? childTag(NodeId(html), "body") : -1;
        if (html >= 0 && m_nodes[0].style.background.a <= 0.0f) {
            const Color& hb = m_nodes[std::size_t(html)].style.background;
            const Color canvas = hb.a > 0.0f ? hb : body >= 0 ? m_nodes[std::size_t(body)].style.background : Color{0, 0, 0, 0};
            if (canvas.a > 0.0f) { m_canvasBackground = canvas; }
        }
    }
    m_measure = measure;
    // A static page keeps last frame's boxes (a restyle always lays out again: no need to hash then)
    if (m_layoutValid && m_layoutGeneration == m_styleGeneration && LayoutInputs(viewport, measure) == m_layoutInputs) { return; }
    LayoutAll(viewport, measure);
    m_layoutInputs = LayoutInputs(viewport, measure), m_layoutValid = true, m_layoutGeneration = m_styleGeneration; // (after: layout's own clamping counts)
}

void Document::LayoutAll(Vec2 viewport, const TextMeasure& measure) {
    Node& root = m_nodes[0];
    root.box = Rect::FromPosSize({0, 0}, viewport);
    if (root.style.display != Display::None) { LayoutNode(0, measure); }
    if (!m_containerSizes.empty()) { // @container queries read last layout's sizes: once more if one changed
        bool moved = false;
        for (const auto& [c, size] : m_containerSizes) {
            const Node& cn = m_nodes[c];
            const float w = std::max(0.0f, cn.box.max.x - cn.box.min.x - cn.style.padding.Horizontal() - cn.style.border.Horizontal());
            const float h = cn.style.containerType == 2 ? std::max(0.0f, cn.box.max.y - cn.box.min.y - cn.style.padding.Vertical() - cn.style.border.Vertical()) : 0.0f;
            moved = moved || std::fabs(w - size.x) > 0.01f || std::fabs(h - size.y) > 0.01f;
        }
        if (moved) {
            InvalidateStyles();
            ComputeStyles();
            m_nodes[0].box = Rect::FromPosSize({0, 0}, viewport);
            if (m_nodes[0].style.display != Display::None) { LayoutNode(0, measure); }
        }
    }
    // position: relative: laid out where it would be, then moved with its subtree (left over right, top over bottom)
    for (std::size_t i = 1; i < m_nodes.size(); ++i) {
        const Node& n = m_nodes[i];
        if (n.style.position != Position::Relative || n.parent == kNoNode) { continue; }
        const Style& st = n.style;
        const Node& pn = m_nodes[n.parent];
        const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
        const float cbw = std::max(0.0f, pn.box.max.x - pn.box.min.x - pn.style.padding.Horizontal() - pn.style.border.Horizontal()), cbh = HeightBase(NodeId(i));
        const float dx = !st.left.IsAuto() ? st.left.Resolve(cbw, 0, env) : !st.right.IsAuto() ? -st.right.Resolve(cbw, 0, env) : 0.0f;
        const float dy = !st.top.IsAuto() ? st.top.Resolve(cbh, 0, env) : !st.bottom.IsAuto() ? -st.bottom.Resolve(cbh, 0, env) : 0.0f;
        if (dx != 0 || dy != 0) { Translate(NodeId(i), {dx, dy}); }
    }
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

NodeId Document::ResizeGripAt(Vec2 p) const {
    for (NodeId id = HitTest(p); id != kNoNode; id = m_nodes[id].parent) {
        const Node& n = m_nodes[id];
        if (n.style.resize == 0 || (n.style.overflow == Overflow::Visible && !n.edit)) { continue; }
        if (p.x >= n.box.max.x - 14 && p.y >= n.box.max.y - 14 && p.x < n.box.max.x && p.y < n.box.max.y) { return id; }
    }
    return kNoNode;
}

void Document::PointerDrag(Vec2 p) {
    m_pointerPos = p;
    if (m_mediaPressed != kNoNode && m_mediaPressed < m_nodes.size()) { MediaPointer(m_mediaPressed, p, true, false, false, 0); }
    if (m_resizing != kNoNode) { // resize: the border box follows the pointer (min 16 px); width / height overridden
        Node& n = m_nodes[m_resizing];
        const Style& st = n.style;
        const float extraX = st.contentBox ? st.padding.Horizontal() + st.border.Horizontal() : 0.0f;
        const float extraY = st.contentBox ? st.padding.Vertical() + st.border.Vertical() : 0.0f;
        const Vec2 size{std::max(16.0f, m_resizeSize.x + p.x - m_resizeFrom.x), std::max(16.0f, m_resizeSize.y + p.y - m_resizeFrom.y)};
        if (st.resize != 3) { n.userSize.x = size.x - extraX; }
        if (st.resize != 2) { n.userSize.y = size.y - extraY; }
        return;
    }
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
        const CssEnv env{ts.fontSize, m_rootFontSize, m_viewport};
    const Vec2 o{n.box.min.x + ts.originX.Resolve(n.box.max.x - n.box.min.x, 0, env), n.box.min.y + ts.originY.Resolve(n.box.max.y - n.box.min.y, 0, env)};
        if (ts.scale.x == 0 || ts.scale.y == 0) { return kNoNode; }
        p = {o.x + (p.x - o.x - ts.translate.x) / ts.scale.x, o.y + (p.y - o.y - ts.translate.y) / ts.scale.y};
    }
    if (n.vertical) { // into the sideways box the children were laid out in (drawn turned 90 degrees clockwise)
        const Vec2 ctr{(n.box.min.x + n.box.max.x) * 0.5f, (n.box.min.y + n.box.max.y) * 0.5f};
        const bool in = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
        if (!in) { return kNoNode; }
        p = {ctr.x + (p.y - ctr.y), ctr.y - (p.x - ctr.x)};
        std::vector<NodeId> order(n.children.rbegin(), n.children.rend());
        for (NodeId c : order) {
            if (m_nodes[c].tag == "#text") { continue; }
            if (const NodeId hit = HitNode(c, p); hit != kNoNode) { return hit; }
        }
        return n.style.visible && n.style.pointerEvents ? id : kNoNode;
    }
    if (ts.clipShape != 0 && !InsideClipShape(id, p)) { return kNoNode; } // (clip-path: children outside the shape too)
    if (ts.hasClip && !(p.x >= n.box.min.x + ts.clipInset.left && p.x < n.box.max.x - ts.clipInset.right &&
                        p.y >= n.box.min.y + ts.clipInset.top && p.y < n.box.max.y - ts.clipInset.bottom)) { return kNoNode; }
    const bool inside = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
    if (!inside && n.style.overflow != Overflow::Visible) { return kNoNode; } // clipped children are not there either
    // Children on top first: higher z-index, then later siblings.
    std::vector<NodeId> order(n.children.rbegin(), n.children.rend());
    std::stable_sort(order.begin(), order.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.zIndex > m_nodes[b].style.zIndex; });
    for (NodeId c : order) {
        if (m_nodes[c].tag == "#text") { continue; } // (text belongs to its element: hits go there)
        if (const NodeId hit = HitNode(c, p); hit != kNoNode) { return hit; }
    }
    return inside && n.style.visible && n.style.pointerEvents ? id : kNoNode; // (hidden / pointer-events: none: see through)
}

NodeId Document::HitTest(Vec2 p) const { return HitNode(0, p); }

std::string Document::DumpLayout() const {
    std::string out;
    auto num = [](float v) { char b[32]; std::snprintf(b, sizeof b, "%.1f", double(v)); std::string t = b; if (t.ends_with(".0")) { t.resize(t.size() - 2); } return t == "-0" ? std::string("0") : t; };
    auto rect = [&](Rect r) { return num(r.min.x) + "," + num(r.min.y) + " " + num(r.max.x - r.min.x) + "x" + num(r.max.y - r.min.y); };
    std::function<void(NodeId, int)> walk = [&](NodeId id, int depth) {
        const Node& n = m_nodes[id];
        if (n.style.display == Display::None || BlankText(n)) { return; }
        out.append(std::size_t(depth) * 2, ' ');
        if (n.tag == "#text") {
            out += "#text";
            for (const Node::Fragment& f : n.fragments) { out += " [" + rect(f.rect) + " \"" + f.text + "\"]"; }
        } else {
            out += n.tag + (n.id.empty() ? "" : "#" + n.id) + " " + rect(n.box);
            if (n.vertical) { out += " vertical"; }
        }
        out += '\n';
        for (NodeId c : n.children) { walk(c, depth + 1); }
    };
    if (!m_nodes.empty()) { walk(0, 0); }
    return out;
}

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
        const float top = s.box.min.y + s.style.border.top + s.style.padding.top + s.style.scrollPaddingTop, bottom = s.box.max.y - s.style.border.bottom - s.style.padding.bottom;
        float delta = 0;
        if (target.min.y - m_nodes[id].style.scrollMarginTop < top) { delta = target.min.y - m_nodes[id].style.scrollMarginTop - top; } // (scroll-margin / scroll-padding: room above)
        else if (target.max.y > bottom) { delta = std::min(target.max.y - bottom, target.min.y - top); }
        if (delta != 0) {
            s.scrollY = std::clamp(s.scrollY + delta, 0.0f, s.scrollMax);
            target.min.y -= delta, target.max.y -= delta;
        }
    }
}

std::string Document::PointerMove(Vec2 p) {
    m_pointerPos = p;
    const NodeId hit = HitTest(p);
    for (Node& n : m_nodes) { n.hovered = false; }
    for (NodeId id = hit; id != kNoNode; id = m_nodes[id].parent) { m_nodes[id].hovered = true; }
    return {};
}

std::string Document::PointerDown(Vec2 p) {
    PointerMove(p);
    if (const NodeId grip = ResizeGripAt(p); grip != kNoNode) {
        m_resizing = grip, m_resizeFrom = p;
        m_resizeSize = {m_nodes[grip].box.max.x - m_nodes[grip].box.min.x, m_nodes[grip].box.max.y - m_nodes[grip].box.min.y};
        return {};
    }
    NodeId id = HitTest(p);
    if (id != kNoNode) { MediaPointer(id, p, true, true, false, 0); m_mediaPressed = id; }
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
    m_pointerPos = p;
    if (m_resizing != kNoNode) { m_resizing = kNoNode; return {}; }
    if (m_mediaPressed != kNoNode && m_mediaPressed < m_nodes.size()) { MediaPointer(m_mediaPressed, p, false, false, true, 0); } // (released over the element it was pressed on: the drag stays with it)
    m_mediaPressed = kNoNode;
    const NodeId pressed = m_pressed;
    m_pressed = kNoNode;
    if (pressed == kNoNode) { return {}; }
    m_nodes[pressed].pressed = false;
    const Rect& b = m_nodes[pressed].box;
    const bool inside = p.x >= b.min.x && p.x < b.max.x && p.y >= b.min.y && p.y < b.max.y;
    if (inside) { m_clicked = pressed; }
    // A text field's action is its submit (Enter): clicking into it only focuses it (it fired 'play' on every click).
    return inside && !m_nodes[pressed].edit ? m_nodes[pressed].action : std::string{};
}

void Document::SetFocus(NodeId id) {
    if (m_focused != kNoNode) { m_nodes[m_focused].focused = false; }
    m_focused = id;
    if (id != kNoNode) {
        m_nodes[id].focused = true;
        ScrollIntoView(id);
        if (m_nodes[id].edit) { CaretMoved(); } // the caret shows right away, not in an off blink phase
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
