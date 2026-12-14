// Uri lives in its own translation unit: game libraries use URIs constantly, and linking this object
// must not drag the native file-system code (std::filesystem) of FileSystem.cpp into them.
#include <algorithm>
#include <cctype>
#include "macro/core/FileSystem.hpp"

namespace macro {

Uri::Uri(std::string_view text) {
    std::string_view scheme = "game";
    std::string_view path = text;
    if (const auto sep = text.find("://"); sep != std::string_view::npos) {
        scheme = text.substr(0, sep);
        path = text.substr(sep + 3);
    }
    m_scheme.assign(scheme);
    std::ranges::transform(m_scheme, m_scheme.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (auto normalized = NormalizePath(path)) {
        m_path = std::move(*normalized);
        m_valid = !m_scheme.empty();
    }
}

std::string_view Uri::Extension() const noexcept {
    const auto dot = m_path.rfind('.');
    const auto slash = m_path.rfind('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) { return {}; }
    return std::string_view(m_path).substr(dot + 1);
}

std::optional<std::string> Uri::NormalizePath(std::string_view path) {
    std::string out;
    std::size_t i = 0;
    while (i <= path.size()) {
        std::size_t j = path.find_first_of("/\\", i);
        if (j == std::string_view::npos) { j = path.size(); }
        const std::string_view part = path.substr(i, j - i);
        if (part == "..") { return std::nullopt; }
        // ':' would let "C:/..." or "C:file" escape the mount on Windows (drive-relative paths); NUL and
        // control characters truncate or confuse native APIs.
        for (const char c : part) {
            if (c == ':' || static_cast<unsigned char>(c) < 0x20) { return std::nullopt; }
        }
        if (!part.empty() && part != ".") {
            if (!out.empty()) { out += '/'; }
            out.append(part);
        }
        i = j + 1;
    }
    return out;
}

} // namespace macro
