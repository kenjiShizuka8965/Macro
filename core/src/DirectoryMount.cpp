// DirectoryMount: the only part of the VFS that touches the native file system. Kept in its own
// translation unit so binaries that only *use* the VFS (game libraries) do not link std::filesystem.
#include <algorithm>
#include "macro/core/FileSystem.hpp"
#include "macro/core/Utf8Path.hpp"
#if !defined(__wasm__)
#include <cstdio>
#include <filesystem>
#include <memory>
#endif

#if !defined(__wasm__)
namespace fs = std::filesystem;
namespace {
// C stdio behind RAII instead of <fstream>: same behaviour, without pulling iostreams into every binary.
struct FileCloser { void operator()(std::FILE* f) const noexcept { std::fclose(f); } };
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;
FilePtr OpenFile(const fs::path& path, const char* mode) {
#if defined(_WIN32)
    const std::wstring wmode(mode, mode + std::char_traits<char>::length(mode));
    return FilePtr(_wfopen(path.c_str(), wmode.c_str())); // wide API: non-ASCII paths work on Windows
#else
    return FilePtr(std::fopen(path.c_str(), mode));
#endif
}
} // namespace
#endif

namespace macro {

#if defined(__wasm__)
// ---- DirectoryMount ----------------------------------------------------------------------
// WebAssembly has no native file system (assets arrive through MemoryMount), so the directory
// mount is an inert stub there.

DirectoryMount::DirectoryMount(std::string rootDirectory, bool writable, FileVisibility visibility)
    : m_root(std::move(rootDirectory)), m_writable(writable), m_visibility(visibility) {}
std::string DirectoryMount::NativePath(std::string_view path) const { return m_root + "/" + std::string(path); }
bool DirectoryMount::Exists(std::string_view) const { return false; }
std::optional<ByteBuffer> DirectoryMount::Read(std::string_view) const { return std::nullopt; }
bool DirectoryMount::Write(std::string_view, const void*, std::size_t) { return false; }
bool DirectoryMount::Remove(std::string_view) { return false; }
std::uint64_t DirectoryMount::ModifiedStamp(std::string_view) const { return 0; }
std::vector<std::string> DirectoryMount::List(std::string_view) const { return {}; }

#else
// ---- DirectoryMount ----------------------------------------------------------------------

DirectoryMount::DirectoryMount(std::string rootDirectory, bool writable, FileVisibility visibility)
    : m_root(std::move(rootDirectory)), m_writable(writable), m_visibility(visibility) {}

std::string DirectoryMount::NativePath(std::string_view path) const {
    return Utf8FromPath((PathFromUtf8(m_root) / PathFromUtf8(path)).lexically_normal()); // UTF-8 in, UTF-8 out (Utf8Path.hpp)
}

bool DirectoryMount::Exists(std::string_view path) const {
    std::error_code ec;
    return fs::is_regular_file(PathFromUtf8(NativePath(path)), ec);
}

std::optional<ByteBuffer> DirectoryMount::Read(std::string_view path) const {
    const fs::path native = PathFromUtf8(NativePath(path));
    std::error_code ec;
    if (!fs::is_regular_file(native, ec)) { return std::nullopt; } // directories open "successfully" on POSIX
    const FilePtr file = OpenFile(native, "rb");
    if (!file) { return std::nullopt; }
    // The size comes from the open file itself (not a second lookup by name that could see another file), and is
    // capped: one asset never needs more than 1 GiB (256 MiB on 32-bit / web), a bigger "file" is refused.
    constexpr long long kMaxBytes = sizeof(void*) >= 8 ? (1ll << 30) : (1ll << 28);
    if (std::fseek(file.get(), 0, SEEK_END) != 0) { return std::nullopt; }
    const long long size = static_cast<long long>(std::ftell(file.get()));
    if (size < 0 || size > kMaxBytes || std::fseek(file.get(), 0, SEEK_SET) != 0) { return std::nullopt; }
    ByteBuffer data(static_cast<std::size_t>(size));
    if (size > 0 && std::fread(data.data(), 1, data.size(), file.get()) != data.size()) { return std::nullopt; }
    return data;
}

namespace {
// Write to "<name>.tmp", then rename over the target: readers see either the old or the new file, never a torn
// one (rename is atomic within a folder on POSIX; Windows MoveFileEx replaces in one step on NTFS).
bool WriteFileAtomically(const fs::path& native, const void* data, std::size_t size) {
    std::error_code ec;
    fs::create_directories(native.parent_path(), ec);
    fs::path temp = native;
    temp += ".tmp";
    {
        const FilePtr file = OpenFile(temp, "wb");
        if (!file) { return false; }
        if ((size > 0 && std::fwrite(data, 1, size, file.get()) != size) || std::fflush(file.get()) != 0) {
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, native, ec);
    if (ec) { fs::remove(temp, ec); return false; }
    return true;
}
} // namespace

bool DirectoryMount::Write(std::string_view path, const void* data, std::size_t size) {
    if (!m_writable || (size > 0 && !data)) { return false; }
    return WriteFileAtomically(PathFromUtf8(NativePath(path)), data, size);
}

bool DirectoryMount::Remove(std::string_view path) {
    if (!m_writable) { return false; }
    std::error_code ec;
    return fs::remove(PathFromUtf8(NativePath(path)), ec) && !ec;
}

std::uint64_t DirectoryMount::ModifiedStamp(std::string_view path) const {
    std::error_code ec;
    const auto t = fs::last_write_time(PathFromUtf8(NativePath(path)), ec);
    if (ec) { return 0; }
    return static_cast<std::uint64_t>(t.time_since_epoch().count());
}

std::vector<std::string> DirectoryMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(PathFromUtf8(NativePath(directory)), ec)) {
        std::string rel = std::string(directory);
        if (!rel.empty()) { rel += '/'; }
        out.push_back(rel + Utf8FromPath(entry.path().filename()));
    }
    std::ranges::sort(out);
    return out;
}

#endif // __wasm__

// ---- PickedFileMount ---------------------------------------------------------------------
// Paths are "<n>/<file name>"; the number keeps two picked files with the same name apart.

Uri PickedFileMount::Add(std::string nativePath, bool writable) {
    std::string name = nativePath.substr(nativePath.find_last_of("/\\") + 1);
    const auto safe = Uri::NormalizePath(name);
    const std::string key = std::to_string(m_next++) + "/" + (safe && !safe->empty() ? *safe : std::string("file"));
    m_files[key] = Entry{std::move(nativePath), writable};
    return Uri("picked://" + key);
}

const PickedFileMount::Entry* PickedFileMount::Find(std::string_view path) const {
    auto it = m_files.find(std::string(path));
    return it == m_files.end() ? nullptr : &it->second;
}

std::string PickedFileMount::NativePath(std::string_view path) const {
    const Entry* e = Find(path);
    return e ? e->native : std::string{};
}

std::vector<std::string> PickedFileMount::List(std::string_view) const {
    std::vector<std::string> out;
    for (const auto& kv : m_files) { out.push_back(kv.first); }
    std::ranges::sort(out);
    return out;
}

#if defined(__wasm__)
bool PickedFileMount::Exists(std::string_view) const { return false; }
std::optional<ByteBuffer> PickedFileMount::Read(std::string_view) const { return std::nullopt; }
bool PickedFileMount::Write(std::string_view, const void*, std::size_t) { return false; }
std::uint64_t PickedFileMount::ModifiedStamp(std::string_view) const { return 0; }
#else
bool PickedFileMount::Exists(std::string_view path) const {
    const Entry* e = Find(path);
    std::error_code ec;
    return e && fs::is_regular_file(PathFromUtf8(e->native), ec);
}

std::optional<ByteBuffer> PickedFileMount::Read(std::string_view path) const {
    const Entry* e = Find(path);
    if (!e) { return std::nullopt; }
    const fs::path p = PathFromUtf8(e->native);
    return DirectoryMount(Utf8FromPath(p.parent_path())).Read(Utf8FromPath(p.filename()));
}

bool PickedFileMount::Write(std::string_view path, const void* data, std::size_t size) {
    const Entry* e = Find(path);
    return e && e->writable && (size == 0 || data) && WriteFileAtomically(e->native, data, size);
}

std::uint64_t PickedFileMount::ModifiedStamp(std::string_view path) const {
    const Entry* e = Find(path);
    std::error_code ec;
    if (!e) { return 0; }
    const auto t = fs::last_write_time(PathFromUtf8(e->native), ec);
    return ec ? 0 : static_cast<std::uint64_t>(t.time_since_epoch().count());
}
#endif

} // namespace macro
