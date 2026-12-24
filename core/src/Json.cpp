#include "macro/core/Json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace macro {

struct Json::Children {
    std::vector<Json> items;
    std::vector<Member> members;
};

namespace {
const Json& NullJson() {
    static const Json null;
    return null;
}
const std::string& EmptyString() {
    static const std::string empty;
    return empty;
}
const std::vector<Json>& EmptyItems() {
    static const std::vector<Json> empty;
    return empty;
}
const std::vector<Json::Member>& EmptyMembers() {
    static const std::vector<Json::Member> empty;
    return empty;
}
} // namespace

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : m_text(text) {}

    bool Document(Json& out) {
        SkipSpace();
        if (!Value(out, 0)) { return false; }
        SkipSpace();
        return m_pos == m_text.size() || Fail("unexpected text after the value");
    }
    std::string Error() const {
        std::size_t line = 1, column = 1;
        for (std::size_t i = 0; i < m_errorPos && i < m_text.size(); ++i) {
            if (m_text[i] == '\n') { ++line, column = 1; }
            else { ++column; }
        }
        return "line " + std::to_string(line) + ", column " + std::to_string(column) + ": " + m_error;
    }

private:
    static constexpr int kMaxDepth = 256; // nesting limit (no stack overflow on hostile files)

    bool Fail(const char* message) {
        if (m_error.empty()) { m_error = message, m_errorPos = m_pos; }
        return false;
    }
    void SkipSpace() {
        while (m_pos < m_text.size() && (m_text[m_pos] == ' ' || m_text[m_pos] == '\t' || m_text[m_pos] == '\n' || m_text[m_pos] == '\r')) { ++m_pos; }
    }
    bool Literal(std::string_view word) {
        if (m_text.substr(m_pos, word.size()) != word) { return Fail("unknown word"); }
        m_pos += word.size();
        return true;
    }
    bool Value(Json& out, int depth) {
        if (depth > kMaxDepth) { return Fail("nested too deeply"); }
        if (m_pos >= m_text.size()) { return Fail("unexpected end"); }
        switch (m_text[m_pos]) {
        case '{': return Object(out, depth);
        case '[': return Array(out, depth);
        case '"': out.m_type = Json::Type::String; return String(out.m_string);
        case 't': out = Json::MakeBool(true); return Literal("true");
        case 'f': out = Json::MakeBool(false); return Literal("false");
        case 'n': out = Json(); return Literal("null");
        default: return Number(out);
        }
    }
    bool Number(Json& out) {
        // Validate the JSON grammar, then convert with from_chars (locale-independent).
        const std::size_t start = m_pos;
        auto digits = [&] {
            const std::size_t s = m_pos;
            while (m_pos < m_text.size() && m_text[m_pos] >= '0' && m_text[m_pos] <= '9') { ++m_pos; }
            return m_pos > s;
        };
        if (m_pos < m_text.size() && m_text[m_pos] == '-') { ++m_pos; }
        if (m_pos < m_text.size() && m_text[m_pos] == '0') { ++m_pos; }
        else if (!digits()) { return Fail("expected a value"); }
        if (m_pos < m_text.size() && m_text[m_pos] == '.') {
            ++m_pos;
            if (!digits()) { return Fail("expected digits after '.'"); }
        }
        if (m_pos < m_text.size() && (m_text[m_pos] == 'e' || m_text[m_pos] == 'E')) {
            ++m_pos;
            if (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-')) { ++m_pos; }
            if (!digits()) { return Fail("expected an exponent"); }
        }
        double v = 0.0;
        const auto r = std::from_chars(m_text.data() + start, m_text.data() + m_pos, v);
        // result_out_of_range ("1e999") writes nothing and would silently parse as 0: a parse error instead.
        if (r.ec != std::errc()) { return Fail(r.ec == std::errc::result_out_of_range ? "number out of range" : "bad number"); }
        out = Json::MakeNumber(v);
        return true;
    }
    static void AppendUtf8(std::string& s, std::uint32_t cp) {
        if (cp < 0x80) { s += char(cp); }
        else if (cp < 0x800) { s += char(0xC0 | (cp >> 6)), s += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { s += char(0xE0 | (cp >> 12)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F)); }
        else { s += char(0xF0 | (cp >> 18)), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F)); }
    }
    bool Hex4(std::uint32_t& out) {
        if (m_pos + 4 > m_text.size()) { return Fail("short \\u escape"); }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = m_text[m_pos++];
            out <<= 4;
            if (c >= '0' && c <= '9') { out |= std::uint32_t(c - '0'); }
            else if (c >= 'a' && c <= 'f') { out |= std::uint32_t(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { out |= std::uint32_t(c - 'A' + 10); }
            else { return Fail("bad \\u escape"); }
        }
        return true;
    }
    bool String(std::string& out) {
        ++m_pos; // opening quote
        out.clear();
        while (true) {
            // Copy runs of plain characters at once.
            const std::size_t run = m_pos;
            while (m_pos < m_text.size() && m_text[m_pos] != '"' && m_text[m_pos] != '\\' && static_cast<unsigned char>(m_text[m_pos]) >= 0x20) { ++m_pos; }
            out.append(m_text.substr(run, m_pos - run));
            if (m_pos >= m_text.size()) { return Fail("unterminated string"); }
            const char c = m_text[m_pos++];
            if (c == '"') { return true; }
            if (c != '\\') { --m_pos; return Fail("control character in a string"); }
            if (m_pos >= m_text.size()) { return Fail("unterminated string"); }
            switch (m_text[m_pos++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!Hex4(cp)) { return false; }
                if (cp >= 0xD800 && cp <= 0xDBFF) { // surrogate pair
                    std::uint32_t low = 0;
                    if (m_text.substr(m_pos, 2) != "\\u") { return Fail("lone surrogate"); }
                    m_pos += 2;
                    if (!Hex4(low) || low < 0xDC00 || low > 0xDFFF) { return Fail("bad surrogate pair"); }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return Fail("lone surrogate");
                }
                AppendUtf8(out, cp);
                break;
            }
            default: --m_pos; return Fail("unknown escape");
            }
        }
    }
    bool Array(Json& out, int depth) {
        out = Json::MakeArray();
        ++m_pos;
        SkipSpace();
        if (m_pos < m_text.size() && m_text[m_pos] == ']') { ++m_pos; return true; }
        // elements gather on a scratch stack shared by every level, then move into an exactly sized vector (one
        // allocation per array instead of a growing one)
        const std::size_t base = m_items.size();
        while (true) {
            SkipSpace();
            Json v;
            if (!Value(v, depth + 1)) { m_items.resize(base); return false; }
            m_items.push_back(std::move(v));
            SkipSpace();
            if (m_pos >= m_text.size()) { m_items.resize(base); return Fail("unterminated array"); }
            const char c = m_text[m_pos++];
            if (c == ']') {
                auto& items = out.Box().items;
                items.reserve(m_items.size() - base);
                for (std::size_t i = base; i < m_items.size(); ++i) { items.push_back(std::move(m_items[i])); }
                m_items.resize(base);
                return true;
            }
            if (c != ',') { --m_pos; m_items.resize(base); return Fail("expected ',' or ']'"); }
        }
    }
    bool Object(Json& out, int depth) {
        out = Json::MakeObject();
        ++m_pos;
        SkipSpace();
        if (m_pos < m_text.size() && m_text[m_pos] == '}') { ++m_pos; return true; }
        const std::size_t base = m_members.size();
        auto fail = [&](const char* why) { m_members.resize(base); return Fail(why); };
        while (true) {
            SkipSpace();
            if (m_pos >= m_text.size() || m_text[m_pos] != '"') { return fail("expected a key"); }
            Json::Member member;
            if (!String(member.first)) { m_members.resize(base); return false; }
            SkipSpace();
            if (m_pos >= m_text.size() || m_text[m_pos] != ':') { return fail("expected ':'"); }
            ++m_pos;
            SkipSpace();
            if (!Value(member.second, depth + 1)) { m_members.resize(base); return false; }
            m_members.push_back(std::move(member));
            SkipSpace();
            if (m_pos >= m_text.size()) { return fail("unterminated object"); }
            const char c = m_text[m_pos++];
            if (c == '}') {
                auto& members = out.Box().members;
                members.reserve(m_members.size() - base);
                for (std::size_t i = base; i < m_members.size(); ++i) { members.push_back(std::move(m_members[i])); }
                m_members.resize(base);
                return true;
            }
            if (c != ',') { --m_pos; return fail("expected ',' or '}'"); }
        }
    }

    std::string_view m_text;
    std::vector<Json> m_items;          ///< scratch: elements of the arrays being parsed (all levels, stacked)
    std::vector<Json::Member> m_members; ///< scratch: members of the objects being parsed
    std::size_t m_pos = 0, m_errorPos = 0;
    std::string m_error;
};

Json Json::Parse(std::string_view text, std::string* error) {
    if (text.substr(0, 3) == "\xEF\xBB\xBF") { text.remove_prefix(3); } // UTF-8 BOM
    JsonParser parser(text);
    Json out;
    if (!parser.Document(out)) {
        if (error) { *error = parser.Error(); }
        return {};
    }
    if (error) { error->clear(); }
    return out;
}

const std::string& Json::String() const noexcept { return m_type == Type::String ? m_string : EmptyString(); }

std::size_t Json::Size() const noexcept { return !m_children ? 0 : m_type == Type::Array ? m_children->items.size() : m_type == Type::Object ? m_children->members.size() : 0; }

const Json& Json::operator[](std::size_t index) const noexcept {
    return m_type == Type::Array && m_children && index < m_children->items.size() ? m_children->items[index] : NullJson();
}

const Json& Json::operator[](std::string_view key) const noexcept {
    if (m_type == Type::Object) {
        for (const Member& m : Members()) {
            if (m.first == key) { return m.second; }
        }
    }
    return NullJson();
}

bool Json::Has(std::string_view key) const noexcept {
    if (m_type != Type::Object) { return false; }
    for (const Member& m : Members()) {
        if (m.first == key) { return true; }
    }
    return false;
}

const std::vector<Json>& Json::Items() const noexcept { return m_type == Type::Array && m_children ? m_children->items : EmptyItems(); }
const std::vector<Json::Member>& Json::Members() const noexcept { return m_type == Type::Object && m_children ? m_children->members : EmptyMembers(); }

Json::Children& Json::Box() {
    if (!m_children) { m_children = std::make_unique<Children>(); }
    return *m_children;
}
Json::Json(const Json& o) : m_type(o.m_type), m_number(o.m_number), m_string(o.m_string), m_children(o.m_children ? std::make_unique<Children>(*o.m_children) : nullptr) {}
Json& Json::operator=(const Json& o) {
    if (this != &o) { Json copy(o); *this = std::move(copy); }
    return *this;
}
Json::Json() noexcept = default;
Json::~Json() = default;
Json::Json(Json&&) noexcept = default;
Json& Json::operator=(Json&&) noexcept = default;
Json Json::MakeArray(std::vector<Json> items) {
    Json j;
    j.m_type = Type::Array;
    if (!items.empty()) { j.Box().items = std::move(items); }
    return j;
}
Json Json::MakeObject(std::vector<Member> members) {
    Json j;
    j.m_type = Type::Object;
    if (!members.empty()) { j.Box().members = std::move(members); }
    return j;
}

namespace {
void DumpString(std::string& out, std::string_view s) {
    out += '"';
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out += c;
            }
        }
    }
    out += '"';
}
void DumpValue(std::string& out, const Json& j) {
    switch (j.GetType()) {
    case Json::Type::Null: out += "null"; break;
    case Json::Type::Bool: out += j.Bool() ? "true" : "false"; break;
    case Json::Type::Number: {
        const double v = j.Number();
        if (!std::isfinite(v)) { out += "null"; break; }
        char buf[32];
        const auto r = std::to_chars(buf, buf + sizeof(buf), v);
        out.append(buf, r.ptr);
        break;
    }
    case Json::Type::String: DumpString(out, j.String()); break;
    case Json::Type::Array:
        out += '[';
        for (std::size_t i = 0; i < j.Size(); ++i) {
            if (i) { out += ','; }
            DumpValue(out, j[i]);
        }
        out += ']';
        break;
    case Json::Type::Object:
        out += '{';
        for (std::size_t i = 0; i < j.Members().size(); ++i) {
            if (i) { out += ','; }
            DumpString(out, j.Members()[i].first);
            out += ':';
            DumpValue(out, j.Members()[i].second);
        }
        out += '}';
        break;
    }
}
} // namespace

std::string Json::Dump() const {
    std::string out;
    DumpValue(out, *this);
    return out;
}

} // namespace macro
