// Document: the cascade, rule index, transitions and animations (included by Document.cpp).
// Not a header: it shares Document.cpp's includes and anonymous namespace helpers.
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

