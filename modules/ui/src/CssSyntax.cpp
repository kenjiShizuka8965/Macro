// CSS Syntax Level 3: tokenizer (section 4) and parser (section 5). Works on UTF-8 bytes: every byte >= 0x80 is a
// "non-ASCII ident code point", which keeps multi-byte characters intact in names and strings.
#include "macro/ui/CssSyntax.hpp"

#include <cmath>
#include <cstdlib>

namespace macro::ui::css {

namespace {

// ---- tokenizer ---------------------------------------------------------------------------------------------------

bool IsDigit(int c) { return c >= '0' && c <= '9'; }
bool IsHex(int c) { return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool IsNameStart(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80 || c == '_'; }
bool IsName(int c) { return IsNameStart(c) || IsDigit(c) || c == '-'; }
bool IsWhitespace(int c) { return c == ' ' || c == '\t' || c == '\n'; }
bool IsNonPrintable(int c) { return (c >= 0 && c <= 8) || c == 0x0b || (c >= 0x0e && c <= 0x1f) || c == 0x7f; }

void AppendUtf8(std::string& out, std::uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFD; }
    if (cp < 0x80) { out += char(cp); }
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)), out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F)); }
    else { out += char(0xF0 | (cp >> 18)), out += char(0x80 | ((cp >> 12) & 0x3F)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F)); }
}

class Tokenizer {
public:
    explicit Tokenizer(std::string_view in) {
        // Preprocessing (3.3): CR LF, CR and FF become LF; NUL becomes U+FFFD.
        m_s.reserve(in.size());
        for (std::size_t i = 0; i < in.size(); ++i) {
            const char c = in[i];
            if (c == '\r') { m_s += '\n'; if (i + 1 < in.size() && in[i + 1] == '\n') { ++i; } }
            else if (c == '\f') { m_s += '\n'; }
            else if (c == '\0') { m_s += "\xEF\xBF\xBD"; }
            else { m_s += c; }
        }
    }
    std::vector<Token> Run() {
        std::vector<Token> out;
        for (;;) {
            Token t = Next();
            if (t.type == TokenType::EndOfFile) { break; }
            out.push_back(std::move(t));
        }
        return out;
    }

private:
    std::string m_s;
    std::size_t m_i = 0;

    int At(std::size_t k = 0) const { return m_i + k < m_s.size() ? static_cast<unsigned char>(m_s[m_i + k]) : -1; }
    static Token Simple(TokenType t) { Token r; r.type = t; return r; }

    // 4.3.8: do the two code points at k start a valid escape?
    bool ValidEscape(std::size_t k = 0) const { return At(k) == '\\' && At(k + 1) != '\n' && At(k + 1) != -1; }
    // 4.3.9: would the three code points at k start an ident sequence?
    bool StartsIdent(std::size_t k = 0) const {
        const int c = At(k);
        if (c == '-') { return IsNameStart(At(k + 1)) || At(k + 1) == '-' || ValidEscape(k + 1); }
        if (IsNameStart(c)) { return true; }
        return c == '\\' && ValidEscape(k);
    }
    // 4.3.10: would they start a number?
    bool StartsNumber(std::size_t k = 0) const {
        const int c = At(k);
        if (c == '+' || c == '-') { return IsDigit(At(k + 1)) || (At(k + 1) == '.' && IsDigit(At(k + 2))); }
        if (c == '.') { return IsDigit(At(k + 1)); }
        return IsDigit(c);
    }
    // 4.3.7: consume an escaped code point (the '\\' already consumed)
    void ConsumeEscape(std::string& out) {
        if (At() == -1) { AppendUtf8(out, 0xFFFD); return; }
        if (IsHex(At())) {
            std::uint32_t cp = 0;
            for (int n = 0; n < 6 && IsHex(At()); ++n) { cp = cp * 16 + std::uint32_t(std::strtol(std::string(1, char(At())).c_str(), nullptr, 16)), ++m_i; }
            if (IsWhitespace(At())) { ++m_i; }
            AppendUtf8(out, cp);
            return;
        }
        out += m_s[m_i++];
    }
    // 4.3.11: consume an ident sequence
    std::string ConsumeName() {
        std::string out;
        for (;;) {
            if (IsName(At())) { out += m_s[m_i++]; }
            else if (ValidEscape()) { ++m_i, ConsumeEscape(out); }
            else { return out; }
        }
    }
    // 4.3.12: consume a number
    void ConsumeNumber(Token& t) {
        std::string repr;
        bool integer = true;
        if (At() == '+' || At() == '-') { repr += m_s[m_i++]; }
        while (IsDigit(At())) { repr += m_s[m_i++]; }
        if (At() == '.' && IsDigit(At(1))) {
            repr += m_s[m_i++], integer = false;
            while (IsDigit(At())) { repr += m_s[m_i++]; }
        }
        if ((At() == 'e' || At() == 'E') && (IsDigit(At(1)) || ((At(1) == '+' || At(1) == '-') && IsDigit(At(2))))) {
            repr += m_s[m_i++], integer = false;
            if (At() == '+' || At() == '-') { repr += m_s[m_i++]; }
            while (IsDigit(At())) { repr += m_s[m_i++]; }
        }
        t.repr = repr, t.integer = integer, t.number = std::strtod(repr.c_str(), nullptr);
    }
    // 4.3.3: consume a numeric token
    Token ConsumeNumeric() {
        Token t;
        ConsumeNumber(t);
        if (StartsIdent()) { t.type = TokenType::Dimension, t.value = ConsumeName(); }
        else if (At() == '%') { ++m_i, t.type = TokenType::Percentage; }
        else { t.type = TokenType::Number; }
        return t;
    }
    // 4.3.5: consume a string token (the opening quote consumed)
    Token ConsumeString(int ending) {
        Token t;
        t.type = TokenType::String;
        for (;;) {
            const int c = At();
            if (c == -1) { return t; } // (parse error: EOF in a string - the string still counts)
            if (c == ending) { ++m_i; return t; }
            if (c == '\n') { t.type = TokenType::BadString; return t; } // (newline not consumed)
            if (c == '\\') {
                if (At(1) == -1) { ++m_i; continue; }
                if (At(1) == '\n') { m_i += 2; continue; } // an escaped newline continues the string
                ++m_i, ConsumeEscape(t.value);
                continue;
            }
            t.value += m_s[m_i++];
        }
    }
    // 4.3.14: consume the remnants of a bad url
    void ConsumeBadUrl() {
        for (;;) {
            const int c = At();
            if (c == -1) { return; }
            if (c == ')') { ++m_i; return; }
            if (ValidEscape()) { ++m_i; std::string skip; ConsumeEscape(skip); continue; }
            ++m_i;
        }
    }
    // 4.3.6: consume a url token ("url(" consumed, then whitespace)
    Token ConsumeUrl() {
        Token t;
        t.type = TokenType::Url;
        while (IsWhitespace(At())) { ++m_i; }
        for (;;) {
            const int c = At();
            if (c == ')') { ++m_i; return t; }
            if (c == -1) { return t; }
            if (IsWhitespace(c)) {
                while (IsWhitespace(At())) { ++m_i; }
                if (At() == ')') { ++m_i; return t; }
                if (At() == -1) { return t; }
                ConsumeBadUrl(), t.type = TokenType::BadUrl, t.value.clear();
                return t;
            }
            if (c == '"' || c == '\'' || c == '(' || IsNonPrintable(c)) { ConsumeBadUrl(), t.type = TokenType::BadUrl, t.value.clear(); return t; }
            if (c == '\\') {
                if (ValidEscape()) { ++m_i, ConsumeEscape(t.value); continue; }
                ConsumeBadUrl(), t.type = TokenType::BadUrl, t.value.clear();
                return t;
            }
            t.value += m_s[m_i++];
        }
    }
    // 4.3.4: consume an ident-like token
    Token ConsumeIdentLike() {
        std::string name = ConsumeName();
        auto lower = [](std::string s) { for (char& c : s) { if (c >= 'A' && c <= 'Z') { c = char(c - 'A' + 'a'); } } return s; };
        if (lower(name) == "url" && At() == '(') {
            ++m_i;
            while (IsWhitespace(At()) && IsWhitespace(At(1))) { ++m_i; }
            const int c = At(), d = At(1);
            if (c == '"' || c == '\'' || (IsWhitespace(c) && (d == '"' || d == '\''))) { // url("...") is a function
                Token t; t.type = TokenType::Function, t.value = name; return t;
            }
            return ConsumeUrl();
        }
        if (At() == '(') { ++m_i; Token t; t.type = TokenType::Function, t.value = name; return t; }
        Token t; t.type = TokenType::Ident, t.value = name; return t;
    }

    // 4.3.1: consume a token
    Token Next() {
        // comments (4.3.2)
        while (At() == '/' && At(1) == '*') {
            const std::size_t end = m_s.find("*/", m_i + 2);
            m_i = end == std::string::npos ? m_s.size() : end + 2;
        }
        const int c = At();
        if (c == -1) { return Simple(TokenType::EndOfFile); }
        if (IsWhitespace(c)) { while (IsWhitespace(At())) { ++m_i; } return Simple(TokenType::Whitespace); }
        if (c == '"' || c == '\'') { ++m_i; return ConsumeString(c); }
        if (c == '#') {
            if (IsName(At(1)) || ValidEscape(1)) {
                ++m_i;
                Token t; t.type = TokenType::Hash, t.hashId = StartsIdent(), t.value = ConsumeName();
                return t;
            }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = "#"; return t;
        }
        if (c == '(') { ++m_i; return Simple(TokenType::LeftParen); }
        if (c == ')') { ++m_i; return Simple(TokenType::RightParen); }
        if (c == '+' || c == '.') {
            if (StartsNumber()) { return ConsumeNumeric(); }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = std::string(1, char(c)); return t;
        }
        if (c == ',') { ++m_i; return Simple(TokenType::Comma); }
        if (c == '-') {
            if (StartsNumber()) { return ConsumeNumeric(); }
            if (At(1) == '-' && At(2) == '>') { m_i += 3; return Simple(TokenType::CDC); }
            if (StartsIdent()) { return ConsumeIdentLike(); }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = "-"; return t;
        }
        if (c == ':') { ++m_i; return Simple(TokenType::Colon); }
        if (c == ';') { ++m_i; return Simple(TokenType::Semicolon); }
        if (c == '<') {
            if (At(1) == '!' && At(2) == '-' && At(3) == '-') { m_i += 4; return Simple(TokenType::CDO); }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = "<"; return t;
        }
        if (c == '@') {
            if (StartsIdent(1)) { ++m_i; Token t; t.type = TokenType::AtKeyword, t.value = ConsumeName(); return t; }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = "@"; return t;
        }
        if (c == '[') { ++m_i; return Simple(TokenType::LeftSquare); }
        if (c == '\\') {
            if (ValidEscape()) { return ConsumeIdentLike(); }
            ++m_i; Token t; t.type = TokenType::Delim, t.value = "\\"; return t; // (parse error)
        }
        if (c == ']') { ++m_i; return Simple(TokenType::RightSquare); }
        if (c == '{') { ++m_i; return Simple(TokenType::LeftCurly); }
        if (c == '}') { ++m_i; return Simple(TokenType::RightCurly); }
        if (IsDigit(c)) { return ConsumeNumeric(); }
        if (IsNameStart(c)) { return ConsumeIdentLike(); }
        // any other code point: a delim (a whole UTF-8 sequence would be a name start, so this is ASCII)
        ++m_i; Token t; t.type = TokenType::Delim, t.value = std::string(1, char(c)); return t;
    }
};

// ---- parser ------------------------------------------------------------------------------------------------------

/// A stream of component values (5.3: the parser's input is tokens or already-parsed component values).
class Stream {
public:
    explicit Stream(std::vector<ComponentValue> values) : m_v(std::move(values)) {}
    bool Done() const { return m_i >= m_v.size(); }
    const ComponentValue& Peek() const { return m_v[m_i]; }
    ComponentValue Take() { return std::move(m_v[m_i++]); }
private:
    std::vector<ComponentValue> m_v;
    std::size_t m_i = 0;
};

/// Tokens -> component values (5.4.7-5.4.9: simple blocks and functions nest; a stray closing token stays a token).
class Builder {
public:
    explicit Builder(std::vector<Token> tokens) : m_t(std::move(tokens)) {}
    std::vector<ComponentValue> All() {
        std::vector<ComponentValue> out;
        while (m_i < m_t.size()) { out.push_back(Consume()); }
        return out;
    }
private:
    std::vector<Token> m_t;
    std::size_t m_i = 0;
    static TokenType Mirror(TokenType open) {
        return open == TokenType::LeftCurly ? TokenType::RightCurly : open == TokenType::LeftSquare ? TokenType::RightSquare : TokenType::RightParen;
    }
    ComponentValue Consume() {
        Token t = std::move(m_t[m_i++]);
        if (t.type == TokenType::LeftCurly || t.type == TokenType::LeftSquare || t.type == TokenType::LeftParen) {
            ComponentValue b;
            b.kind = ComponentValue::Kind::Block;
            b.open = t.type == TokenType::LeftCurly ? '{' : t.type == TokenType::LeftSquare ? '[' : '(';
            const TokenType close = Mirror(t.type);
            while (m_i < m_t.size()) { // (EOF: the block ends - parse error, kept)
                if (m_t[m_i].type == close) { ++m_i; break; }
                b.children.push_back(Consume());
            }
            return b;
        }
        if (t.type == TokenType::Function) {
            ComponentValue f;
            f.kind = ComponentValue::Kind::Function;
            f.name = t.value;
            while (m_i < m_t.size()) {
                if (m_t[m_i].type == TokenType::RightParen) { ++m_i; break; }
                f.children.push_back(Consume());
            }
            return f;
        }
        ComponentValue v;
        v.token = std::move(t);
        return v;
    }
};

std::vector<ComponentValue> Parse(std::string_view text) { return Builder(Tokenizer(text).Run()).All(); }

bool IsWs(const ComponentValue& v) { return v.Is(TokenType::Whitespace); }

/// 5.4.2: consume an at-rule (the at-keyword already taken).
Rule ConsumeAtRule(Stream& s, std::string name) {
    Rule r;
    r.at = true, r.name = std::move(name);
    while (!s.Done()) {
        const ComponentValue& v = s.Peek();
        if (v.Is(TokenType::Semicolon)) { s.Take(); break; }
        if (v.kind == ComponentValue::Kind::Block && v.open == '{') { r.hasBlock = true, r.block = s.Take().children; break; }
        r.prelude.push_back(s.Take());
    }
    r.prelude = Trimmed(r.prelude);
    return r;
}

/// 5.4.3: consume a qualified rule; false: EOF before its block (parse error, dropped).
bool ConsumeQualifiedRule(Stream& s, Rule& r) {
    while (!s.Done()) {
        const ComponentValue& v = s.Peek();
        if (v.kind == ComponentValue::Kind::Block && v.open == '{') {
            r.hasBlock = true, r.block = s.Take().children, r.prelude = Trimmed(r.prelude);
            return true;
        }
        r.prelude.push_back(s.Take());
    }
    return false;
}

/// 5.4.1: consume a list of rules (`top`: the top level of a style sheet, where <!-- and --> are skipped).
std::vector<Rule> ConsumeRules(Stream& s, bool top) {
    std::vector<Rule> rules;
    while (!s.Done()) {
        const ComponentValue& v = s.Peek();
        if (IsWs(v)) { s.Take(); continue; }
        if (v.Is(TokenType::CDO) || v.Is(TokenType::CDC)) {
            if (top) { s.Take(); continue; }
            Rule r;
            if (ConsumeQualifiedRule(s, r)) { rules.push_back(std::move(r)); }
            continue;
        }
        if (v.Is(TokenType::AtKeyword)) {
            std::string name = s.Take().token.value;
            rules.push_back(ConsumeAtRule(s, std::move(name)));
            continue;
        }
        Rule r;
        if (ConsumeQualifiedRule(s, r)) { rules.push_back(std::move(r)); }
    }
    return rules;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') { x = char(x - 'A' + 'a'); }
        if (y >= 'A' && y <= 'Z') { y = char(y - 'A' + 'a'); }
        if (x != y) { return false; }
    }
    return true;
}

/// 5.4.6: consume a declaration from `values` (one declaration's component values, up to its ';').
bool MakeDeclaration(std::vector<ComponentValue> values, Declaration& d) {
    std::size_t i = 0;
    while (i < values.size() && IsWs(values[i])) { ++i; }
    if (i >= values.size() || !values[i].Is(TokenType::Ident)) { return false; }
    d.name = values[i].token.value, ++i;
    while (i < values.size() && IsWs(values[i])) { ++i; }
    if (i >= values.size() || !values[i].Is(TokenType::Colon)) { return false; }
    ++i;
    std::vector<ComponentValue> value(std::make_move_iterator(values.begin() + std::ptrdiff_t(i)), std::make_move_iterator(values.end()));
    value = Trimmed(value);
    // the last two non-whitespace values are '!' and 'important' (ASCII case-insensitive): drop them
    std::size_t n = value.size();
    if (n >= 2 && value[n - 1].Is(TokenType::Ident) && EqualsIgnoreCase(value[n - 1].token.value, "important")) {
        std::size_t k = n - 1;
        while (k > 0 && IsWs(value[k - 1])) { --k; }
        if (k > 0 && value[k - 1].Is(TokenType::Delim) && value[k - 1].token.value == "!") {
            d.important = true;
            value.resize(k - 1);
            value = Trimmed(value);
        }
    }
    d.value = std::move(value);
    return true;
}

/// 5.4.5: consume a list of declarations.
std::vector<Declaration> ConsumeDeclarations(Stream& s) {
    std::vector<Declaration> out;
    while (!s.Done()) {
        const ComponentValue& v = s.Peek();
        if (IsWs(v) || v.Is(TokenType::Semicolon)) { s.Take(); continue; }
        if (v.Is(TokenType::AtKeyword)) { // an at-rule inside declarations: consumed and dropped (we know none)
            std::string name = s.Take().token.value;
            (void)ConsumeAtRule(s, std::move(name));
            continue;
        }
        std::vector<ComponentValue> decl;
        const bool ident = v.Is(TokenType::Ident);
        while (!s.Done() && !s.Peek().Is(TokenType::Semicolon)) { decl.push_back(s.Take()); }
        Declaration d;
        if (ident && MakeDeclaration(std::move(decl), d)) { out.push_back(std::move(d)); } // (else: parse error, skipped)
    }
    return out;
}

void AppendString(std::string& out, const std::string& v) {
    out += '"';
    for (char c : v) {
        if (c == '"' || c == '\\') { out += '\\', out += c; }
        else if (c == '\n') { out += "\\a "; }
        else { out += c; }
    }
    out += '"';
}

void SerializeTo(std::string& out, const ComponentValue& v);

void SerializeListTo(std::string& out, const std::vector<ComponentValue>& values) {
    bool space = false;
    for (const ComponentValue& v : values) {
        if (IsWs(v)) { space = true; continue; }
        if (space && !v.Is(TokenType::Comma) && !out.empty() && out.back() != ' ' && out.back() != '(' && out.back() != '[') { out += ' '; }
        else if (!space && !out.empty()) { // two tokens that would merge if written next to each other (a comment was between)
            const char last = out.back();
            const bool wordy = IsName(static_cast<unsigned char>(last));
            const bool startsWordy = v.kind == ComponentValue::Kind::Function || v.Is(TokenType::Ident) || v.Is(TokenType::Number) ||
                                     v.Is(TokenType::Dimension) || v.Is(TokenType::Percentage);
            if (wordy && startsWordy && (v.Is(TokenType::Ident) || v.kind == ComponentValue::Kind::Function)) { out += ' '; }
        }
        space = v.Is(TokenType::Comma); // (canonical: ", " - as browsers serialise "rgb(1, 2, 3)")
        SerializeTo(out, v);
    }
}

void SerializeTo(std::string& out, const ComponentValue& v) {
    if (v.kind == ComponentValue::Kind::Block) {
        const char close = v.open == '{' ? '}' : v.open == '[' ? ']' : ')';
        out += v.open;
        SerializeListTo(out, Trimmed(v.children));
        out += close;
        return;
    }
    if (v.kind == ComponentValue::Kind::Function) {
        out += v.name, out += '(';
        SerializeListTo(out, Trimmed(v.children));
        out += ')';
        return;
    }
    const Token& t = v.token;
    switch (t.type) {
        case TokenType::Ident: out += t.value; break;
        case TokenType::Function: out += t.value + "("; break;
        case TokenType::AtKeyword: out += "@" + t.value; break;
        case TokenType::Hash: out += "#" + t.value; break;
        case TokenType::String: AppendString(out, t.value); break;
        case TokenType::BadString: break;
        case TokenType::Url: out += "url("; AppendString(out, t.value); out += ')'; break;
        case TokenType::BadUrl: out += "url()"; break;
        case TokenType::Delim: out += t.value; break;
        case TokenType::Number: out += t.repr; break;
        case TokenType::Percentage: out += t.repr + "%"; break;
        case TokenType::Dimension: out += t.repr + t.value; break;
        case TokenType::Whitespace: out += ' '; break;
        case TokenType::CDO: out += "<!--"; break;
        case TokenType::CDC: out += "-->"; break;
        case TokenType::Colon: out += ':'; break;
        case TokenType::Semicolon: out += ';'; break;
        case TokenType::Comma: out += ','; break;
        case TokenType::LeftSquare: out += '['; break;
        case TokenType::RightSquare: out += ']'; break;
        case TokenType::LeftParen: out += '('; break;
        case TokenType::RightParen: out += ')'; break;
        case TokenType::LeftCurly: out += '{'; break;
        case TokenType::RightCurly: out += '}'; break;
        case TokenType::EndOfFile: break;
    }
}

} // namespace

bool ComponentValue::IsIdent(std::string_view lowerName) const { return Is(TokenType::Ident) && EqualsIgnoreCase(token.value, lowerName); }

std::vector<Token> Tokenize(std::string_view css) { return Tokenizer(css).Run(); }

std::vector<Rule> ParseStylesheet(std::string_view css) {
    Stream s(Parse(css));
    return ConsumeRules(s, true);
}
std::vector<Rule> ParseRuleList(const std::vector<ComponentValue>& block) {
    Stream s(block);
    return ConsumeRules(s, false);
}
std::vector<Declaration> ParseDeclarationList(std::string_view text) {
    Stream s(Parse(text));
    return ConsumeDeclarations(s);
}
std::vector<Declaration> ParseDeclarationList(const std::vector<ComponentValue>& block) {
    Stream s(block);
    return ConsumeDeclarations(s);
}

std::string Serialize(const std::vector<ComponentValue>& values) {
    std::string out;
    SerializeListTo(out, Trimmed(values));
    return out;
}
std::string Serialize(const ComponentValue& value) {
    std::string out;
    SerializeTo(out, value);
    return out;
}

std::vector<std::vector<ComponentValue>> SplitCommas(const std::vector<ComponentValue>& values) {
    std::vector<std::vector<ComponentValue>> out(1);
    for (const ComponentValue& v : values) {
        if (v.Is(TokenType::Comma)) { out.emplace_back(); continue; }
        out.back().push_back(v);
    }
    for (auto& part : out) { part = Trimmed(part); }
    return out;
}

std::vector<ComponentValue> Trimmed(const std::vector<ComponentValue>& values) {
    std::size_t a = 0, b = values.size();
    while (a < b && IsWs(values[a])) { ++a; }
    while (b > a && IsWs(values[b - 1])) { --b; }
    return std::vector<ComponentValue>(values.begin() + std::ptrdiff_t(a), values.begin() + std::ptrdiff_t(b));
}

} // namespace macro::ui::css
