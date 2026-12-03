#include "macro/core/FileSystem.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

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
        if (!part.empty() && part != ".") {
            if (!out.empty()) { out += '/'; }
            out.append(part);
        }
        i = j + 1;
    }
    return out;
}

// ---- DirectoryMount ----------------------------------------------------------------------

DirectoryMount::DirectoryMount(std::string rootDirectory, bool writable) : m_root(std::move(rootDirectory)), m_writable(writable) {}

std::string DirectoryMount::NativePath(std::string_view path) const {
    return (fs::path(m_root) / fs::path(std::string(path))).lexically_normal().string();
}

bool DirectoryMount::Exists(std::string_view path) const {
    std::error_code ec;
    return fs::is_regular_file(NativePath(path), ec);
}

std::optional<ByteBuffer> DirectoryMount::Read(std::string_view path) const {
    std::ifstream file(NativePath(path), std::ios::binary | std::ios::ate);
    if (!file) { return std::nullopt; }
    const auto size = static_cast<std::size_t>(file.tellg());
    ByteBuffer data(size);
    file.seekg(0);
    if (size > 0 && !file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size))) { return std::nullopt; }
    return data;
}

bool DirectoryMount::Write(std::string_view path, const void* data, std::size_t size) {
    if (!m_writable) { return false; }
    const fs::path native = NativePath(path);
    std::error_code ec;
    fs::create_directories(native.parent_path(), ec);
    std::ofstream file(native, std::ios::binary | std::ios::trunc);
    if (!file) { return false; }
    file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(file);
}

std::uint64_t DirectoryMount::ModifiedStamp(std::string_view path) const {
    std::error_code ec;
    const auto t = fs::last_write_time(NativePath(path), ec);
    if (ec) { return 0; }
    return static_cast<std::uint64_t>(t.time_since_epoch().count());
}

std::vector<std::string> DirectoryMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(NativePath(directory), ec)) {
        std::string rel = std::string(directory);
        if (!rel.empty()) { rel += '/'; }
        out.push_back(rel + entry.path().filename().string());
    }
    std::ranges::sort(out);
    return out;
}

// ---- MemoryMount -------------------------------------------------------------------------

bool MemoryMount::Exists(std::string_view path) const { return m_files.contains(std::string(path)); }

std::optional<ByteBuffer> MemoryMount::Read(std::string_view path) const {
    auto it = m_files.find(std::string(path));
    if (it == m_files.end()) { return std::nullopt; }
    return it->second.data;
}

bool MemoryMount::Write(std::string_view path, const void* data, std::size_t size) {
    auto& entry = m_files[std::string(path)];
    const auto* bytes = static_cast<const std::byte*>(data);
    entry.data.assign(bytes, bytes + size);
    entry.stamp = ++m_counter;
    return true;
}

std::uint64_t MemoryMount::ModifiedStamp(std::string_view path) const {
    auto it = m_files.find(std::string(path));
    return it == m_files.end() ? 0 : it->second.stamp;
}

std::vector<std::string> MemoryMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    for (const auto& [path, entry] : m_files) {
        if (directory.empty() || (path.starts_with(directory) && path.size() > directory.size() && path[directory.size()] == '/')) {
            out.push_back(path);
        }
    }
    std::ranges::sort(out);
    return out;
}

// ---- VirtualFileSystem -------------------------------------------------------------------

void VirtualFileSystem::Mount(std::string scheme, std::unique_ptr<IMount> mount) { m_mounts[std::move(scheme)] = std::move(mount); }
void VirtualFileSystem::Unmount(std::string_view scheme) { m_mounts.erase(std::string(scheme)); }

IMount* VirtualFileSystem::GetMount(std::string_view scheme) const {
    auto it = m_mounts.find(std::string(scheme));
    return it == m_mounts.end() ? nullptr : it->second.get();
}

bool VirtualFileSystem::Exists(const Uri& uri) const {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m && m->Exists(uri.Path());
}

std::optional<ByteBuffer> VirtualFileSystem::ReadBytes(const Uri& uri) const {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m ? m->Read(uri.Path()) : std::nullopt;
}

std::optional<std::string> VirtualFileSystem::ReadText(const Uri& uri) const {
    auto bytes = ReadBytes(uri);
    if (!bytes) { return std::nullopt; }
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

bool VirtualFileSystem::Write(const Uri& uri, const void* data, std::size_t size) {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m && m->Write(uri.Path(), data, size);
}

std::uint64_t VirtualFileSystem::ModifiedStamp(const Uri& uri) const {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m ? m->ModifiedStamp(uri.Path()) : 0;
}

std::string VirtualFileSystem::NativePath(const Uri& uri) const {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m ? m->NativePath(uri.Path()) : std::string{};
}

std::vector<std::string> VirtualFileSystem::List(const Uri& directory) const {
    IMount* m = directory.IsValid() ? GetMount(directory.Scheme()) : nullptr;
    return m ? m->List(directory.Path()) : std::vector<std::string>{};
}

} // namespace macro
