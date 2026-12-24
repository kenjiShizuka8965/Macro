#pragma once
// Small ASCII string helpers the engine shares (file extensions, CSS / HTML names, config keys, bone names).
// Byte-wise and locale-free: UTF-8 text passes through unchanged above ASCII.
#include <string>
#include <string_view>

namespace macro {

constexpr bool IsAsciiSpace(char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
constexpr char AsciiLowerChar(char c) noexcept { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

/// "Mixamorig:LeftHand" -> "mixamorig:lefthand" (ASCII letters only).
inline std::string AsciiLower(std::string_view s) {
    std::string out(s);
    for (char& c : out) { c = AsciiLowerChar(c); }
    return out;
}
/// Without leading and trailing ASCII whitespace.
constexpr std::string_view TrimAscii(std::string_view s) noexcept {
    while (!s.empty() && IsAsciiSpace(s.front())) { s.remove_prefix(1); }
    while (!s.empty() && IsAsciiSpace(s.back())) { s.remove_suffix(1); }
    return s;
}
constexpr bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i) { if (AsciiLowerChar(a[i]) != AsciiLowerChar(b[i])) { return false; } }
    return true;
}

} // namespace macro
