#include <string>
#include <set>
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
void Apply(Style& st, std::string_view property, std::string_view value) {
    property = Trim(property), value = Trim(value);
    if (value.ends_with("!important")) { value = Trim(value.substr(0, value.size() - 10)); } // accepted, not ranked
    float f = 0;
    if (property == "overflow" || property == "overflow-y") {
        st.overflow = value == "hidden" || value == "clip" ? Overflow::Hidden : (value == "scroll" || value == "auto") ? Overflow::Scroll : Overflow::Visible;
    }
    else if (property == "position") { st.position = value == "absolute" ? Position::Absolute : Position::Static; }
    else if (property == "top") { ParseLength(value, st.top); }
    else if (property == "left") { ParseLength(value, st.left); }
    else if (property == "right") { ParseLength(value, st.right); }
    else if (property == "bottom") { ParseLength(value, st.bottom); }
    else if (property == "display") { st.display = value == "none" ? Display::None : Display::Flex; }
    else if (property == "flex-wrap") { st.wrap = value == "wrap" || value == "wrap-reverse"; }
    else if (property == "flex-direction") { st.direction = value.starts_with("row") ? Direction::Row : Direction::Column; }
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
    else if (property == "gap") { ParsePx(value, st.gap); }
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
    else if (property == "background" || property == "background-color") { ParseColor(value, st.background); }
    else if (property == "color") { ParseColor(value, st.color); }
    else if (property == "border") { // "2px solid #fff": width + colour, any order; "none"
        if (value == "none") { st.borderWidth = 0; }
        for (std::string_view part : SplitSpaces(value)) {
            if (!ParsePx(part, st.borderWidth)) { ParseColor(part, st.borderColor); }
        }
    }
    else if (property == "border-width") { ParsePx(value, st.borderWidth); }
    else if (property == "border-radius") { ParsePx(value, st.borderRadius); }
    else if (property == "border-color") { ParseColor(value, st.borderColor); }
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
    else if (tag == "input" || tag == "textarea") {
        st.padding = {8, 12, 8, 12};
        st.borderWidth = 2;
        st.background = Color{1, 1, 1, 0.08f};
        st.borderColor = Color{1, 1, 1, 0.35f};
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
    std::string_view rest = text;
    while (true) {
        const std::size_t open = rest.find('{');
        if (open == std::string_view::npos) { break; }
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
            if (!norm.empty()) { m_rules.push_back({norm, std::string(block), Specificity(norm), static_cast<int>(m_rules.size())}); }
            if (comma == std::string_view::npos) { break; }
            list.remove_prefix(comma + 1);
        }
        rest.remove_prefix(close + 1);
    }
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
        }
        for (const Rule& r : m_rules) {
            if (Matches(n, r.selector)) { ApplyDeclarations(st, r.declarations); }
        }
        ApplyDeclarations(st, n.inlineStyle);
        n.style = st;
    }
}

// ------------------------------------------------------------------------------------------------- layout

namespace {

std::vector<std::string> Wrap(std::string_view text, float maxWidth, float fontSize, const TextMeasure& m) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) { // explicit newlines first
        const std::size_t nl = text.find('\n', start);
        const std::string_view para = text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        std::string line;
        std::size_t i = 0;
        while (i < para.size()) {
            while (i < para.size() && para[i] == ' ') { ++i; }
            std::size_t j = i;
            while (j < para.size() && para[j] != ' ') { ++j; }
            if (j == i) { break; }
            const std::string_view word = para.substr(i, j - i);
            std::string candidate = line.empty() ? std::string(word) : line + " " + std::string(word);
            if (!line.empty() && maxWidth > 0 && m.Width(candidate, fontSize) > maxWidth + 0.01f) {
                lines.push_back(std::move(line));
                line = std::string(word);
            } else {
                line = std::move(candidate);
            }
            i = j;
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

Vec2 Document::ContentSize(NodeId id, float availableWidth, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + 2 * st.borderWidth, frameV = st.padding.Vertical() + 2 * st.borderWidth;
    float inner = availableWidth < 0 ? -1.0f : std::max(0.0f, availableWidth - frame);
    if (!st.width.IsAuto() && st.width.unit == Length::Unit::Px) { inner = std::max(0.0f, st.width.value - frame); }
    float w = 0, h = 0;
    if (n.edit) { // fields: about 20 characters wide, `rows` lines tall
        w = inner > 0 && st.width.IsAuto() ? std::min(inner, st.fontSize * 11.0f) : st.fontSize * 11.0f;
        h = float(n.rows) * st.fontSize * measure.lineHeight;
    } else if (!n.src.empty() || n.image.IsValid()) { // images: natural size, aspect kept when one side is set
        w = n.imageSize.x, h = n.imageSize.y;
        if (!st.width.IsAuto() && st.width.unit == Length::Unit::Px && w > 0) {
            h *= inner / w, w = inner;
        } else if (!st.height.IsAuto() && st.height.unit == Length::Unit::Px && h > 0) {
            const float ih = std::max(0.0f, st.height.value - frameV);
            w *= ih / h, h = ih;
        }
    } else if (!n.text.empty()) {
        const auto lines = Wrap(n.text, inner, st.fontSize, measure);
        for (const auto& l : lines) { w = std::max(w, measure.Width(l, st.fontSize)); }
        h = float(lines.size()) * st.fontSize * measure.lineHeight;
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
    if (visible > 1) { (st.direction == Direction::Row ? w : h) += st.gap * float(visible - 1); }
    return {w + frame, h + frameV};
}

void Document::LayoutNode(NodeId id, const TextMeasure& measure) {
    Node& n = m_nodes[id];
    const Style st = n.style;
    const Rect content{{n.box.min.x + st.borderWidth + st.padding.left, n.box.min.y + st.borderWidth + st.padding.top},
                       {n.box.max.x - st.borderWidth - st.padding.right, n.box.max.y - st.borderWidth - st.padding.bottom}};
    const Vec2 inner{std::max(0.0f, content.max.x - content.min.x), std::max(0.0f, content.max.y - content.min.y)};
    n.lines = n.text.empty() ? std::vector<std::string>{} : Wrap(n.text, inner.x, st.fontSize, measure);
    const float textHeight = float(n.lines.size()) * st.fontSize * measure.lineHeight;

    std::vector<NodeId> kids, absolute;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None) { continue; }
        (cs.position == Position::Absolute ? absolute : kids).push_back(c);
    }
    // Absolutely positioned children: relative to this node's padding box; left+right (or top+bottom) stretch,
    // otherwise width/height or the content size.
    const Rect pad{{n.box.min.x + st.borderWidth, n.box.min.y + st.borderWidth}, {n.box.max.x - st.borderWidth, n.box.max.y - st.borderWidth}};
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
        w = Clamp(w, cs.minWidth, cs.maxWidth, padSize.x), h = Clamp(h, cs.minHeight, cs.maxHeight, padSize.y);
        c.box = Rect::FromPosSize({pad.min.x + x, pad.min.y + y}, {w, h});
        LayoutNode(a, measure);
    }
    if (kids.empty()) { return; }
    const bool row = st.direction == Direction::Row;
    const float mainSize = row ? inner.x : std::max(0.0f, inner.y - textHeight);
    const float crossTotal = row ? inner.y - textHeight : inner.x;
    // One flex line: sizes along the main axis, then cross sizes and positions inside [crossOffset, + crossSize).
    auto layoutLine = [&](const std::vector<NodeId>& kids, float crossOffset, float crossSize) {
        struct Item {
            float base, size, cross, marginMain, marginCross0, marginCross1, marginMain0;
        };
        std::vector<Item> items(kids.size());
        float used = st.gap * float(kids.size() - 1);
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
                float occupied = st.gap * float(kids.size() - 1), weight = 0;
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
            else if (align == Align::Stretch) { it.cross = avail; }
            else {
                const Vec2 c = ContentSize(kids[k], row ? it.size : avail, measure);
                it.cross = std::min(row ? c.y : c.x, row ? 1e9f : avail);
            }
            it.cross = Clamp(it.cross, row ? cs.minHeight : cs.minWidth, row ? cs.maxHeight : cs.maxWidth, crossSize);
        }
        // main-axis placement
        float total = st.gap * float(kids.size() - 1);
        for (const Item& it : items) { total += it.size + it.marginMain; }
        const float leftover = mainSize - total;
        float pos = 0, between = st.gap;
        const float count = float(kids.size());
        switch (st.justify) {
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
    if (!st.wrap) {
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
            const float need = lines.back().empty() ? base : used + st.gap + base;
            if (!lines.back().empty() && need > mainSize + 0.01f) {
                lines.emplace_back();
                used = base;
            } else {
                used = need;
            }
            lines.back().push_back(k);
        }
        float offset = 0;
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
            if (lines.size() == 1) { lineCross = crossTotal; }
            layoutLine(line, offset, lineCross);
            offset += lineCross + st.gap;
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
    ComputeStyles();
    m_measure = measure;
    Node& root = m_nodes[0];
    root.box = Rect::FromPosSize({0, 0}, viewport);
    if (root.style.display != Display::None) { LayoutNode(0, measure); }
    // Fields scroll sideways to keep the caret in view.
    for (Node& n : m_nodes) {
        if (!n.edit || n.edit->multiline) { continue; }
        const Style& st = n.style;
        const float inner = n.box.max.x - n.box.min.x - st.padding.Horizontal() - 2 * st.borderWidth;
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
    const float left = n.box.min.x + st.borderWidth + st.padding.left - n.scrollX;
    const float top = n.box.min.y + st.borderWidth + st.padding.top - (n.edit->multiline ? n.scrollY : 0.0f);
    const float lineHeight = st.fontSize * m_measure.lineHeight;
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
    if (m_pressed == kNoNode || !m_nodes[m_pressed].edit) { return; }
    m_nodes[m_pressed].edit->SetCaret(FieldIndexAt(m_pressed, p), true);
    CaretMoved();
}

void Document::PointerDoubleClick(Vec2 p) {
    NodeId id = HitTest(p);
    while (id != kNoNode && !m_nodes[id].edit) { id = m_nodes[id].parent; }
    if (id == kNoNode) { return; }
    m_nodes[id].edit->SelectWordAt(FieldIndexAt(id, p));
    CaretMoved();
}

// ------------------------------------------------------------------------------------------------- input

NodeId Document::HitNode(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (n.style.display == Display::None) { return kNoNode; }
    const bool inside = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
    if (!inside && n.style.overflow != Overflow::Visible) { return kNoNode; } // clipped children are not there either
    for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) { // later siblings are drawn on top
        if (const NodeId hit = HitNode(*it, p); hit != kNoNode) { return hit; }
    }
    return inside ? id : kNoNode;
}

NodeId Document::HitTest(Vec2 p) const { return HitNode(0, p); }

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
        const float top = s.box.min.y + s.style.borderWidth + s.style.padding.top, bottom = s.box.max.y - s.style.borderWidth - s.style.padding.bottom;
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
        if (nodes[id].style.display == Display::None) { return false; }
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
