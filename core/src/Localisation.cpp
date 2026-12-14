#include "macro/core/Localisation.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include "macro/core/FileSystem.hpp"

namespace macro {

// ------------------------------------------------------------------------------------------------- plural rules

namespace {

std::string_view BaseLanguage(std::string_view tag) {
    const std::size_t dash = tag.find_first_of("-_");
    return dash == std::string_view::npos ? tag : tag.substr(0, dash);
}

bool In(std::string_view lang, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), lang) != list.end();
}

} // namespace

std::string_view PluralCategory(std::string_view language, double n) {
    const std::string_view lang = BaseLanguage(language);
    n = std::fabs(n);
    const bool whole = n == std::floor(n);
    const long long i = static_cast<long long>(std::floor(n));
    const int v = whole ? 0 : 1; // visible fraction digits (only "none" vs "some" matters for these rules)
    const long long i10 = i % 10, i100 = i % 100;
    if (In(lang, {"ja", "zh", "ko", "th", "vi", "id", "ms", "lo", "my"})) { return "other"; }
    if (In(lang, {"fr", "pt"})) { return (i == 0 || i == 1) ? "one" : "other"; }
    if (In(lang, {"ru", "uk", "be"})) {
        if (v != 0) { return "other"; }
        if (i10 == 1 && i100 != 11) { return "one"; }
        if (i10 >= 2 && i10 <= 4 && (i100 < 12 || i100 > 14)) { return "few"; }
        return "many";
    }
    if (lang == "pl") {
        if (v != 0) { return "other"; }
        if (i == 1) { return "one"; }
        if (i10 >= 2 && i10 <= 4 && (i100 < 12 || i100 > 14)) { return "few"; }
        return "many";
    }
    if (In(lang, {"cs", "sk"})) {
        if (v != 0) { return "many"; }
        if (i == 1) { return "one"; }
        if (i >= 2 && i <= 4) { return "few"; }
        return "other";
    }
    if (lang == "ar") {
        if (!whole) { return "other"; }
        if (i == 0) { return "zero"; }
        if (i == 1) { return "one"; }
        if (i == 2) { return "two"; }
        if (i100 >= 3 && i100 <= 10) { return "few"; }
        if (i100 >= 11 && i100 <= 99) { return "many"; }
        return "other";
    }
    return (i == 1 && v == 0) ? "one" : "other"; // English and the other Germanic / most European languages
}

// ------------------------------------------------------------------------------------------------- syntax tree

namespace {

struct Pattern;

struct Expr {
    enum class Kind : std::uint8_t { Var, Message, Term, String, Number, Function, Select, Placeable } kind = Kind::String;
    std::string name, attribute, text; ///< id / function name, .attribute, literal text
    double number = 0;
    std::vector<Expr> children;        ///< Function: positional args; Select: [0] = selector; Placeable: [0] = inner
    std::vector<std::pair<std::string, std::string>> options; ///< Function named arguments (literals)
    struct Variant {
        std::string key;   ///< identifier, or the number's text
        bool numeric = false;
        double number = 0;
        bool isDefault = false;
        std::shared_ptr<Pattern> value;
    };
    std::vector<Variant> variants;
};

struct Element {
    std::string text; ///< text, when !placeable
    bool placeable = false;
    Expr expr;
};

struct Pattern {
    std::vector<Element> elements;
};

struct Entry {
    Pattern value;
    bool hasValue = false;
    std::map<std::string, Pattern, std::less<>> attributes;
};

} // namespace

struct Localisation::Bundle {
    std::string language;
    std::map<std::string, Entry, std::less<>> messages, terms;
};

// ------------------------------------------------------------------------------------------------- parser

namespace {

bool IsIdStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool IsIdChar(char c) { return IsIdStart(c) || (c >= '0' && c <= '9') || c == '_' || c == '-'; }

class Parser {
public:
    Parser(std::string_view text, Localisation::Bundle& bundle, std::vector<std::string>& errors) : s(text), b(bundle), errors(errors) {}

    void Run() {
        while (p < s.size()) {
            const std::size_t lineStart = p;
            const char c = s[p];
            if (c == '\n' || c == '\r') { ++p; continue; }
            if (c == '#') { SkipLine(); continue; }
            const bool term = c == '-';
            if (term || IsIdStart(c)) {
                if (!ParseEntry(term)) { p = lineStart, SkipLine(), SkipJunk(); }
                continue;
            }
            Error("expected a message, a term or a comment");
            SkipLine();
            SkipJunk();
        }
    }

private:
    std::string_view s;
    std::size_t p = 0;
    Localisation::Bundle& b;
    std::vector<std::string>& errors;

    int Line(std::size_t at) const { return 1 + int(std::count(s.begin(), s.begin() + std::ptrdiff_t(std::min(at, s.size())), '\n')); }
    int m_depth = 0;
    void Error(const std::string& what) { errors.push_back("line " + std::to_string(Line(p)) + ": " + what); }
    void SkipLine() {
        while (p < s.size() && s[p] != '\n') { ++p; }
        if (p < s.size()) { ++p; }
    }
    /// After a bad entry: skip to the next line that starts an entry or a comment (Fluent's "junk").
    void SkipJunk() {
        while (p < s.size() && !(IsIdStart(s[p]) || s[p] == '-' || s[p] == '#')) { SkipLine(); }
    }
    void Blank() { // spaces and newlines
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) { ++p; }
    }
    void BlankInline() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) { ++p; }
    }
    std::string Identifier() {
        const std::size_t start = p;
        if (p < s.size() && IsIdStart(s[p])) {
            ++p;
            while (p < s.size() && IsIdChar(s[p])) { ++p; }
        }
        return std::string(s.substr(start, p - start));
    }

    bool ParseEntry(bool term) {
        if (term) { ++p; }
        const std::string id = Identifier();
        if (id.empty()) { Error("expected an identifier"); return false; }
        BlankInline();
        if (p >= s.size() || s[p] != '=') { Error("expected '=' after '" + std::string(term ? "-" : "") + id + "'"); return false; }
        ++p;
        BlankInline();
        Entry e;
        if (!ParsePattern(e.value)) { return false; }
        e.hasValue = !e.value.elements.empty();
        // attributes: newline, indent, '.' name '=' pattern
        while (true) {
            std::size_t q = p;
            while (q < s.size() && (s[q] == '\n' || s[q] == '\r')) { ++q; }
            const std::size_t indentStart = q;
            while (q < s.size() && (s[q] == ' ' || s[q] == '\t')) { ++q; }
            if (q == indentStart || q >= s.size() || s[q] != '.') { break; }
            p = q + 1;
            const std::string attr = Identifier();
            BlankInline();
            if (attr.empty() || p >= s.size() || s[p] != '=') { Error("expected '.name =' for an attribute of '" + id + "'"); return false; }
            ++p;
            BlankInline();
            Pattern value;
            if (!ParsePattern(value)) { return false; }
            e.attributes[attr] = std::move(value);
        }
        if (!e.hasValue && e.attributes.empty()) { Error("'" + id + "' has no value"); return false; }
        if (term && !e.hasValue) { Error("term '-" + id + "' needs a value"); return false; }
        (term ? b.terms : b.messages)[id] = std::move(e);
        return true;
    }

    /// Text and placeables until the end of the value: a line break not followed by an indented continuation
    /// (a continuation line may not start with '[', '*', '.' or '}' - those belong to the surrounding syntax).
    bool ParsePattern(Pattern& out) {
        std::string text;
        bool first = true;
        auto flush = [&] {
            if (!text.empty()) { out.elements.push_back({std::move(text), false, {}}); text.clear(); }
        };
        while (p < s.size()) {
            const char c = s[p];
            if (c == '\r') { ++p; continue; }
            if (c == '\n') {
                std::size_t q = p + 1;
                const std::size_t indentStart = q;
                while (q < s.size() && (s[q] == ' ' || s[q] == '\t')) { ++q; }
                const bool indented = q > indentStart;
                if (!indented || q >= s.size() || s[q] == '\n' || s[q] == '\r' || s[q] == '[' || s[q] == '*' || s[q] == '.' || s[q] == '}') { break; }
                if (!(first && text.empty() && out.elements.empty())) { text += '\n'; } // "id =\n    value": no leading newline
                p = q;
                first = false;
                continue;
            }
            if (c == '{') {
                flush();
                Expr e;
                if (!ParsePlaceable(e)) { return false; }
                out.elements.push_back({{}, true, std::move(e)});
                first = false;
                continue;
            }
            if (c == '}') { Error("unbalanced '}' (write { \"}\" } for the character)"); return false; }
            text += c;
            ++p;
            first = false;
        }
        // trailing spaces of the value are not part of it
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) { text.pop_back(); }
        flush();
        return true;
    }

    bool ParsePlaceable(Expr& out) { // at '{'
        // Every recursion (patterns, selectors, arguments) passes through here: cap the nesting so a hostile
        // .ftl cannot overflow the stack (the evaluator is capped separately).
        struct Depth {
            int& d;
            explicit Depth(int& v) : d(++v) {}
            ~Depth() { --d; }
        } depth(m_depth);
        if (m_depth > 32) { Error("placeables nested too deeply"); return false; }
        ++p;
        Blank();
        Expr inner;
        if (!ParseInline(inner)) { return false; }
        Blank();
        if (p + 1 < s.size() && s[p] == '-' && s[p + 1] == '>') {
            p += 2;
            Expr select;
            select.kind = Expr::Kind::Select;
            select.children.push_back(std::move(inner));
            if (!ParseVariants(select)) { return false; }
            out = std::move(select);
        } else {
            out = std::move(inner);
        }
        Blank();
        if (p >= s.size() || s[p] != '}') { Error("expected '}'"); return false; }
        ++p;
        return true;
    }

    bool ParseVariants(Expr& select) {
        int defaults = 0;
        while (true) {
            Blank();
            if (p >= s.size()) { Error("unterminated select expression"); return false; }
            if (s[p] == '}') { break; }
            Expr::Variant v;
            if (s[p] == '*') { v.isDefault = true, ++defaults, ++p; }
            if (p >= s.size() || s[p] != '[') { Error("expected '[key]' in a select expression"); return false; }
            ++p;
            BlankInline();
            const std::size_t keyStart = p;
            while (p < s.size() && s[p] != ']' && s[p] != '\n') { ++p; }
            if (p >= s.size() || s[p] != ']') { Error("expected ']'"); return false; }
            std::string_view key = s.substr(keyStart, p - keyStart);
            while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) { key.remove_suffix(1); }
            ++p;
            v.key = std::string(key);
            double number = 0;
            const auto [end, ec] = std::from_chars(key.data(), key.data() + key.size(), number);
            v.numeric = ec == std::errc() && end == key.data() + key.size();
            v.number = number;
            BlankInline();
            v.value = std::make_shared<Pattern>();
            if (!ParsePattern(*v.value)) { return false; }
            select.variants.push_back(std::move(v));
        }
        if (defaults != 1) { Error("a select expression needs exactly one default variant (*[...])"); return false; }
        return true;
    }

    bool ParseInline(Expr& out) {
        if (p >= s.size()) { Error("unexpected end in a placeable"); return false; }
        const char c = s[p];
        if (c == '"') {
            ++p;
            out.kind = Expr::Kind::String;
            while (p < s.size() && s[p] != '"' && s[p] != '\n') {
                if (s[p] == '\\' && p + 1 < s.size()) {
                    const char n = s[p + 1];
                    if (n == '"' || n == '\\') { out.text += n, p += 2; continue; }
                    if ((n == 'u' && p + 5 < s.size()) || (n == 'U' && p + 7 < s.size())) {
                        const std::size_t digits = n == 'u' ? 4 : 6;
                        unsigned cp = 0;
                        const auto [e, ec] = std::from_chars(s.data() + p + 2, s.data() + p + 2 + digits, cp, 16);
                        if (ec != std::errc() || e != s.data() + p + 2 + digits || cp > 0x10FFFF) { Error("bad \\u escape"); return false; }
                        if (cp < 0x80) { out.text += char(cp); }
                        else if (cp < 0x800) { out.text += char(0xC0 | (cp >> 6)), out.text += char(0x80 | (cp & 0x3F)); }
                        else if (cp < 0x10000) { out.text += char(0xE0 | (cp >> 12)), out.text += char(0x80 | ((cp >> 6) & 0x3F)), out.text += char(0x80 | (cp & 0x3F)); }
                        else { out.text += char(0xF0 | (cp >> 18)), out.text += char(0x80 | ((cp >> 12) & 0x3F)), out.text += char(0x80 | ((cp >> 6) & 0x3F)), out.text += char(0x80 | (cp & 0x3F)); }
                        p += 2 + digits;
                        continue;
                    }
                    Error("unknown escape in a string literal");
                    return false;
                }
                out.text += s[p++];
            }
            if (p >= s.size() || s[p] != '"') { Error("unterminated string literal"); return false; }
            ++p;
            return true;
        }
        if (c == '-' && p + 1 < s.size() && (s[p + 1] >= '0' && s[p + 1] <= '9')) { return ParseNumber(out); }
        if (c >= '0' && c <= '9') { return ParseNumber(out); }
        if (c == '$') {
            ++p;
            out.kind = Expr::Kind::Var;
            out.name = Identifier();
            if (out.name.empty()) { Error("expected a variable name after '$'"); return false; }
            return true;
        }
        if (c == '{') {
            out.kind = Expr::Kind::Placeable;
            out.children.emplace_back();
            return ParsePlaceable(out.children.back());
        }
        const bool term = c == '-';
        if (term) { ++p; }
        const std::string id = Identifier();
        if (id.empty()) { Error("expected an expression in '{ }'"); return false; }
        if (!term && p < s.size() && s[p] == '(') { // function call
            ++p;
            out.kind = Expr::Kind::Function;
            out.name = id;
            while (true) {
                Blank();
                if (p < s.size() && s[p] == ')') { ++p; break; }
                const std::size_t save = p;
                const std::string named = IsIdStart(s[p]) ? Identifier() : std::string{};
                Blank();
                if (!named.empty() && p < s.size() && s[p] == ':') {
                    ++p;
                    Blank();
                    Expr value;
                    if (!ParseInline(value) || (value.kind != Expr::Kind::Number && value.kind != Expr::Kind::String)) { Error("named arguments take a literal"); return false; }
                    out.options.emplace_back(named, value.kind == Expr::Kind::Number ? value.text : value.text);
                } else {
                    p = save;
                    Expr arg;
                    if (!ParseInline(arg)) { return false; }
                    out.children.push_back(std::move(arg));
                }
                Blank();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ')') { ++p; break; }
                Error("expected ',' or ')' in a function call");
                return false;
            }
            return true;
        }
        out.kind = term ? Expr::Kind::Term : Expr::Kind::Message;
        out.name = id;
        if (p < s.size() && s[p] == '.') {
            ++p;
            out.attribute = Identifier();
        }
        return true;
    }

    bool ParseNumber(Expr& out) {
        const std::size_t start = p;
        if (s[p] == '-') { ++p; }
        while (p < s.size() && ((s[p] >= '0' && s[p] <= '9') || s[p] == '.')) { ++p; }
        out.kind = Expr::Kind::Number;
        out.text = std::string(s.substr(start, p - start));
        const auto [e, ec] = std::from_chars(out.text.data(), out.text.data() + out.text.size(), out.number);
        if (ec != std::errc() || e != out.text.data() + out.text.size()) { Error("bad number literal"); return false; }
        return true;
    }
};

// ------------------------------------------------------------------------------------------------- formatting

/// A resolved value: a number (with formatting options) or text.
struct Value {
    bool isNumber = false;
    double number = 0;
    int minFraction = 0, maxFraction = 3;
    std::string text;
};

char DecimalSeparator(std::string_view language) {
    return In(BaseLanguage(language), {"de", "fr", "es", "it", "nl", "pt", "ru", "uk", "pl", "sv", "da", "fi", "nb", "no", "cs", "sk", "tr", "el", "id"}) ? ','
                                                                                                                                                         : '.';
}

std::string FormatNumber(const Value& v, std::string_view language) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(v.maxFraction, 0, 12), v.number);
    std::string out = buf;
    if (const std::size_t dot = out.find('.'); dot != std::string::npos) {
        std::size_t keep = out.size();
        while (keep > dot + 1 + std::size_t(v.minFraction) && out[keep - 1] == '0') { --keep; }
        if (keep == dot + 1) { keep = dot; } // no fraction left
        out.resize(keep);
        if (keep > dot) { out[dot] = DecimalSeparator(language); }
    }
    if (out == "-0") { out = "0"; }
    return out;
}

class Formatter {
public:
    Formatter(const std::vector<const Localisation::Bundle*>& chain, const std::vector<LocArg>& args) : chain(chain), args(args) {}

    std::string Pattern(const ::macro::Pattern& pat, int depth) {
        std::string out;
        for (const Element& e : pat.elements) {
            if (!e.placeable) { out += e.text; continue; }
            const Value v = Eval(e.expr, depth);
            out += v.isNumber ? FormatNumber(v, Language()) : v.text;
        }
        return out;
    }

    const Entry* FindEntry(bool term, std::string_view id) const {
        for (const Localisation::Bundle* b : chain) {
            const auto& map = term ? b->terms : b->messages;
            if (const auto it = map.find(id); it != map.end()) {
                current = b;
                return &it->second;
            }
        }
        return nullptr;
    }

    std::string_view Language() const { return current ? std::string_view(current->language) : std::string_view("en"); }

private:
    const std::vector<const Localisation::Bundle*>& chain;
    const std::vector<LocArg>& args;
    mutable const Localisation::Bundle* current = nullptr;

    Value Eval(const Expr& e, int depth) {
        Value v;
        if (depth > 16) { v.text = "{...}"; return v; } // a reference loop
        switch (e.kind) {
            case Expr::Kind::String: v.text = e.text; break;
            case Expr::Kind::Number: v.isNumber = true, v.number = e.number; v.minFraction = int(e.text.find('.') == std::string::npos ? 0 : e.text.size() - e.text.find('.') - 1); break;
            case Expr::Kind::Var: {
                const auto it = std::find_if(args.begin(), args.end(), [&](const LocArg& a) { return a.name == e.name; });
                if (it == args.end()) { v.text = "{$" + e.name + "}"; break; }
                if (const double* d = std::get_if<double>(&it->value)) { v.isNumber = true, v.number = *d; }
                else { v.text = std::get<std::string>(it->value); }
                break;
            }
            case Expr::Kind::Message:
            case Expr::Kind::Term: {
                const bool term = e.kind == Expr::Kind::Term;
                const Localisation::Bundle* saved = current;
                const Entry* entry = FindEntry(term, e.name);
                const ::macro::Pattern* pat = nullptr;
                if (entry) {
                    if (e.attribute.empty()) { pat = entry->hasValue ? &entry->value : nullptr; }
                    else if (const auto a = entry->attributes.find(e.attribute); a != entry->attributes.end()) { pat = &a->second; }
                }
                v.text = pat ? Pattern(*pat, depth + 1) : "{" + std::string(term ? "-" : "") + e.name + (e.attribute.empty() ? "" : "." + e.attribute) + "}";
                current = saved;
                break;
            }
            case Expr::Kind::Placeable: v = Eval(e.children[0], depth + 1); break;
            case Expr::Kind::Function: {
                if (e.name == "NUMBER" && !e.children.empty()) {
                    v = Eval(e.children[0], depth + 1);
                    if (!v.isNumber) { // a text that holds a number
                        double d = 0;
                        const auto [end, ec] = std::from_chars(v.text.data(), v.text.data() + v.text.size(), d);
                        if (ec == std::errc() && end == v.text.data() + v.text.size()) { v.isNumber = true, v.number = d; }
                    }
                    for (const auto& [name, value] : e.options) {
                        int n = 0;
                        std::from_chars(value.data(), value.data() + value.size(), n);
                        if (name == "minimumFractionDigits") { v.minFraction = std::clamp(n, 0, 12), v.maxFraction = std::max(v.maxFraction, v.minFraction); }
                        if (name == "maximumFractionDigits") { v.maxFraction = std::clamp(n, 0, 12), v.minFraction = std::min(v.minFraction, v.maxFraction); }
                    }
                } else {
                    v.text = "{" + e.name + "()}"; // unknown function
                }
                break;
            }
            case Expr::Kind::Select: {
                const Value sel = Eval(e.children[0], depth + 1);
                const Expr::Variant* chosen = nullptr;
                if (sel.isNumber) {
                    for (const auto& var : e.variants) {
                        if (var.numeric && var.number == sel.number) { chosen = &var; break; }
                    }
                    if (!chosen) {
                        // plural category of the number as it is shown (1.0 with minimumFractionDigits is not "one")
                        const double shown = sel.minFraction > 0 && sel.number == std::floor(sel.number) ? sel.number + 0.5 : sel.number;
                        const std::string_view category = PluralCategory(Language(), sel.minFraction > 0 ? shown : sel.number);
                        for (const auto& var : e.variants) {
                            if (!var.numeric && var.key == category) { chosen = &var; break; }
                        }
                    }
                } else {
                    for (const auto& var : e.variants) {
                        if (!var.numeric && var.key == sel.text) { chosen = &var; break; }
                    }
                }
                if (!chosen) {
                    for (const auto& var : e.variants) {
                        if (var.isDefault) { chosen = &var; break; }
                    }
                }
                v.text = chosen ? Pattern(*chosen->value, depth + 1) : std::string{};
                break;
            }
        }
        return v;
    }
};

} // namespace

// ------------------------------------------------------------------------------------------------- Localisation

Localisation::Localisation() = default;
Localisation::~Localisation() = default;
Localisation::Localisation(Localisation&&) noexcept = default;
Localisation& Localisation::operator=(Localisation&&) noexcept = default;

std::vector<std::string> Localisation::Add(std::string_view language, std::string_view fluent) {
    auto& bundle = m_bundles[std::string(language)];
    if (!bundle) {
        bundle = std::make_unique<Bundle>();
        bundle->language = std::string(language);
    }
    std::vector<std::string> errors;
    Parser(fluent, *bundle, errors).Run();
    return errors;
}

std::vector<std::string> Localisation::LoadFolder(VirtualFileSystem& files, std::string_view folderUri) {
    // Mount listings are paths from the mount root: one level ("locale/en") or every file below ("locale/en/a.ftl").
    std::vector<std::string> errors;
    const Uri root{folderUri};
    std::string base = root.Path();
    while (!base.empty() && base.back() == '/') { base.pop_back(); }
    const std::string prefix = base.empty() ? std::string{} : base + "/";
    auto load = [&](const std::string& rel) { // "en/a.ftl"
        const std::size_t slash = rel.find('/');
        if (slash == std::string::npos || !rel.ends_with(".ftl")) { return; }
        const std::string language = rel.substr(0, slash);
        if (const auto text = files.ReadText(Uri(root.Scheme() + "://" + prefix + rel))) {
            for (std::string& e : Add(language, *text)) { errors.push_back(rel + " " + e); }
        }
    };
    for (const std::string& entry : files.List(root)) {
        if (!entry.starts_with(prefix)) { continue; }
        const std::string rel = entry.substr(prefix.size());
        if (rel.find('/') != std::string::npos) { load(rel); continue; }
        for (const std::string& inner : files.List(Uri(root.Scheme() + "://" + prefix + rel))) { // a language folder
            if (inner.starts_with(prefix)) { load(inner.substr(prefix.size())); }
        }
    }
    return errors;
}

void Localisation::SetLanguage(std::string language) { m_language = std::move(language); }

std::vector<std::string> Localisation::Languages() const {
    std::vector<std::string> out;
    for (const auto& [name, bundle] : m_bundles) {
        if (!bundle->messages.empty()) { out.push_back(name); }
    }
    return out;
}

const Localisation::Bundle* Localisation::Find(std::string_view language) const {
    const auto it = m_bundles.find(language);
    return it == m_bundles.end() ? nullptr : it->second.get();
}


bool Localisation::Has(std::string_view id) const {
    const std::size_t dot = id.find('.');
    const std::string_view message = id.substr(0, dot);
    for (const std::string_view lang : {std::string_view(m_language), BaseLanguage(m_language), std::string_view(m_default)}) {
        if (const Bundle* b = Find(lang)) {
            if (const auto it = b->messages.find(message); it != b->messages.end()) {
                return dot == std::string_view::npos ? it->second.hasValue : it->second.attributes.count(std::string(id.substr(dot + 1))) > 0;
            }
        }
    }
    return false;
}

std::string Localisation::Format(std::string_view id, const std::vector<LocArg>& args) const {
    std::vector<const Bundle*> chain;
    for (const std::string_view lang : {std::string_view(m_language), BaseLanguage(m_language), std::string_view(m_default)}) {
        const Bundle* b = Find(lang);
        if (b && std::find(chain.begin(), chain.end(), b) == chain.end()) { chain.push_back(b); }
    }
    const std::size_t dot = id.find('.');
    const std::string_view message = id.substr(0, dot), attribute = dot == std::string_view::npos ? std::string_view{} : id.substr(dot + 1);
    Formatter f(chain, args);
    if (const Entry* e = f.FindEntry(false, message)) {
        if (attribute.empty() && e->hasValue) { return f.Pattern(e->value, 0); }
        if (!attribute.empty()) {
            if (const auto a = e->attributes.find(attribute); a != e->attributes.end()) { return f.Pattern(a->second, 0); }
        }
    }
    if (std::find(m_missing.begin(), m_missing.end(), id) == m_missing.end()) { m_missing.emplace_back(id); }
    return std::string(id);
}

} // namespace macro
