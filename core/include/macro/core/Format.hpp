#pragma once
// Small text formatter with std::format's syntax, without std::format's cost.
//
//   macro::Format("LAP {}/{}", lap, laps)          -> "LAP 2/3"
//   macro::Format("{:6.3f} s", 1.23456)            -> " 1.235 s"
//   macro::Format("P{} {:<10}|", 1, "Player")      -> "P1 Player    |"
//
// Why not std::format: libc++'s implementation pulls Unicode width tables, locale support and
// shortest-float printing into every binary that uses it (about 380 KB per shared library here,
// measured). This formatter type-erases the arguments into a small array and does the actual number
// formatting with the C library, so the code exists once.
//
// Like std::format, the number of `{}` placeholders is checked at *compile time* against the number
// of arguments. Supported spec subset:  {[:[fill]align][sign][0][width][.precision][type]}
//   align  <  >  ^      sign  +  -  space      types  d x X b f e g s c p  (or none = default)
// Arguments: integers, floating point, bool, char, strings (const char*, std::string, string_view),
// pointers, and enums (formatted as their underlying integer).
#include <concepts>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace macro {

/// One type-erased argument.
struct FormatArg {
    enum class Kind : std::uint8_t { Signed, Unsigned, Float, Bool, Char, String, Pointer };
    Kind kind = Kind::Signed;
    union {
        long long i;
        unsigned long long u;
        double f;
        bool b;
        char c;
        const void* p;
    };
    std::string_view s{};

    constexpr FormatArg() : i(0) {}
};

template <typename T>
FormatArg MakeFormatArg(const T& value) {
    using U = std::remove_cvref_t<T>;
    FormatArg a;
    if constexpr (std::is_same_v<U, bool>) {
        a.kind = FormatArg::Kind::Bool; a.b = value;
    } else if constexpr (std::is_same_v<U, char>) {
        a.kind = FormatArg::Kind::Char; a.c = value;
    } else if constexpr (std::is_enum_v<U>) {
        return MakeFormatArg(static_cast<std::underlying_type_t<U>>(value));
    } else if constexpr (std::is_integral_v<U> && std::is_signed_v<U>) {
        a.kind = FormatArg::Kind::Signed; a.i = static_cast<long long>(value);
    } else if constexpr (std::is_integral_v<U>) {
        a.kind = FormatArg::Kind::Unsigned; a.u = static_cast<unsigned long long>(value);
    } else if constexpr (std::is_floating_point_v<U>) {
        a.kind = FormatArg::Kind::Float; a.f = static_cast<double>(value);
    } else if constexpr (std::is_convertible_v<const U&, std::string_view>) {
        a.kind = FormatArg::Kind::String; a.s = std::string_view(value);
    } else if constexpr (std::is_pointer_v<U>) {
        a.kind = FormatArg::Kind::Pointer; a.p = static_cast<const void*>(value);
    } else {
        static_assert(sizeof(U) == 0, "macro::Format: unsupported argument type");
    }
    return a;
}

/// Format string checked at compile time: the placeholder count must match the argument count.
template <typename... Args>
struct FormatString {
    std::string_view text;

    template <typename S>
        requires std::convertible_to<const S&, std::string_view>
    consteval FormatString(const S& s) : text(s) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '{') {
                if (i + 1 < text.size() && text[i + 1] == '{') { ++i; continue; }
                const std::size_t close = text.find('}', i);
                if (close == std::string_view::npos) { Invalid("unterminated '{' in format string"); }
                ++count;
                i = close;
            } else if (text[i] == '}') {
                if (i + 1 < text.size() && text[i + 1] == '}') { ++i; continue; }
                Invalid("unmatched '}' in format string");
            }
        }
        if (count != sizeof...(Args)) { Invalid("number of {} placeholders does not match the number of arguments"); }
    }

private:
    // Calling a non-constexpr function during constant evaluation is a compile error that shows the message.
    static void Invalid(const char*) {}
};

/// Appends the formatted text to `out`.
void FormatErasedTo(std::string& out, std::string_view format, std::span<const FormatArg> args);

template <typename... Args>
void FormatTo(std::string& out, FormatString<std::type_identity_t<Args>...> format, const Args&... args) {
    const FormatArg erased[sizeof...(Args) + 1] = {MakeFormatArg(args)...};
    FormatErasedTo(out, format.text, std::span<const FormatArg>(erased, sizeof...(Args)));
}

template <typename... Args>
std::string Format(FormatString<std::type_identity_t<Args>...> format, const Args&... args) {
    std::string out;
    const FormatArg erased[sizeof...(Args) + 1] = {MakeFormatArg(args)...};
    FormatErasedTo(out, format.text, std::span<const FormatArg>(erased, sizeof...(Args)));
    return out;
}

} // namespace macro
