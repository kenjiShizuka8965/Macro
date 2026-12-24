#include "macro/ui/Markup.hpp"
#include "macro/core/Strings.hpp"

#include <algorithm>
#include <cstdlib>
#include <cctype>
#include <vector>

#include "macro/core/input/IInput.hpp"

namespace macro::ui {

namespace {

bool IsSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }


void AppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) { out += char(cp); }
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)), out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x110000) { out += char(0xF0 | (cp >> 18)), out += char(0x80 | ((cp >> 12) & 0x3F)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F)); }
}

/// The named entities the parser knows (HTML Latin-1, punctuation, symbols, arrows + quot / amp / apos / lt / gt),
/// sorted by name; &nbsp; is a real non-breaking space (U+00A0: it is not collapsed and does not end a line).
struct NamedEntity { std::string_view name; const char* utf8; };
constexpr NamedEntity kEntities[] = {
    {"AElig", "\xC3\x86"},
    {"Aacute", "\xC3\x81"},
    {"Acirc", "\xC3\x82"},
    {"Agrave", "\xC3\x80"},
    {"Aring", "\xC3\x85"},
    {"Atilde", "\xC3\x83"},
    {"Auml", "\xC3\x84"},
    {"Ccedil", "\xC3\x87"},
    {"Dagger", "\xE2\x80\xA1"},
    {"ETH", "\xC3\x90"},
    {"Eacute", "\xC3\x89"},
    {"Ecirc", "\xC3\x8A"},
    {"Egrave", "\xC3\x88"},
    {"Euml", "\xC3\x8B"},
    {"Iacute", "\xC3\x8D"},
    {"Icirc", "\xC3\x8E"},
    {"Igrave", "\xC3\x8C"},
    {"Iuml", "\xC3\x8F"},
    {"Ntilde", "\xC3\x91"},
    {"Oacute", "\xC3\x93"},
    {"Ocirc", "\xC3\x94"},
    {"Ograve", "\xC3\x92"},
    {"Oslash", "\xC3\x98"},
    {"Otilde", "\xC3\x95"},
    {"Ouml", "\xC3\x96"},
    {"Prime", "\xE2\x80\xB3"},
    {"THORN", "\xC3\x9E"},
    {"Uacute", "\xC3\x9A"},
    {"Ucirc", "\xC3\x9B"},
    {"Ugrave", "\xC3\x99"},
    {"Uuml", "\xC3\x9C"},
    {"Yacute", "\xC3\x9D"},
    {"aacute", "\xC3\xA1"},
    {"acirc", "\xC3\xA2"},
    {"acute", "\xC2\xB4"},
    {"aelig", "\xC3\xA6"},
    {"agrave", "\xC3\xA0"},
    {"amp", "\x26"},
    {"apos", "\x27"},
    {"aring", "\xC3\xA5"},
    {"asymp", "\xE2\x89\x88"},
    {"atilde", "\xC3\xA3"},
    {"auml", "\xC3\xA4"},
    {"bdquo", "\xE2\x80\x9E"},
    {"brvbar", "\xC2\xA6"},
    {"bull", "\xE2\x80\xA2"},
    {"ccedil", "\xC3\xA7"},
    {"cedil", "\xC2\xB8"},
    {"cent", "\xC2\xA2"},
    {"copy", "\xC2\xA9"},
    {"crarr", "\xE2\x86\xB5"},
    {"curren", "\xC2\xA4"},
    {"dagger", "\xE2\x80\xA0"},
    {"darr", "\xE2\x86\x93"},
    {"deg", "\xC2\xB0"},
    {"divide", "\xC3\xB7"},
    {"eacute", "\xC3\xA9"},
    {"ecirc", "\xC3\xAA"},
    {"egrave", "\xC3\xA8"},
    {"eth", "\xC3\xB0"},
    {"euml", "\xC3\xAB"},
    {"euro", "\xE2\x82\xAC"},
    {"frac12", "\xC2\xBD"},
    {"frac14", "\xC2\xBC"},
    {"frac34", "\xC2\xBE"},
    {"ge", "\xE2\x89\xA5"},
    {"gt", "\x3E"},
    {"harr", "\xE2\x86\x94"},
    {"hellip", "\xE2\x80\xA6"},
    {"iacute", "\xC3\xAD"},
    {"icirc", "\xC3\xAE"},
    {"iexcl", "\xC2\xA1"},
    {"igrave", "\xC3\xAC"},
    {"infin", "\xE2\x88\x9E"},
    {"iquest", "\xC2\xBF"},
    {"iuml", "\xC3\xAF"},
    {"laquo", "\xC2\xAB"},
    {"larr", "\xE2\x86\x90"},
    {"ldquo", "\xE2\x80\x9C"},
    {"le", "\xE2\x89\xA4"},
    {"lowast", "\xE2\x88\x97"},
    {"lsaquo", "\xE2\x80\xB9"},
    {"lsquo", "\xE2\x80\x98"},
    {"lt", "\x3C"},
    {"macr", "\xC2\xAF"},
    {"mdash", "\xE2\x80\x94"},
    {"micro", "\xC2\xB5"},
    {"middot", "\xC2\xB7"},
    {"minus", "\xE2\x88\x92"},
    {"nbsp", "\xC2\xA0"},
    {"ndash", "\xE2\x80\x93"},
    {"ne", "\xE2\x89\xA0"},
    {"not", "\xC2\xAC"},
    {"ntilde", "\xC3\xB1"},
    {"oacute", "\xC3\xB3"},
    {"ocirc", "\xC3\xB4"},
    {"ograve", "\xC3\xB2"},
    {"ordf", "\xC2\xAA"},
    {"ordm", "\xC2\xBA"},
    {"oslash", "\xC3\xB8"},
    {"otilde", "\xC3\xB5"},
    {"ouml", "\xC3\xB6"},
    {"para", "\xC2\xB6"},
    {"part", "\xE2\x88\x82"},
    {"permil", "\xE2\x80\xB0"},
    {"plusmn", "\xC2\xB1"},
    {"pound", "\xC2\xA3"},
    {"prime", "\xE2\x80\xB2"},
    {"prod", "\xE2\x88\x8F"},
    {"quot", "\x22"},
    {"radic", "\xE2\x88\x9A"},
    {"raquo", "\xC2\xBB"},
    {"rarr", "\xE2\x86\x92"},
    {"rdquo", "\xE2\x80\x9D"},
    {"reg", "\xC2\xAE"},
    {"rsaquo", "\xE2\x80\xBA"},
    {"rsquo", "\xE2\x80\x99"},
    {"sbquo", "\xE2\x80\x9A"},
    {"sect", "\xC2\xA7"},
    {"shy", "\xC2\xAD"},
    {"sum", "\xE2\x88\x91"},
    {"sup1", "\xC2\xB9"},
    {"sup2", "\xC2\xB2"},
    {"sup3", "\xC2\xB3"},
    {"szlig", "\xC3\x9F"},
    {"thorn", "\xC3\xBE"},
    {"times", "\xC3\x97"},
    {"trade", "\xE2\x84\xA2"},
    {"uacute", "\xC3\xBA"},
    {"uarr", "\xE2\x86\x91"},
    {"ucirc", "\xC3\xBB"},
    {"ugrave", "\xC3\xB9"},
    {"uml", "\xC2\xA8"},
    {"uuml", "\xC3\xBC"},
    {"yacute", "\xC3\xBD"},
    {"yen", "\xC2\xA5"},
    {"yuml", "\xC3\xBF"},
};

std::string_view NamedEntityValue(std::string_view name) {
    const auto it = std::lower_bound(std::begin(kEntities), std::end(kEntities), name, [](const NamedEntity& e, std::string_view n) { return e.name < n; });
    return it != std::end(kEntities) && it->name == name ? std::string_view(it->utf8) : std::string_view{};
}

std::string Decode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        const std::size_t semi = s.find(';', i);
        if (semi == std::string_view::npos || semi - i > 10) { out += '&'; continue; }
        const std::string_view name = s.substr(i + 1, semi - i - 1);
        if (const std::string_view named = NamedEntityValue(name); !named.empty()) { out += named; }
        else if (name.size() > 1 && name[0] == '#') {
            unsigned cp = 0;
            const bool hex = name[1] == 'x' || name[1] == 'X';
            bool valid = name.size() > (hex ? 2u : 1u);
            for (std::size_t k = hex ? 2 : 1; k < name.size() && valid; ++k) {
                const char c = name[k];
                const int d = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                valid = d >= 0 && cp < 0x110000;
                cp = cp * (hex ? 16 : 10) + unsigned(std::max(d, 0));
            }
            if (!valid || cp >= 0x110000) { out += s.substr(i, semi - i + 1); }
            else { AppendUtf8(out, cp); }
        } else {
            out += s.substr(i, semi - i + 1);
            i = semi;
            continue;
        }
        i = semi;
    }
    return out;
}

/// Collapses runs of whitespace to one space (HTML text rules).
void AppendText(std::string& to, std::string_view raw) {
    for (char c : Decode(raw)) {
        if (IsSpace(c)) {
            if (!to.empty() && to.back() != ' ' && to.back() != '\n') { to += ' '; }
        } else {
            to += c;
        }
    }
}

void TrimEnd(std::string& s) {
    while (!s.empty() && s.back() == ' ') { s.pop_back(); }
}

bool IsVoid(std::string_view tag) {
    for (std::string_view v : {"br", "img", "input", "hr", "meta", "link", "area", "base", "col", "embed", "source", "track", "wbr", "param"}) { if (tag == v) { return true; } }
    return false;
}

// ---- the HTML tree builder's recovery rules (WHATWG HTML 13.2.6, the "in body" subset), standards mode only
bool In(std::string_view tag, std::initializer_list<std::string_view> set) {
    for (std::string_view t : set) { if (tag == t) { return true; } }
    return false;
}
/// Formatting elements: closed early by a block end, they are reopened before the next text / inline element.
bool Formatting(std::string_view tag) {
    return In(tag, {"a", "b", "big", "code", "em", "font", "i", "nobr", "s", "small", "strike", "strong", "tt", "u"});
}
/// Elements whose start tag closes an open <p> (in button scope).
bool ClosesP(std::string_view tag) {
    return In(tag, {"address", "article", "aside", "blockquote", "center", "details", "dialog", "dir", "div", "dl", "fieldset", "figcaption", "figure",
                    "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup", "hr", "main", "menu", "nav", "ol", "p", "pre", "section",
                    "summary", "table", "ul", "li", "dd", "dt", "listing", "search"});
}
/// Scope boundaries: an element of `target` is in scope when found before one of these (from the current node up).
bool ScopeBoundary(std::string_view tag, bool buttonScope, bool listScope) {
    if (In(tag, {"applet", "caption", "html", "table", "td", "th", "marquee", "object", "template", "root"})) { return true; }
    if (buttonScope && tag == "button") { return true; }
    if (listScope && (tag == "ol" || tag == "ul")) { return true; }
    return false;
}
/// "Special" elements stop the search for an open <li> / <dd> / <dt> (address, div and p excepted).
bool Special(std::string_view tag) {
    return !In(tag, {"address", "div", "p"}) &&
           In(tag, {"address", "applet", "area", "article", "aside", "base", "blockquote", "body", "br", "button", "caption", "center", "col", "dd", "details",
                    "dialog", "dir", "div", "dl", "dt", "embed", "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6",
                    "head", "header", "hgroup", "hr", "html", "img", "input", "li", "link", "main", "menu", "meta", "nav", "ol", "p", "pre", "section",
                    "select", "summary", "table", "tbody", "td", "textarea", "tfoot", "th", "thead", "tr", "ul"});
}

} // namespace

MarkupResult LoadHtml(Document& doc, std::string_view html, NodeId parent) {
    if (html.find('\r') != std::string_view::npos) {
        // HTML input preprocessing: CR LF and lone CR become LF (a checkout with Windows line ends lays out the same).
        std::string lf;
        lf.reserve(html.size());
        for (std::size_t i = 0; i < html.size(); ++i) {
            if (html[i] != '\r') { lf += html[i]; continue; }
            lf += '\n';
            if (i + 1 < html.size() && html[i + 1] == '\n') { ++i; }
        }
        return LoadHtml(doc, lf, parent);
    }
    MarkupResult result;
    std::vector<NodeId> open{parent};
    // (standards mode) the HTML "list of active formatting elements", simplified: formatting elements that an end tag
    // or an implied end closed although their own end tag has not come yet; reopened (cloned) before the next text or
    // inline element, so "<p><b>x<p>y" keeps y bold and "<b>1<i>2</b>3</i>" puts 3 in a new <i>.
    std::vector<NodeId> pending;
    auto popTo = [&](std::size_t size, NodeId closing) {
        std::vector<NodeId> closed;
        for (std::size_t k2 = size; k2 < open.size(); ++k2) {
            if (open[k2] != closing && Formatting(doc[open[k2]].tag) && doc.StandardsMode()) { closed.push_back(open[k2]); }
        }
        open.resize(size);
        if (closing != kNoNode) { pending.erase(std::remove(pending.begin(), pending.end(), closing), pending.end()); }
        for (NodeId c : closed) { if (pending.size() < 12) { pending.push_back(c); } }
    };
    // foster parenting: text or a non-table element met directly in a table (not in a cell) goes just before the table
    auto inTableContext = [&] { return doc.StandardsMode() && In(doc[open.back()].tag, {"table", "tbody", "thead", "tfoot", "tr"}); };
    auto fosterParent = [&](NodeId node) {
        NodeId table = kNoNode;
        for (std::size_t k2 = open.size(); k2-- > 0;) { if (doc[open[k2]].tag == "table") { table = open[k2]; break; } }
        if (table == kNoNode || doc[table].parent == kNoNode) { return; }
        const NodeId from = doc[node].parent, to = doc[table].parent;
        auto& old = doc[from].children;
        old.erase(std::remove(old.begin(), old.end(), node), old.end());
        auto& kids = doc[to].children;
        kids.insert(std::find(kids.begin(), kids.end(), table), node);
        doc[node].parent = to;
    };
    auto reconstruct = [&] {
        for (NodeId f : pending) {
            const Node& src = doc[f];
            const std::string tag = src.tag;
            const auto attributes = src.attributes;
            const std::string id = src.id, style = src.inlineStyle;
            const auto classes = src.classes;
            const NodeId clone = doc.Add(open.back(), tag);
            Node& c = doc[clone];
            c.attributes = attributes, c.id = id, c.classes = classes, c.inlineStyle = style;
            open.push_back(clone);
        }
        pending.clear();
    };
    std::size_t i = 0;
    int line = 1;
    auto fail = [&](std::string message) {
        if (result.ok) { result.ok = false, result.error = "line " + std::to_string(line) + ": " + message; }
    };
    auto countLines = [&](std::size_t from, std::size_t to) {
        for (std::size_t k = from; k < to && k < html.size(); ++k) { line += html[k] == '\n'; }
    };
    while (i < html.size()) {
        const std::size_t lt = html.find('<', i);
        const std::size_t textEnd = lt == std::string_view::npos ? html.size() : lt;
        if (textEnd > i) {
            if (doc.StandardsMode()) { // text nodes in document order (whitespace kept: the layout collapses it per white-space)
                const std::string text = Decode(html.substr(i, textEnd - i));
                if (!pending.empty() && text.find_first_not_of(" \t\r\n") != std::string::npos) { reconstruct(); }
                const NodeId at = open.back();
                const auto& kids = doc[at].children;
                if (inTableContext() && text.find_first_not_of(" \t\r\n") != std::string::npos) { fosterParent(doc.Add(at, "#text", text)); }
                else if (!kids.empty() && doc[kids.back()].tag == "#text") { doc[kids.back()].text += text; }
                else { doc.Add(at, "#text", text); }
            } else {
                Node& cur = doc[open.back()];
                if (open.back() != 0 || parent != 0) { AppendText(cur.text, html.substr(i, textEnd - i)); }
            }
            countLines(i, textEnd);
        }
        if (lt == std::string_view::npos) { break; }
        i = lt;
        if (html.compare(i, 4, "<!--") == 0) {
            const std::size_t end = html.find("-->", i + 4);
            const std::size_t stop = end == std::string_view::npos ? html.size() : end + 3;
            countLines(i, stop);
            i = stop;
            continue;
        }
        if (html.compare(i, 2, "<!") == 0 || html.compare(i, 2, "<?") == 0) { // doctype, processing instructions
            const std::size_t end = html.find('>', i);
            if (AsciiLower(html.substr(i, std::min<std::size_t>(14, html.size() - i))) == "<!doctype html") { doc.SetStandardsMode(true); } // (browser defaults)
            i = end == std::string_view::npos ? html.size() : end + 1;
            continue;
        }
        std::size_t gt = i + 1; // the tag's '>' (not one inside a quoted attribute value)
        for (char quote = 0; gt < html.size(); ++gt) {
            const char c = html[gt];
            if (quote) { if (c == quote) { quote = 0; } }
            else if (c == '"' || c == '\'') { if (gt > i + 1 && (html[gt - 1] == '=' || IsSpace(html[gt - 1]))) { quote = c; } }
            else if (c == '>') { break; }
        }
        if (gt >= html.size()) { fail("unclosed tag"); break; }
        std::string_view tagText = html.substr(i + 1, gt - i - 1);
        countLines(i, gt);
        i = gt + 1;
        if (!tagText.empty() && tagText.front() == '/') { // closing tag
            const std::string name = AsciiLower(std::string_view(tagText.substr(1)).substr(0, tagText.substr(1).find_first_of(" \t\r\n")));
            if (doc.StandardsMode()) { // close it and whatever is open inside it; an end tag with nothing to close is ignored
                if (name == "br") { doc.Add(open.back(), "br"); continue; }
                bool found = false;
                for (std::size_t k2 = open.size(); k2 > 1; --k2) {
                    if (doc[open[k2 - 1]].tag == name) { popTo(k2 - 1, open[k2 - 1]), found = true; break; }
                    if (Special(doc[open[k2 - 1]].tag) && name != "p" && !In(name, {"li", "dd", "dt", "td", "th", "tr", "option"})) { break; } // (a special element in between: stray)
                }
                if (!found) { pending.erase(std::remove_if(pending.begin(), pending.end(), [&](NodeId f) { return doc[f].tag == name; }), pending.end()); }
                continue;
            }
            if (open.size() <= 1) { fail("</" + name + "> without an open element"); continue; }
            const std::string& expected = doc[open.back()].tag;
            if (expected != name) { fail("</" + name + "> closes <" + expected + ">"); }
            if (!doc.StandardsMode()) { TrimEnd(doc[open.back()].text); }
            open.pop_back();
            continue;
        }
        bool selfClosing = !tagText.empty() && tagText.back() == '/';
        if (selfClosing) { tagText.remove_suffix(1); }
        if (doc.StandardsMode()) { selfClosing = false; } // (HTML: "/>" means nothing on an HTML element; void ones never open)
        std::size_t k = 0;
        while (k < tagText.size() && !IsSpace(tagText[k])) { ++k; }
        const std::string tag = AsciiLower(tagText.substr(0, k));
        if (tag.empty()) { fail("empty tag"); continue; }
        if (doc.StandardsMode()) { // implied end tags (HTML "in body" insertion mode)
            auto inScope = [&](std::string_view target, bool button, bool list) -> std::size_t { // index + 1 in `open`, 0 = not in scope
                for (std::size_t k2 = open.size(); k2 > 1; --k2) {
                    const std::string& t = doc[open[k2 - 1]].tag;
                    if (t == target) { return k2; }
                    if (ScopeBoundary(t, button, list)) { return 0; }
                }
                return 0;
            };
            if (ClosesP(tag)) { if (const std::size_t at = inScope("p", true, false)) { popTo(at - 1, kNoNode); } }
            if (In(tag, {"h1", "h2", "h3", "h4", "h5", "h6"}) && In(doc[open.back()].tag, {"h1", "h2", "h3", "h4", "h5", "h6"})) { open.pop_back(); }
            if (tag == "li" || tag == "dd" || tag == "dt") { // an open item of the same kind closes (special elements stop the search)
                for (std::size_t k2 = open.size(); k2 > 1; --k2) {
                    const std::string& t = doc[open[k2 - 1]].tag;
                    if (t == tag || (tag != "li" && (t == "dd" || t == "dt"))) { popTo(k2 - 1, kNoNode); break; }
                    if (Special(t)) { break; }
                }
            }
            if (tag == "option" && doc[open.back()].tag == "option") { open.pop_back(); }
            if (tag == "td" || tag == "th" || tag == "tr") {
                for (std::size_t k2 = open.size(); k2 > 1; --k2) {
                    const std::string& t = doc[open[k2 - 1]].tag;
                    if (t == "table") { break; }
                    if (t == "td" || t == "th" || (tag == "tr" && t == "tr")) { popTo(k2 - 1, kNoNode); break; }
                }
            }
            if (tag == "a") { if (const std::size_t at = inScope("a", false, false)) { popTo(at - 1, open[at - 1]); } } // (nested links: the outer one ends)
            if (In(tag, {"table", "td", "th", "tr", "caption"})) { pending.clear(); } // (formatting does not leak into tables)
            else if (!ClosesP(tag) && !pending.empty() && tag != "style" && tag != "script") { reconstruct(); }
        }
        if (tag == "style") {
            const std::size_t end = html.find("</style>", i);
            const std::size_t stop = end == std::string_view::npos ? html.size() : end;
            doc.AddStyleSheet(html.substr(i, stop - i));
            countLines(i, stop);
            i = end == std::string_view::npos ? html.size() : end + 8;
            continue;
        }
        if (tag == "br" && doc.StandardsMode()) { doc.Add(open.back(), "br"); continue; } // (a forced line break in its line box)
        if (tag == "br") {
            std::string& t = doc[open.back()].text;
            TrimEnd(t);
            t += '\n';
            continue;
        }
        if (tag == "script") { // never run; skip the content
            const std::size_t end = html.find("</script>", i);
            i = end == std::string_view::npos ? html.size() : end + 9;
            continue;
        }
        const bool foster = inTableContext() && !In(tag, {"caption", "colgroup", "col", "tbody", "thead", "tfoot", "tr", "td", "th", "style", "script", "template", "form", "table"});
        const NodeId id = doc.Add(open.back(), tag);
        if (foster) { fosterParent(id); }
        // attributes: name="value" | name='value' | name=value | name
        while (k < tagText.size()) {
            while (k < tagText.size() && IsSpace(tagText[k])) { ++k; }
            std::size_t n0 = k;
            while (k < tagText.size() && !IsSpace(tagText[k]) && tagText[k] != '=') { ++k; }
            const std::string name = AsciiLower(tagText.substr(n0, k - n0));
            std::string value;
            while (k < tagText.size() && IsSpace(tagText[k])) { ++k; }
            if (k < tagText.size() && tagText[k] == '=') {
                ++k;
                while (k < tagText.size() && IsSpace(tagText[k])) { ++k; }
                if (k < tagText.size() && (tagText[k] == '"' || tagText[k] == '\'')) {
                    const char q = tagText[k++];
                    const std::size_t end = tagText.find(q, k);
                    value = Decode(tagText.substr(k, end == std::string_view::npos ? std::string_view::npos : end - k));
                    k = end == std::string_view::npos ? tagText.size() : end + 1;
                } else {
                    const std::size_t v0 = k;
                    while (k < tagText.size() && !IsSpace(tagText[k])) { ++k; }
                    value = Decode(tagText.substr(v0, k - v0));
                }
            }
            if (name.empty()) { continue; }
            Node& node = doc[id];
            node.attributes.emplace_back(name, value); // attribute selectors ([attr], [attr=value]) read these
            if (name == "id") { node.id = value; }
            else if (name == "class") {
                std::size_t p = 0;
                while (p < value.size()) {
                    while (p < value.size() && IsSpace(value[p])) { ++p; }
                    std::size_t q = p;
                    while (q < value.size() && !IsSpace(value[q])) { ++q; }
                    if (q > p) { node.classes.emplace_back(value.substr(p, q - p)); }
                    p = q;
                }
            }
            else if (name == "style") { node.inlineStyle = value; }
            else if (name == "action" || name == "data-action" || name == "onclick") { node.action = value; node.focusable = true; }
            else if (name == "tabindex") { node.focusable = value != "-1"; }
            else if (name == "setting") { node.setting = value; node.focusable = true; }
            else if (name == "src") { node.src = value; }
            else if (name == "l10n" || name == "data-l10n-id") { node.l10n = value; }
            else if (node.edit && name == "value") { node.edit->SetText(value); }
            else if (node.edit && name == "placeholder") { node.placeholder = value; }
            else if (node.edit && name == "maxlength") { node.edit->maxLength = std::size_t(std::max(0, std::atoi(value.c_str()))); }
            else if (node.edit && name == "type") {
                if (value == "checkbox" || value == "radio" || value == "range" || value == "button" || value == "submit") { node.edit.reset(); } // a toggle / slider: see setting="..." (UiModule)
                else { node.edit->password = value == "password"; }
            }
            else if (node.edit && name == "rows") { node.rows = std::clamp(std::atoi(value.c_str()), 1, 100); }
        }
        if (doc.StandardsMode() && (tag == "textarea" || tag == "title") && !selfClosing) { // RCDATA: text up to the end tag, no markup inside
            const std::string endTag = "</" + tag;
            std::size_t end = i;
            while ((end = html.find('<', end)) != std::string_view::npos && AsciiLower(html.substr(end, endTag.size())) != endTag) { ++end; }
            const std::size_t stop = end == std::string_view::npos ? html.size() : end;
            if (stop > i) { doc.Add(id, "#text", Decode(html.substr(i, stop - i))); }
            countLines(i, stop);
            const std::size_t close = stop < html.size() ? html.find('>', stop) : std::string_view::npos;
            i = close == std::string_view::npos ? html.size() : close + 1;
            continue;
        }
        if (tag == "link") { // <link rel="stylesheet" href="x.css">: through the document's sheet loader
            std::string rel, href;
            for (const auto& [a, v] : doc[id].attributes) { if (a == "rel") { rel = v; } else if (a == "href") { href = v; } }
            if (rel.find("stylesheet") != std::string::npos && !href.empty() && !doc.ImportStyleSheet(href)) { fail("cannot load stylesheet '" + href + "'"); }
        }
        if (!selfClosing && !IsVoid(tag)) { open.push_back(id); }
    }
    if (open.size() > 1 && !doc.StandardsMode()) { fail("<" + doc[open.back()].tag + "> is never closed"); } // (standards: closed at the end, as browsers do)
    for (std::size_t n = 0; n < doc.Size(); ++n) {
        Node& node = doc[NodeId(n)];
        if (node.tag == "#text") { continue; }
        if (doc.StandardsMode() && node.edit) { // <textarea>text</textarea>: its text node becomes the value
            for (NodeId k : node.children) { if (doc[k].tag == "#text") { node.text += doc[k].text, doc[k].text.clear(); } }
            while (!node.text.empty() && (node.text.front() == '\n' || node.text.front() == '\r')) { node.text.erase(0, 1); } // (a leading newline is dropped, as in HTML)
        }
        TrimEnd(node.text);
        if (node.edit && !node.text.empty()) { node.edit->SetText(std::move(node.text)), node.text.clear(); } // <textarea>text</textarea>
    }
    return result;
}

const char* const kDefaultSettingsCss = R"(
  .settings          { width: 900px; max-height: 1000px; overflow: auto; padding: 40px; gap: 14px; background: #1b2530; border: 3px solid #3a4b5c; border-radius: 20px; align-self: center }
  root               { justify-content: center; align-items: center; background: rgba(0, 0, 0, 0.6) }
  h1                 { text-align: center; color: #ffd166; font-size: 56px }
  .settings-category { color: #8fb3d1; font-size: 30px; margin-top: 10px }
  .setting-row       { flex-direction: row; align-items: center; gap: 20px }
  .setting-label     { flex: 1; color: #d8e2ec; font-size: 28px }
  .setting-value     { width: 300px; background: #2b3d4f; color: white; font-size: 28px; padding: 8px 12px; border: 3px solid #2b3d4f; border-radius: 10px }
  .setting-value:hover { background: #36506a }
  .setting-value:focus { border: 3px solid #ffd166 }
  .settings-note     { color: #ffb27a; font-size: 22px; text-align: center }
  .settings-back     { margin-top: 12px; background: #2b3d4f; border: 3px solid #2b3d4f; border-radius: 10px; font-size: 30px }
  .settings-back:focus { border: 3px solid #ffd166 }
  .controls          { width: 1100px }
  .binding-value     { width: 240px }
  .binding-reset     { background: #3a2f2f; color: #ffb27a; font-size: 22px; padding: 8px 14px; border: 3px solid #3a2f2f; border-radius: 10px }
  .binding-reset:hover { background: #4d3a3a }
  .binding-reset:focus { border: 3px solid #ffd166 }
)";

void BuildControlsScreen(Document& doc, const IInput& input, const std::vector<std::string>& hidePrefixes, NodeId parent, const Localisation* loc) {
    auto text = [&](NodeId n, const char* id) {
        if (loc && loc->Has(id)) { doc[n].l10n = id; }
    };
    const NodeId panel = doc.Add(parent, "div");
    doc[panel].classes = {"settings", "controls"};
    text(doc.Add(panel, "h1", "Controls"), "controls-title");
    for (const std::string& name : input.ActionNames()) {
        if (std::any_of(hidePrefixes.begin(), hidePrefixes.end(), [&](const std::string& p) { return name.starts_with(p); })) { continue; }
        const NodeId row = doc.Add(panel, "div");
        doc[row].classes = {"setting-row"};
        const std::size_t dot = name.rfind('.');
        const NodeId label = doc.Add(row, "p", dot == std::string::npos ? name : name.substr(dot + 1)); // "Turbo.Boost" -> "Boost"
        doc[label].classes = {"setting-label"};
        std::string id = "controls-action-" + name;
        for (char& c : id) { if (c == '.') { c = '-'; } }
        if (loc && loc->Has(id)) { doc[label].l10n = id; }
        for (int slot = 0; slot < 2; ++slot) {
            const NodeId value = doc.Add(row, "button");
            doc[value].classes = {"setting-value", "binding-value"};
            doc[value].binding = name + "#" + std::to_string(slot); // UiModule fills in the text
        }
        const NodeId reset = doc.Add(row, "button", "Reset");
        doc[reset].classes = {"binding-reset"};
        doc[reset].binding = name + "#reset";
        text(reset, "controls-reset");
    }
    const NodeId note = doc.Add(panel, "p");
    doc[note].classes = {"settings-note"};
    doc[note].id = "controls-note";
    const NodeId all = doc.Add(panel, "button", "Reset all");
    doc[all].classes = {"binding-reset"};
    doc[all].binding = "*#reset";
    text(all, "controls-reset-all");
    const NodeId back = doc.Add(panel, "button", "Back");
    doc[back].classes = {"settings-back"};
    doc[back].action = "back";
    text(back, "settings-back");
}

void BuildSettingsScreen(Document& doc, const Settings& settings, const std::vector<std::string>& categories, NodeId parent,
                         const Localisation* loc) {
    auto translate = [&](NodeId n, std::string id) {
        for (char& c : id) { if (c == '.') { c = '-'; } }
        if (loc && loc->Has(id)) { doc[n].l10n = id; }
    };
    const NodeId panel = doc.Add(parent, "div");
    doc[panel].classes = {"settings"};
    translate(doc.Add(panel, "h1", "Settings"), "settings-title");
    std::vector<std::string> order = categories;
    if (order.empty()) { // every category, in the order settings were defined
        for (const SettingInfo* info : settings.All()) {
            if (std::find(order.begin(), order.end(), info->category) == order.end()) { order.push_back(info->category); }
        }
    }
    for (const std::string& category : order) {
        const auto list = settings.InCategory(category);
        if (list.empty()) { continue; }
        const NodeId heading = doc.Add(panel, "h3", category.empty() ? std::string("General") : category);
        doc[heading].classes = {"settings-category"};
        translate(heading, "settings-category-" + category);
        for (const SettingInfo* info : list) {
            const NodeId row = doc.Add(panel, "div");
            doc[row].classes = {"setting-row"};
            const NodeId label = doc.Add(row, "p", info->label.empty() ? info->key : info->label);
            doc[label].classes = {"setting-label"};
            translate(label, "settings-" + info->key);
            const NodeId value = doc.Add(row, "button", settings.Describe(info->key));
            doc[value].classes = {"setting-value"};
            doc[value].setting = info->key;
        }
    }
    const NodeId note = doc.Add(panel, "p");
    doc[note].classes = {"settings-note"};
    doc[note].id = "settings-note";
    const NodeId back = doc.Add(panel, "button", "Back");
    doc[back].classes = {"settings-back"};
    doc[back].action = "back";
    translate(back, "settings-back");
}

const char* const kDefaultLoadingCss = R"css(
.loading { position: absolute; left: 0; top: 0; right: 0; bottom: 0; z-index: 100; background: #0b0d12; justify-content: center; align-items: center; gap: 28px; }
.loading-title { font-size: 56px; color: #e8ecf4; letter-spacing: 2px; }
.loading-track { width: 60%; height: 14px; background: rgba(255, 255, 255, 0.12); border-radius: 7px; overflow: hidden; align-items: start; }
.loading-fill { height: 14px; width: 0%; background: linear-gradient(to right, #3b82f6, #22d3ee); border-radius: 7px; }
.loading-text { font-size: 26px; color: #8a93a6; }
)css";

LoadingScreen BuildLoadingScreen(Document& doc, std::string_view title, NodeId parent) {
    LoadingScreen s;
    s.root = doc.Add(parent, "div");
    doc[s.root].classes = {"loading"};
    const NodeId t = doc.Add(s.root, "div", std::string(title));
    doc[t].classes = {"loading-title"};
    const NodeId track = doc.Add(s.root, "div");
    doc[track].classes = {"loading-track"};
    s.fill = doc.Add(track, "div");
    doc[s.fill].classes = {"loading-fill"};
    s.text = doc.Add(s.root, "div");
    doc[s.text].classes = {"loading-text"};
    return s;
}

void SetLoadingProgress(Document& doc, const LoadingScreen& s, float progress, std::string_view text) {
    if (s.root == kNoNode) { return; }
    progress = std::clamp(progress, 0.0f, 1.0f);
    // the bar never moves backwards (a new batch of assets would otherwise make it jump back)
    float shown = 0;
    if (const std::size_t at = doc[s.fill].inlineStyle.find("width:"); at != std::string::npos) { shown = std::strtof(doc[s.fill].inlineStyle.c_str() + at + 6, nullptr) / 100; }
    doc[s.fill].inlineStyle = "width: " + std::to_string(std::max(shown, progress) * 100) + "%";
    doc[s.text].text = std::string(text);
    doc[s.root].inlineStyle.clear(); // visible
}

void HideLoadingScreen(Document& doc, const LoadingScreen& s) {
    if (s.root != kNoNode) { doc[s.root].inlineStyle = "display: none"; }
}

} // namespace macro::ui
