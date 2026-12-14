// OS-specific locations of per-user folders. Sources: Microsoft KNOWNFOLDERID (FOLDERID_SavedGames exists since
// Vista for exactly this), freedesktop basedir spec 0.8, Apple File System Programming Guide.
#include "macro/runtime/UserFolders.hpp"
#include <cctype>
#include <cstdlib>
#include <memory>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#elif !defined(__wasm__)
#include <cstdio>
#endif

namespace macro {

namespace {

std::string Join(std::string_view a, std::string_view b) {
    std::string out(a);
    if (!out.empty() && out.back() != '/' && out.back() != '\\') { out += '/'; }
    out += b;
    return out;
}

#if defined(_WIN32)
std::string Utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) { return {}; }
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::string KnownFolder(const KNOWNFOLDERID& id) {
    PWSTR path = nullptr;
    std::string out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path))) { out = Utf8(path); }
    CoTaskMemFree(path);
    return out;
}
#elif !defined(__wasm__)
std::string Env(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string{};
}

/// XDG variables must be absolute; relative values are ignored (spec 0.8).
std::string XdgDir(const char* variable, const std::string& home, std::string_view fallback) {
    std::string v = Env(variable);
    return !v.empty() && v.front() == '/' ? v : Join(home, fallback);
}

/// Reads XDG_PICTURES_DIR / XDG_DOCUMENTS_DIR from ~/.config/user-dirs.dirs (written by xdg-user-dirs; the folder
/// names are localised, e.g. "Bilder"), falling back to ~/Pictures.
std::string XdgUserDir(const std::string& configHome, const std::string& home, std::string_view key, std::string_view fallback) {
    if (std::string v = Env(std::string(key).c_str()); !v.empty() && v.front() == '/') { return v; }
    if (std::FILE* f = std::fopen(Join(configHome, "user-dirs.dirs").c_str(), "r")) {
        char line[1024];
        std::string found;
        while (std::fgets(line, sizeof line, f)) {
            std::string_view s(line);
            if (!s.starts_with(key) || s.size() <= key.size() || s[key.size()] != '=') { continue; }
            s.remove_prefix(key.size() + 1);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '"')) { s.remove_suffix(1); }
            if (!s.empty() && s.front() == '"') { s.remove_prefix(1); }
            if (s.starts_with("$HOME")) {
                found = home + std::string(s.substr(5));
            } else if (!s.empty() && s.front() == '/') {
                found = std::string(s);
            }
        }
        std::fclose(f);
        if (!found.empty()) { return found; }
    }
    return Join(home, fallback);
}
#endif

UserFolders PortableLayout(std::string_view root) {
    return {std::string(root), Join(root, "saves"), Join(root, "config"), Join(root, "cache"), Join(root, "logs"),
            Join(root, "mods"), Join(root, "screenshots"), Join(root, "exports")};
}

} // namespace

std::string FolderName(std::string_view name, bool xdgStyle) {
    std::string out;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c >= 0x80 || ch == '-' || ch == '_' || ch == '.') {
            out += xdgStyle && c < 0x80 ? static_cast<char>(std::tolower(c)) : ch;
        } else if (ch == ' ') {
            out += xdgStyle ? '-' : ' ';
        }
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ' || out.front() == '-')) { out.erase(out.begin()); }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ' || out.back() == '-')) { out.pop_back(); }
    return out.empty() ? std::string("MacroEngine") : out;
}

UserFolders ResolveUserFolders(std::string_view organization, std::string_view app, std::string_view portableRoot) {
    if (!portableRoot.empty()) { return PortableLayout(portableRoot); }
#if defined(_WIN32)
    const std::string org = FolderName(organization, false), name = FolderName(app, false);
    const std::string appRel = org == name ? name : Join(org, name);
    const std::string roaming = KnownFolder(FOLDERID_RoamingAppData), local = KnownFolder(FOLDERID_LocalAppData);
    if (roaming.empty() || local.empty()) { return PortableLayout("user"); }
    std::string saved = KnownFolder(FOLDERID_SavedGames), pictures = KnownFolder(FOLDERID_Pictures), documents = KnownFolder(FOLDERID_Documents);
    const std::string root = Join(roaming, appRel);
    return {root,
            saved.empty() ? Join(root, "saves") : Join(saved, appRel),
            Join(root, "config"),
            Join(Join(local, appRel), "cache"),
            Join(Join(local, appRel), "logs"),
            Join(Join(local, appRel), "mods"), // mods can be large: local, not roaming
            Join(pictures.empty() ? root : pictures, name),
            Join(documents.empty() ? root : documents, name)};
#elif defined(__APPLE__)
    (void)organization;
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    if (home.empty()) { return PortableLayout("user"); }
    const std::string name = FolderName(app, false);
    const std::string root = Join(Join(home, "Library/Application Support"), name);
    return {root, Join(root, "saves"), Join(root, "config"), Join(Join(home, "Library/Caches"), name),
            Join(Join(home, "Library/Logs"), name), Join(root, "mods"), Join(Join(home, "Pictures"), name),
            Join(Join(home, "Documents"), name)};
#elif defined(__wasm__)
    (void)organization, (void)app;
    return PortableLayout("user"); // the Web host mounts browser storage instead
#else
    (void)organization;
    const std::string home = Env("HOME");
    if (home.empty()) { return PortableLayout("user"); }
    const std::string name = FolderName(app, true);
    const std::string data = Join(XdgDir("XDG_DATA_HOME", home, ".local/share"), name);
    const std::string configHome = XdgDir("XDG_CONFIG_HOME", home, ".config");
    return {data, Join(data, "saves"), Join(configHome, name), Join(XdgDir("XDG_CACHE_HOME", home, ".cache"), name),
            Join(Join(XdgDir("XDG_STATE_HOME", home, ".local/state"), name), "logs"), Join(data, "mods"),
            Join(XdgUserDir(configHome, home, "XDG_PICTURES_DIR", "Pictures"), FolderName(app, false)),
            Join(XdgUserDir(configHome, home, "XDG_DOCUMENTS_DIR", "Documents"), FolderName(app, false))};
#endif
}

void MountUserFolders(VirtualFileSystem& files, const UserFolders& f) {
    const struct { const char* scheme; const std::string* dir; FileVisibility visibility; } table[] = {
        {"user", &f.user, FileVisibility::Internal},     {"save", &f.save, FileVisibility::Internal},
        {"config", &f.config, FileVisibility::Internal}, {"cache", &f.cache, FileVisibility::Internal},
        {"logs", &f.logs, FileVisibility::Internal},     {"mods", &f.mods, FileVisibility::Internal},
        {"screenshots", &f.screenshots, FileVisibility::Public}, {"exports", &f.exports, FileVisibility::Public},
    };
    for (const auto& e : table) {
        if (!files.GetMount(e.scheme)) { files.Mount(e.scheme, std::make_unique<DirectoryMount>(*e.dir, true, e.visibility)); }
    }
}

} // namespace macro
