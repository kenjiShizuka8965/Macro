#include "macro/core/Utf8Path.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#endif

namespace macro {

std::filesystem::path PathFromUtf8(std::string_view utf8) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string Utf8FromPath(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::FILE* OpenFileUtf8(const std::string& utf8Path, const char* mode) {
#if defined(_WIN32)
    const std::wstring wmode(mode, mode + std::char_traits<char>::length(mode));
    return _wfopen(PathFromUtf8(utf8Path).c_str(), wmode.c_str());
#else
    return std::fopen(utf8Path.c_str(), mode);
#endif
}

bool ReadFileUtf8(const std::string& utf8Path, std::string& out) {
    std::FILE* f = OpenFileUtf8(utf8Path, "rb");
    if (!f) { return false; }
    out.clear();
    char buf[1 << 16];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) { out.append(buf, n); }
    std::fclose(f);
    return true;
}

Utf8Args::Utf8Args(int argc, char** argv) {
#if defined(_WIN32)
    int n = 0;
    if (LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 0; i < n; ++i) { m_args.push_back(Utf8FromPath(std::filesystem::path(wide[i]))); }
        LocalFree(wide);
    }
#endif
    if (m_args.empty()) { for (int i = 0; i < argc; ++i) { m_args.emplace_back(argv[i] ? argv[i] : ""); } }
    for (std::string& a : m_args) { m_ptrs.push_back(a.data()); }
    m_ptrs.push_back(nullptr);
}

} // namespace macro
