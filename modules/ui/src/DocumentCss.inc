// Document: CSS values: lengths, colours, shorthands, calc() (included by Document.cpp: one translation unit).
// Not a header: it shares Document.cpp's includes and anonymous namespace helpers.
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



