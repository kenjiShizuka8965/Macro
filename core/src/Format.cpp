#include "macro/core/Format.hpp"
#include <cstdio>

namespace macro {
namespace {

struct Spec {
    char fill = ' ';
    char align = 0;   // '<' '>' '^' or 0 = default (numbers right, text left)
    char sign = '-';  // '+' '-' ' '
    bool zero = false;
    int width = 0;
    int precision = -1;
    char type = 0;
};

bool IsAlign(char c) { return c == '<' || c == '>' || c == '^'; }

int ParseInt(std::string_view s, std::size_t& i) {
    int v = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (s[i] - '0');
        if (v > 4096) { v = 4096; } // keeps hostile specs from requesting huge padding
        ++i;
    }
    return v;
}

Spec ParseSpec(std::string_view s) {
    Spec spec;
    std::size_t i = 0;
    if (s.size() >= 2 && IsAlign(s[1])) { spec.fill = s[0]; spec.align = s[1]; i = 2; }
    else if (!s.empty() && IsAlign(s[0])) { spec.align = s[0]; i = 1; }
    if (i < s.size() && (s[i] == '+' || s[i] == '-' || s[i] == ' ')) { spec.sign = s[i++]; }
    if (i < s.size() && s[i] == '0') { spec.zero = true; ++i; }
    spec.width = ParseInt(s, i);
    if (i < s.size() && s[i] == '.') { ++i; spec.precision = ParseInt(s, i); }
    if (i < s.size()) { spec.type = s[i]; }
    return spec;
}

void Pad(std::string& out, std::string_view body, const Spec& spec, bool numeric) {
    const int padding = spec.width > static_cast<int>(body.size()) ? spec.width - static_cast<int>(body.size()) : 0;
    if (padding == 0) { out.append(body); return; }
    if (spec.zero && numeric && spec.align == 0) {
        // Zero padding goes after the sign: -0042
        std::size_t signLength = (!body.empty() && (body[0] == '-' || body[0] == '+' || body[0] == ' ')) ? 1 : 0;
        out.append(body.substr(0, signLength));
        out.append(static_cast<std::size_t>(padding), '0');
        out.append(body.substr(signLength));
        return;
    }
    const char align = spec.align ? spec.align : (numeric ? '>' : '<');
    const int left = align == '<' ? 0 : align == '>' ? padding : padding / 2;
    out.append(static_cast<std::size_t>(left), spec.fill);
    out.append(body);
    out.append(static_cast<std::size_t>(padding - left), spec.fill);
}

void FormatOne(std::string& out, const FormatArg& arg, const Spec& spec) {
    char buffer[128];
    int n = 0;
    const char* signFlag = spec.sign == '+' ? "+" : spec.sign == ' ' ? " " : "";
    switch (arg.kind) {
        case FormatArg::Kind::String: {
            std::string_view s = arg.s;
            if (spec.precision >= 0 && static_cast<std::size_t>(spec.precision) < s.size()) { s = s.substr(0, static_cast<std::size_t>(spec.precision)); }
            Pad(out, s, spec, false);
            return;
        }
        case FormatArg::Kind::Bool:
            Pad(out, arg.b ? "true" : "false", spec, false);
            return;
        case FormatArg::Kind::Char:
            if (spec.type == 'd') { n = std::snprintf(buffer, sizeof buffer, "%s%d", signFlag, static_cast<int>(arg.c)); break; }
            Pad(out, std::string_view(&arg.c, 1), spec, false);
            return;
        case FormatArg::Kind::Pointer:
            n = std::snprintf(buffer, sizeof buffer, "%p", arg.p);
            break;
        case FormatArg::Kind::Signed:
        case FormatArg::Kind::Unsigned: {
            if (spec.type == 'f' || spec.type == 'e' || spec.type == 'g') {
                const double v = arg.kind == FormatArg::Kind::Signed ? static_cast<double>(arg.i) : static_cast<double>(arg.u);
                FormatArg asFloat;
                asFloat.kind = FormatArg::Kind::Float;
                asFloat.f = v;
                FormatOne(out, asFloat, spec);
                return;
            }
            if (spec.type == 'c') {
                const char c = static_cast<char>(arg.kind == FormatArg::Kind::Signed ? arg.i : static_cast<long long>(arg.u));
                Pad(out, std::string_view(&c, 1), spec, false);
                return;
            }
            const bool negative = arg.kind == FormatArg::Kind::Signed && arg.i < 0;
            const unsigned long long magnitude = arg.kind == FormatArg::Kind::Signed
                ? (negative ? 0ull - static_cast<unsigned long long>(arg.i) : static_cast<unsigned long long>(arg.i))
                : arg.u;
            const char* sign = negative ? "-" : signFlag;
            if (spec.type == 'x' || spec.type == 'X') {
                n = std::snprintf(buffer, sizeof buffer, spec.type == 'x' ? "%s%llx" : "%s%llX", sign, magnitude);
            } else if (spec.type == 'b') {
                char bits[65];
                int k = 64;
                bits[k] = 0;
                unsigned long long v = magnitude;
                do { bits[--k] = static_cast<char>('0' + (v & 1u)); v >>= 1u; } while (v && k > 0);
                n = std::snprintf(buffer, sizeof buffer, "%s%s", sign, bits + k);
            } else {
                n = std::snprintf(buffer, sizeof buffer, "%s%llu", sign, magnitude);
            }
            break;
        }
        case FormatArg::Kind::Float: {
            const int precision = spec.precision >= 0 ? (spec.precision > 60 ? 60 : spec.precision) : -1;
            const char type = spec.type == 'e' || spec.type == 'g' || spec.type == 'f' ? spec.type : (precision >= 0 ? 'f' : 'g');
            char fmt[16];
            if (precision >= 0) { std::snprintf(fmt, sizeof fmt, "%%%s.%d%c", signFlag, precision, type); }
            else { std::snprintf(fmt, sizeof fmt, "%%%s%c", signFlag, type); }
            // Default {} for doubles: enough digits to be useful, without std::format's shortest round-trip.
            if (precision < 0 && type == 'g') { std::snprintf(fmt, sizeof fmt, "%%%s.6g", signFlag); }
            n = std::snprintf(buffer, sizeof buffer, fmt, arg.f);
            break;
        }
    }
    if (n < 0) { return; }
    const auto length = static_cast<std::size_t>(n) < sizeof buffer ? static_cast<std::size_t>(n) : sizeof buffer - 1;
    Pad(out, std::string_view(buffer, length), spec, true);
}

} // namespace

void FormatErasedTo(std::string& out, std::string_view format, std::span<const FormatArg> args) {
    out.reserve(out.size() + format.size() + args.size() * 8);
    std::size_t next = 0;
    for (std::size_t i = 0; i < format.size(); ++i) {
        const char ch = format[i];
        if (ch == '{') {
            if (i + 1 < format.size() && format[i + 1] == '{') { out += '{'; ++i; continue; }
            const std::size_t close = format.find('}', i);
            if (close == std::string_view::npos) { out.append(format.substr(i)); return; }
            std::string_view inner = format.substr(i + 1, close - i - 1);
            // Optional explicit index before ':' is not supported (arguments are used in order); skip digits.
            const std::size_t colon = inner.find(':');
            const Spec spec = colon == std::string_view::npos ? Spec{} : ParseSpec(inner.substr(colon + 1));
            if (next < args.size()) { FormatOne(out, args[next++], spec); }
            i = close;
        } else if (ch == '}') {
            out += '}';
            if (i + 1 < format.size() && format[i + 1] == '}') { ++i; }
        } else {
            out += ch;
        }
    }
}

} // namespace macro
