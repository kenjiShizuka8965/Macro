// Dialogue runtime (Dialogue.hpp): scripts are parsed once into statement trees per node; the runner walks them with
// a stack of (block, position) frames, so options, ifs and jumps cost nothing at run time.
#include "macro/core/Dialogue.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace macro {

namespace {

// ---- expressions -------------------------------------------------------------------------------------------------
struct Expr {
    enum class Op : std::uint8_t { Value, Var, Not, Neg, Add, Sub, Mul, Div, Mod, Eq, Ne, Lt, Le, Gt, Ge, And, Or, Call };
    Op op = Op::Value;
    DialogueValue value = 0.0;
    std::string name;                         // Var / Call
    std::vector<std::unique_ptr<Expr>> args;  // operands / call arguments
};
using ExprPtr = std::unique_ptr<Expr>;

double Number(const DialogueValue& v) {
    if (auto d = std::get_if<double>(&v)) { return *d; }
    if (auto b = std::get_if<bool>(&v)) { return *b ? 1.0 : 0.0; }
    return std::strtod(std::get<std::string>(v).c_str(), nullptr);
}
bool Truthy(const DialogueValue& v) {
    if (auto b = std::get_if<bool>(&v)) { return *b; }
    if (auto d = std::get_if<double>(&v)) { return *d != 0.0; }
    return !std::get<std::string>(v).empty();
}

class ExprParser {
public:
    ExprParser(std::string_view s, std::string& error) : m_s(s), m_error(error) {}
    ExprPtr Parse() {
        ExprPtr e = Binary(0);
        Skip();
        if (e && m_at < m_s.size()) { Fail("unexpected '" + std::string(m_s.substr(m_at)) + "'"); }
        return m_error.empty() ? std::move(e) : nullptr;
    }

private:
    void Skip() { while (m_at < m_s.size() && std::isspace(static_cast<unsigned char>(m_s[m_at]))) { ++m_at; } }
    void Fail(std::string why) { if (m_error.empty()) { m_error = std::move(why); } }
    bool Word(std::string_view w) {
        Skip();
        if (m_s.substr(m_at, w.size()) != w) { return false; }
        const std::size_t end = m_at + w.size();
        if (std::isalpha(static_cast<unsigned char>(w.back())) && end < m_s.size() && (std::isalnum(static_cast<unsigned char>(m_s[end])) || m_s[end] == '_')) { return false; }
        m_at = end;
        return true;
    }
    static int Precedence(Expr::Op op) {
        switch (op) {
        case Expr::Op::Or: return 1;
        case Expr::Op::And: return 2;
        case Expr::Op::Eq: case Expr::Op::Ne: return 3;
        case Expr::Op::Lt: case Expr::Op::Le: case Expr::Op::Gt: case Expr::Op::Ge: return 4;
        case Expr::Op::Add: case Expr::Op::Sub: return 5;
        default: return 6; // * / %
        }
    }
    bool BinaryOp(Expr::Op& op) {
        const std::size_t save = m_at;
        struct T { const char* text; Expr::Op op; };
        static const T kOps[] = {{"||", Expr::Op::Or}, {"or", Expr::Op::Or}, {"&&", Expr::Op::And}, {"and", Expr::Op::And}, {"==", Expr::Op::Eq}, {"is", Expr::Op::Eq},
                                 {"eq", Expr::Op::Eq}, {"!=", Expr::Op::Ne}, {"neq", Expr::Op::Ne}, {"<=", Expr::Op::Le}, {"lte", Expr::Op::Le}, {">=", Expr::Op::Ge},
                                 {"gte", Expr::Op::Ge}, {"<", Expr::Op::Lt}, {"lt", Expr::Op::Lt}, {">", Expr::Op::Gt}, {"gt", Expr::Op::Gt}, {"+", Expr::Op::Add},
                                 {"-", Expr::Op::Sub}, {"*", Expr::Op::Mul}, {"/", Expr::Op::Div}, {"%", Expr::Op::Mod}};
        for (const T& t : kOps) {
            if (Word(t.text)) { op = t.op; return true; }
            m_at = save;
        }
        return false;
    }
    ExprPtr Binary(int minPrec) {
        ExprPtr left = Unary();
        for (;;) {
            const std::size_t save = m_at;
            Expr::Op op;
            if (!left || !BinaryOp(op) || Precedence(op) < minPrec) { m_at = save; return left; }
            ExprPtr right = Binary(Precedence(op) + 1);
            if (!right) { return nullptr; }
            auto e = std::make_unique<Expr>();
            e->op = op, e->args.push_back(std::move(left)), e->args.push_back(std::move(right));
            left = std::move(e);
        }
    }
    ExprPtr Unary() {
        if (Word("!") || Word("not")) { return Wrap(Expr::Op::Not, Unary()); }
        if (Word("-")) { return Wrap(Expr::Op::Neg, Unary()); }
        return Primary();
    }
    ExprPtr Wrap(Expr::Op op, ExprPtr inner) {
        if (!inner) { return nullptr; }
        auto e = std::make_unique<Expr>();
        e->op = op, e->args.push_back(std::move(inner));
        return e;
    }
    ExprPtr Primary() {
        Skip();
        auto e = std::make_unique<Expr>();
        if (m_at >= m_s.size()) { Fail("expression expected"); return nullptr; }
        const char c = m_s[m_at];
        if (c == '(') {
            ++m_at;
            ExprPtr inner = Binary(0);
            if (!Word(")")) { Fail("')' expected"); return nullptr; }
            return inner;
        }
        if (c == '"') {
            std::string text;
            for (++m_at; m_at < m_s.size() && m_s[m_at] != '"'; ++m_at) {
                if (m_s[m_at] == '\\' && m_at + 1 < m_s.size()) { ++m_at; }
                text += m_s[m_at];
            }
            if (m_at >= m_s.size()) { Fail("unterminated string"); return nullptr; }
            ++m_at, e->value = text;
            return e;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
            char* end = nullptr;
            const std::string rest(m_s.substr(m_at));
            e->value = std::strtod(rest.c_str(), &end);
            m_at += std::size_t(end - rest.c_str());
            return e;
        }
        if (c == '$' || std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            const std::size_t start = m_at;
            ++m_at;
            while (m_at < m_s.size() && (std::isalnum(static_cast<unsigned char>(m_s[m_at])) || m_s[m_at] == '_')) { ++m_at; }
            const std::string name(m_s.substr(start, m_at - start));
            if (name == "true" || name == "false") { e->value = name == "true"; return e; }
            if (c == '$') { e->op = Expr::Op::Var, e->name = name; return e; }
            if (!Word("(")) { Fail("unknown word '" + name + "'"); return nullptr; }
            e->op = Expr::Op::Call, e->name = name;
            if (!Word(")")) {
                do {
                    ExprPtr arg = Binary(0);
                    if (!arg) { return nullptr; }
                    e->args.push_back(std::move(arg));
                } while (Word(","));
                if (!Word(")")) { Fail("')' expected after arguments"); return nullptr; }
            }
            return e;
        }
        Fail(std::string("unexpected '") + c + "'");
        return nullptr;
    }

    std::string_view m_s;
    std::size_t m_at = 0;
    std::string& m_error;
};

/// Text with {expression} holes.
struct Template {
    std::vector<std::string> text;  // text[i] precedes holes[i]; text has holes.size() + 1 entries
    std::vector<ExprPtr> holes;
};

// ---- statements --------------------------------------------------------------------------------------------------
struct Stmt;
using Block = std::vector<std::unique_ptr<Stmt>>;
struct OptionStmt { Template text; ExprPtr condition; std::vector<std::string> tags; Block body; };
struct Stmt {
    enum class Kind : std::uint8_t { Line, Command, Set, If, Options, Jump, Stop };
    Kind kind = Kind::Line;
    std::string speaker, variable;
    Template text;                    // Line text / Command text / Jump target
    std::vector<std::string> tags;
    ExprPtr value;                    // Set
    std::vector<std::pair<ExprPtr, Block>> branches; // If (condition null = else)
    std::vector<OptionStmt> options;
};

struct Node {
    std::string name;
    Block body;
};

std::string Trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) { ++a; }
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) { --b; }
    return std::string(s.substr(a, b - a));
}

} // namespace

std::string DialogueToString(const DialogueValue& v) {
    if (auto b = std::get_if<bool>(&v)) { return *b ? "true" : "false"; }
    if (auto s = std::get_if<std::string>(&v)) { return *s; }
    const double d = std::get<double>(v);
    char buf[64];
    if (d == std::floor(d) && std::fabs(d) < 1e15) { std::snprintf(buf, sizeof buf, "%.0f", d); }
    else { std::snprintf(buf, sizeof buf, "%g", d); }
    return buf;
}

struct DialogueRunner::Impl {
    std::map<std::string, Node, std::less<>> nodes;
    std::vector<std::string> errors;
    std::map<std::string, DialogueValue, std::less<>> vars;
    std::map<std::string, std::uint32_t, std::less<>> visits;
    struct Frame { const Block* block; std::size_t at; };
    std::vector<Frame> stack;
    const std::vector<OptionStmt>* pendingOptions = nullptr;
    std::vector<std::size_t> available; // option index map: only offered when available
    bool running = false;

    // ---- evaluation ----
    DialogueValue Eval(const Expr& e) {
        using O = Expr::Op;
        auto a = [&](int i) { return Eval(*e.args[std::size_t(i)]); };
        switch (e.op) {
        case O::Value: return e.value;
        case O::Var: { const auto it = vars.find(e.name); return it == vars.end() ? DialogueValue(0.0) : it->second; }
        case O::Not: return !Truthy(a(0));
        case O::Neg: return -Number(a(0));
        case O::Add: {
            const DialogueValue l = a(0), r = a(1);
            if (std::holds_alternative<std::string>(l) || std::holds_alternative<std::string>(r)) { return DialogueToString(l) + DialogueToString(r); }
            return Number(l) + Number(r);
        }
        case O::Sub: return Number(a(0)) - Number(a(1));
        case O::Mul: return Number(a(0)) * Number(a(1));
        case O::Div: { const double r = Number(a(1)); return r == 0 ? 0.0 : Number(a(0)) / r; }
        case O::Mod: { const double r = Number(a(1)); return r == 0 ? 0.0 : std::fmod(Number(a(0)), r); }
        case O::Eq: case O::Ne: {
            const DialogueValue l = a(0), r = a(1);
            bool eq;
            if (std::holds_alternative<std::string>(l) && std::holds_alternative<std::string>(r)) { eq = std::get<std::string>(l) == std::get<std::string>(r); }
            else if (std::holds_alternative<bool>(l) || std::holds_alternative<bool>(r)) { eq = Truthy(l) == Truthy(r); }
            else { eq = Number(l) == Number(r); }
            return e.op == O::Eq ? eq : !eq;
        }
        case O::Lt: return Number(a(0)) < Number(a(1));
        case O::Le: return Number(a(0)) <= Number(a(1));
        case O::Gt: return Number(a(0)) > Number(a(1));
        case O::Ge: return Number(a(0)) >= Number(a(1));
        case O::And: return Truthy(a(0)) && Truthy(a(1));
        case O::Or: return Truthy(a(0)) || Truthy(a(1));
        case O::Call: {
            const std::string arg = e.args.empty() ? std::string() : DialogueToString(a(0));
            const auto it = visits.find(arg);
            const std::uint32_t count = it == visits.end() ? 0 : it->second;
            if (e.name == "visited") { return count > 0; }
            if (e.name == "visited_count") { return double(count); }
            if (e.name == "string") { return arg; }
            if (e.name == "number") { return e.args.empty() ? 0.0 : Number(a(0)); }
            if (e.name == "round") { return std::round(e.args.empty() ? 0.0 : Number(a(0))); }
            if (e.name == "floor") { return std::floor(e.args.empty() ? 0.0 : Number(a(0))); }
            return 0.0; // (unknown functions were rejected at load time)
        }
        }
        return 0.0;
    }
    std::string Fill(const Template& t) {
        std::string out = t.text.empty() ? std::string() : t.text[0];
        for (std::size_t i = 0; i < t.holes.size(); ++i) { out += DialogueToString(Eval(*t.holes[i])) + t.text[i + 1]; }
        return out;
    }

    // ---- parsing ----
    struct Line { int indent; std::string text; int number; };
    std::string file;
    std::vector<Line> lines;
    std::size_t cursor = 0;
    bool ok = true;

    void Error(int line, const std::string& why) {
        errors.push_back(file + ":" + std::to_string(line) + ": " + why);
        ok = false;
    }
    ExprPtr ParseExpr(std::string_view s, int line) {
        std::string why;
        ExprPtr e = ExprParser(s, why).Parse();
        if (!e) { Error(line, why.empty() ? "bad expression" : why); return nullptr; }
        std::function<bool(const Expr&)> check = [&](const Expr& x) {
            if (x.op == Expr::Op::Call && x.name != "visited" && x.name != "visited_count" && x.name != "string" && x.name != "number" && x.name != "round" &&
                x.name != "floor") {
                Error(line, "unknown function " + x.name + "()");
                return false;
            }
            for (const auto& c : x.args) { if (!check(*c)) { return false; } }
            return true;
        };
        return check(*e) ? std::move(e) : nullptr;
    }
    Template ParseTemplate(std::string_view s, int line) {
        Template t;
        std::string text;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1 < s.size()) { text += s[++i]; continue; }
            if (s[i] != '{') { text += s[i]; continue; }
            const std::size_t end = s.find('}', i);
            if (end == std::string_view::npos) { Error(line, "unclosed '{'"); break; }
            t.text.push_back(std::move(text)), text.clear();
            t.holes.push_back(ParseExpr(s.substr(i + 1, end - i - 1), line));
            if (!t.holes.back()) { t.holes.back() = std::make_unique<Expr>(); }
            i = end;
        }
        t.text.push_back(std::move(text));
        return t;
    }
    /// Splits trailing #tags off a line (outside {} and quotes).
    static std::vector<std::string> SplitTags(std::string& s) {
        std::vector<std::string> tags;
        std::size_t hash = std::string::npos;
        int depth = 0;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '{') { ++depth; } else if (s[i] == '}') { --depth; }
            else if (s[i] == '#' && depth == 0 && (i == 0 || std::isspace(static_cast<unsigned char>(s[i - 1])))) { hash = i; break; }
        }
        if (hash == std::string::npos) { return tags; }
        std::string rest = s.substr(hash);
        s = Trim(s.substr(0, hash));
        std::size_t at = 0;
        while ((at = rest.find('#', at)) != std::string::npos) {
            std::size_t end = rest.find_first_of(" \t#", at + 1);
            if (end == std::string::npos) { end = rest.size(); }
            if (end > at + 1) { tags.push_back(rest.substr(at + 1, end - at - 1)); }
            at = end;
        }
        return tags;
    }
    /// Parses statements until a line indented less than `minIndent`, or (inIf) an <<elseif>> / <<else>> / <<endif>>.
    Block ParseBlock(int minIndent, bool inIf) {
        Block block;
        while (cursor < lines.size()) {
            const Line& ln = lines[cursor];
            if (ln.indent < minIndent) { break; }
            std::string t = ln.text;
            if (t.rfind("<<", 0) == 0) {
                const std::size_t close = t.find(">>");
                if (close == std::string::npos) { Error(ln.number, "'>>' expected"), ++cursor; continue; }
                const std::string inner = Trim(t.substr(2, close - 2));
                const std::string word = inner.substr(0, inner.find_first_of(" \t"));
                const std::string arg = Trim(inner.substr(word.size()));
                if (word == "elseif" || word == "else" || word == "endif") {
                    if (!inIf) { Error(ln.number, "<<" + word + ">> without <<if>>"), ++cursor; continue; }
                    break;
                }
                ++cursor;
                auto s = std::make_unique<Stmt>();
                if (word == "set" || word == "declare") {
                    std::size_t to = arg.find(" to ");
                    std::size_t len = 4;
                    if (to == std::string::npos) { to = arg.find('='), len = 1; }
                    if (to == std::string::npos || arg.empty() || arg[0] != '$') { Error(ln.number, "<<" + word + " $var to value>> expected"); continue; }
                    s->kind = Stmt::Kind::Set, s->variable = Trim(arg.substr(0, to));
                    s->value = ParseExpr(arg.substr(to + len), ln.number);
                    if (!s->value) { continue; }
                    if (word == "declare" && !vars.contains(s->variable)) { vars[s->variable] = Eval(*s->value); }
                    if (word == "declare") { continue; } // (a declaration is a default, not a statement)
                } else if (word == "if") {
                    s->kind = Stmt::Kind::If;
                    ExprPtr cond = ParseExpr(arg, ln.number);
                    Block body = ParseBlock(minIndent, true);
                    s->branches.emplace_back(std::move(cond), std::move(body));
                    bool closed = false;
                    while (cursor < lines.size()) {
                        const std::string& u = lines[cursor].text;
                        const int number = lines[cursor].number;
                        const std::size_t c2 = u.find(">>");
                        const std::string in2 = c2 == std::string::npos ? "" : Trim(u.substr(2, c2 - 2));
                        const std::string w2 = in2.substr(0, in2.find_first_of(" \t"));
                        ++cursor;
                        if (w2 == "endif") { closed = true; break; }
                        if (w2 == "elseif") { ExprPtr c = ParseExpr(Trim(in2.substr(6)), number); s->branches.emplace_back(std::move(c), ParseBlock(minIndent, true)); }
                        else if (w2 == "else") { s->branches.emplace_back(nullptr, ParseBlock(minIndent, true)); }
                        else { --cursor; break; }
                    }
                    if (!closed) { Error(ln.number, "<<if>> without <<endif>>"); }
                } else if (word == "jump") {
                    s->kind = Stmt::Kind::Jump, s->text = ParseTemplate(arg, ln.number);
                } else if (word == "stop") {
                    s->kind = Stmt::Kind::Stop;
                } else {
                    s->kind = Stmt::Kind::Command, s->text = ParseTemplate(inner, ln.number);
                }
                block.push_back(std::move(s));
                continue;
            }
            if (t.rfind("->", 0) == 0) { // an option group: consecutive "->" lines at this indent
                auto s = std::make_unique<Stmt>();
                s->kind = Stmt::Kind::Options;
                const int indent = ln.indent;
                while (cursor < lines.size() && lines[cursor].indent == indent && lines[cursor].text.rfind("->", 0) == 0) {
                    const int number = lines[cursor].number;
                    std::string text = Trim(lines[cursor].text.substr(2));
                    ++cursor;
                    OptionStmt o;
                    o.tags = SplitTags(text);
                    const std::size_t cond = text.rfind("<<if");
                    if (cond != std::string::npos) {
                        const std::size_t close = text.find(">>", cond);
                        if (close == std::string::npos) { Error(number, "'>>' expected"); }
                        else { o.condition = ParseExpr(Trim(text.substr(cond + 4, close - cond - 4)), number); }
                        text = Trim(text.substr(0, cond));
                    }
                    o.text = ParseTemplate(text, number);
                    if (cursor < lines.size() && lines[cursor].indent > indent) { o.body = ParseBlock(lines[cursor].indent, false); }
                    s->options.push_back(std::move(o));
                }
                block.push_back(std::move(s));
                continue;
            }
            ++cursor;
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Line;
            s->tags = SplitTags(t);
            // "Speaker: text" (a speaker is a short name before the first ':' outside braces)
            const std::size_t colon = t.find(':');
            const std::size_t brace = t.find('{');
            if (colon != std::string::npos && colon > 0 && colon < 40 && (brace == std::string::npos || colon < brace)) {
                s->speaker = Trim(t.substr(0, colon)), t = Trim(t.substr(colon + 1));
            }
            s->text = ParseTemplate(t, ln.number);
            block.push_back(std::move(s));
        }
        return block;
    }

    // ---- running ----
    bool Enter(std::string_view node) {
        const auto it = nodes.find(node);
        if (it == nodes.end()) { return false; }
        ++visits[it->first];
        stack.clear(), stack.push_back({&it->second.body, 0});
        pendingOptions = nullptr, running = true;
        return true;
    }
};

DialogueRunner::DialogueRunner() : m(std::make_unique<Impl>()) {}
DialogueRunner::~DialogueRunner() = default;
DialogueRunner::DialogueRunner(DialogueRunner&&) noexcept = default;
DialogueRunner& DialogueRunner::operator=(DialogueRunner&&) noexcept = default;

bool DialogueRunner::Load(std::string_view script, std::string_view fileName) {
    Impl& s = *m;
    s.file = std::string(fileName), s.ok = true;
    std::vector<std::string> raw;
    for (std::size_t at = 0; at <= script.size();) {
        std::size_t end = script.find('\n', at);
        if (end == std::string_view::npos) { end = script.size(); }
        std::string line(script.substr(at, end - at));
        if (!line.empty() && line.back() == '\r') { line.pop_back(); }
        raw.push_back(std::move(line));
        at = end + 1;
    }
    for (std::size_t i = 0; i < raw.size();) {
        // Header: "key: value" lines up to "---".
        std::string title;
        for (; i < raw.size() && Trim(raw[i]) != "---"; ++i) {
            const std::string h = Trim(raw[i]);
            if (h.rfind("title:", 0) == 0) { title = Trim(h.substr(6)); }
        }
        if (i >= raw.size()) { break; }
        const int bodyStart = int(++i);
        s.lines.clear(), s.cursor = 0;
        for (; i < raw.size() && Trim(raw[i]) != "==="; ++i) {
            std::string text = raw[i];
            // comments: // outside quotes
            bool quoted = false;
            for (std::size_t k = 0; k + 1 < text.size(); ++k) {
                if (text[k] == '"') { quoted = !quoted; }
                if (!quoted && text[k] == '/' && text[k + 1] == '/' && (k == 0 || text[k - 1] != ':')) { text.resize(k); break; }
            }
            int indent = 0;
            for (char c : text) {
                if (c == ' ') { ++indent; } else if (c == '\t') { indent += 4; } else { break; }
            }
            const std::string t = Trim(text);
            if (!t.empty()) { s.lines.push_back({indent, t, int(i) + 1}); }
        }
        if (title.empty()) { s.Error(bodyStart, "node without a title"); }
        else if (s.nodes.contains(title)) { s.Error(bodyStart, "node " + title + " defined twice"); }
        else {
            Node node;
            node.name = title, node.body = s.ParseBlock(0, false);
            s.nodes.emplace(title, std::move(node));
        }
        if (i < raw.size()) { ++i; } // past ===
    }
    return s.ok;
}

const std::vector<std::string>& DialogueRunner::Errors() const { return m->errors; }
std::vector<std::string> DialogueRunner::Nodes() const {
    std::vector<std::string> out;
    for (const auto& [name, node] : m->nodes) { out.push_back(name); }
    return out;
}
bool DialogueRunner::Start(std::string_view node) { return m->Enter(node); }
bool DialogueRunner::Running() const { return m->running; }

DialogueEvent DialogueRunner::Next() {
    Impl& s = *m;
    DialogueEvent ev;
    if (s.pendingOptions) { ev.kind = DialogueEvent::Kind::End; return ev; } // (Choose() first)
    for (int guard = 0; guard < 100000 && s.running; ++guard) {
        if (s.stack.empty()) { break; }
        Impl::Frame& f = s.stack.back();
        if (f.at >= f.block->size()) { s.stack.pop_back(); continue; }
        const Stmt& st = *(*f.block)[f.at++];
        switch (st.kind) {
        case Stmt::Kind::Line:
            ev.kind = DialogueEvent::Kind::Line, ev.speaker = st.speaker, ev.text = s.Fill(st.text), ev.tags = st.tags;
            return ev;
        case Stmt::Kind::Command: {
            ev.kind = DialogueEvent::Kind::Command;
            const std::string text = s.Fill(st.text);
            std::string word;
            bool quoted = false;
            for (char c : text) { // split on spaces, "quoted text" kept whole
                if (c == '"') { quoted = !quoted; continue; }
                if (std::isspace(static_cast<unsigned char>(c)) && !quoted) { if (!word.empty()) { ev.arguments.push_back(std::move(word)), word.clear(); } continue; }
                word += c;
            }
            if (!word.empty()) { ev.arguments.push_back(std::move(word)); }
            if (!ev.arguments.empty()) { ev.command = ev.arguments.front(), ev.arguments.erase(ev.arguments.begin()); }
            return ev;
        }
        case Stmt::Kind::Set: s.vars[st.variable] = s.Eval(*st.value); break;
        case Stmt::Kind::If:
            for (const auto& [cond, body] : st.branches) {
                if (!cond || Truthy(s.Eval(*cond))) { s.stack.push_back({&body, 0}); break; }
            }
            break;
        case Stmt::Kind::Options:
            ev.kind = DialogueEvent::Kind::Options;
            s.pendingOptions = &st.options;
            for (const OptionStmt& o : st.options) { ev.options.push_back({s.Fill(o.text), o.tags, !o.condition || Truthy(s.Eval(*o.condition))}); }
            return ev;
        case Stmt::Kind::Jump: {
            const std::string target = s.Fill(st.text);
            if (!s.Enter(target)) { s.errors.push_back("jump to a missing node " + target), s.running = false; }
            break;
        }
        case Stmt::Kind::Stop: s.stack.clear(); break;
        }
    }
    s.running = false, s.stack.clear();
    ev.kind = DialogueEvent::Kind::End;
    return ev;
}

bool DialogueRunner::Choose(std::size_t option) {
    Impl& s = *m;
    if (!s.pendingOptions || option >= s.pendingOptions->size()) { return false; }
    const OptionStmt& o = (*s.pendingOptions)[option];
    if (o.condition && !Truthy(s.Eval(*o.condition))) { return false; }
    s.pendingOptions = nullptr;
    s.stack.push_back({&o.body, 0});
    return true;
}

void DialogueRunner::Set(std::string_view variable, DialogueValue value) { m->vars[std::string(variable)] = std::move(value); }
DialogueValue DialogueRunner::Get(std::string_view variable) const {
    const auto it = m->vars.find(variable);
    return it == m->vars.end() ? DialogueValue(0.0) : it->second;
}
const std::map<std::string, DialogueValue, std::less<>>& DialogueRunner::Variables() const { return m->vars; }
std::uint32_t DialogueRunner::VisitCount(std::string_view node) const {
    const auto it = m->visits.find(node);
    return it == m->visits.end() ? 0 : it->second;
}

} // namespace macro
