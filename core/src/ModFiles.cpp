#include "macro/core/mods/ModFiles.hpp"
#include <algorithm>
#include <cstdio>
#include "macro/core/Json.hpp"
#include "macro/core/Utf8Path.hpp"

namespace macro::mods {
namespace fs = std::filesystem;

// C stdio rather than <fstream> (not in every libc++ build, e.g. the web one)
bool ReadFile(const fs::path& path, std::vector<std::uint8_t>& out) {
    std::FILE* f = OpenFileUtf8(Utf8FromPath(path), "rb");
    if (!f) { return false; }
    out.clear();
    std::uint8_t buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) { out.insert(out.end(), buf, buf + n); }
    std::fclose(f);
    return true;
}

std::vector<std::string> SortedFiles(const fs::path& root) {
    std::vector<std::string> files;
#if defined(__wasm__) // no directory listing on the web build: mods come from elsewhere there
    (void)root;
#else
    std::vector<std::pair<fs::path, std::string>> dirs{{root, ""}}; // (no recursive_directory_iterator on every target)
    while (!dirs.empty()) {
        const auto [dir, prefix] = dirs.back();
        dirs.pop_back();
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = prefix + Utf8FromPath(it->path().filename());
            if (it->is_directory(ec)) { dirs.push_back({it->path(), name + "/"}); }
            else if (it->is_regular_file(ec)) { files.push_back(name); }
        }
    }
#endif
    std::sort(files.begin(), files.end());
    return files;
}
/// mod.json without its "signature" member, compact (what a signature covers).
std::string UnsignedManifest(const std::vector<std::uint8_t>& bytes) {
    const Json j = Json::Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::vector<Json::Member> members;
    for (const Json::Member& m : j.Members()) { if (m.first != "signature") { members.push_back(m); } }
    return Json::MakeObject(std::move(members)).Dump();
}

std::vector<std::uint8_t> ModSignedMessage(const std::string& folder) {
    std::vector<std::uint8_t> out;
    for (const std::string& rel : SortedFiles(PathFromUtf8(folder))) {
        std::vector<std::uint8_t> bytes;
        if (!ReadFile(PathFromUtf8(folder) / rel, bytes)) { continue; }
        if (rel == "mod.json") {
            const std::string m = UnsignedManifest(bytes);
            bytes.assign(m.begin(), m.end());
        }
        const std::string header = rel + "\n" + std::to_string(bytes.size()) + "\n";
        out.insert(out.end(), header.begin(), header.end());
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

} // namespace macro::mods
