#pragma once
// UTF-8 decoding and encoding, the one copy the engine uses (text shaping, bidi, line breaking, fonts, TAS, mods).
//
//   for (std::size_t i = 0; i < s.size();) { const char32_t c = DecodeUtf8(s, i); ... }  // invalid bytes -> U+FFFD
//
// Decoding is lenient in the way text renderers want: a bad or truncated sequence becomes U+FFFD and costs one byte,
// so the rest of the string still decodes. ValidUtf8 is the strict check (overlongs, surrogates, > U+10FFFF).
#include <cstddef>
#include <string>
#include <string_view>

namespace macro {

/// The code point at `i` (advanced past it, by at least one byte). Malformed input gives U+FFFD.
constexpr char32_t DecodeUtf8(std::string_view s, std::size_t& i) noexcept {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    auto cont = [&](std::size_t k) { return i + k < s.size() && (static_cast<unsigned char>(s[i + k]) & 0xc0) == 0x80; };
    auto at = [&](std::size_t k) { return char32_t(static_cast<unsigned char>(s[i + k]) & 0x3f); };
    char32_t cp = 0xfffd;
    std::size_t n = 1;
    if (c < 0x80) { cp = c; }
    else if ((c & 0xe0) == 0xc0 && cont(1)) { cp = char32_t(c & 0x1f) << 6 | at(1), n = 2; }
    else if ((c & 0xf0) == 0xe0 && cont(1) && cont(2)) { cp = char32_t(c & 0x0f) << 12 | at(1) << 6 | at(2), n = 3; }
    else if ((c & 0xf8) == 0xf0 && cont(1) && cont(2) && cont(3)) { cp = char32_t(c & 0x07) << 18 | at(1) << 12 | at(2) << 6 | at(3), n = 4; }
    i += n;
    return cp;
}

/// Appends `cp` as UTF-8 (surrogates and values past U+10FFFF as U+FFFD).
inline void AppendUtf8(std::string& out, char32_t cp) {
    if ((cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) { cp = 0xfffd; }
    if (cp < 0x80) { out += char(cp); }
    else if (cp < 0x800) { out += char(0xc0 | (cp >> 6)), out += char(0x80 | (cp & 0x3f)); }
    else if (cp < 0x10000) { out += char(0xe0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3f)), out += char(0x80 | (cp & 0x3f)); }
    else { out += char(0xf0 | (cp >> 18)), out += char(0x80 | ((cp >> 12) & 0x3f)), out += char(0x80 | ((cp >> 6) & 0x3f)), out += char(0x80 | (cp & 0x3f)); }
}

/// Strict: well-formed UTF-8 (no overlong forms, no surrogates, nothing past U+10FFFF).
constexpr bool ValidUtf8(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        const int n = (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
        if (n < 0 || i + std::size_t(n) >= s.size()) { return false; }
        char32_t cp = c & (n == 1 ? 0x1f : n == 2 ? 0x0f : 0x07);
        for (int k = 1; k <= n; ++k) {
            const unsigned char d = static_cast<unsigned char>(s[i + std::size_t(k)]);
            if ((d & 0xc0) != 0x80) { return false; }
            cp = cp << 6 | (d & 0x3f);
        }
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) { return false; }
        i += std::size_t(n) + 1;
    }
    return true;
}

} // namespace macro
