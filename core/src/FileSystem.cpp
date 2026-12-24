// MemoryMount and the VirtualFileSystem front end. (Uri: Uri.cpp; native directories: DirectoryMount.cpp.)
#include "macro/core/FileSystem.hpp"
#include <algorithm>

namespace macro {

// ---- MemoryMount -------------------------------------------------------------------------

bool MemoryMount::Exists(std::string_view path) const {
    LockGuard lock(m_lock);
    return m_files.contains(path);
}

std::optional<ByteBuffer> MemoryMount::Read(std::string_view path) const {
    LockGuard lock(m_lock);
    auto it = m_files.find(path);
    if (it == m_files.end()) { return std::nullopt; }
    return it->second.data;
}

bool MemoryMount::Write(std::string_view path, const void* data, std::size_t size) {
    if (size > 0 && !data) { return false; }
    const auto* bytes = static_cast<const std::byte*>(data);
    Restore(path, std::span<const std::byte>(bytes, size));
    if (m_observer) { m_observer(path, bytes, size, false); }
    return true;
}

void MemoryMount::Restore(std::string_view path, std::span<const std::byte> data) {
    LockGuard lock(m_lock);
    auto& entry = m_files[std::string(path)]; // (insert: still needs the key)
    entry.data.assign(data.begin(), data.end());
    entry.stamp = ++m_counter;
}

bool MemoryMount::Remove(std::string_view path) {
    {
        LockGuard lock(m_lock);
        if (m_files.erase(std::string(path)) == 0) { return false; } // (erase's heterogeneous overload is libc++-finicky; removal is not hot)
    }
    if (m_observer) { m_observer(path, nullptr, 0, true); }
    return true;
}

std::uint64_t MemoryMount::ModifiedStamp(std::string_view path) const {
    LockGuard lock(m_lock);
    auto it = m_files.find(path);
    return it == m_files.end() ? 0 : it->second.stamp;
}

std::vector<std::string> MemoryMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    LockGuard lock(m_lock);
    for (const auto& [path, entry] : m_files) {
        if (directory.empty() || (path.starts_with(directory) && path.size() > directory.size() && path[directory.size()] == '/')) {
            out.push_back(path);
        }
    }
    std::ranges::sort(out);
    return out;
}

// ---- OverlayMount ------------------------------------------------------------------------

bool OverlayMount::Exists(std::string_view path) const {
    return std::ranges::any_of(m_layers, [&](const auto& l) { return l->Exists(path); });
}

std::optional<ByteBuffer> OverlayMount::Read(std::string_view path) const {
    for (const auto& l : m_layers) {
        if (l->Exists(path)) { return l->Read(path); }
    }
    return std::nullopt;
}

bool OverlayMount::Write(std::string_view path, const void* data, std::size_t size) {
    // The first writable layer owns the write: if it fails (a full disk), report the failure instead of writing
    // into a lower layer, which the overlay's reads would never see above the failed one.
    for (const auto& l : m_layers) {
        if (!l->Writable()) { continue; }
        return l->Write(path, data, size);
    }
    return false;
}

std::uint64_t OverlayMount::ModifiedStamp(std::string_view path) const {
    for (const auto& l : m_layers) {
        if (l->Exists(path)) { return l->ModifiedStamp(path); }
    }
    return 0;
}

std::string OverlayMount::NativePath(std::string_view path) const {
    for (const auto& l : m_layers) {
        if (l->Exists(path)) { return l->NativePath(path); }
    }
    return m_layers.empty() ? std::string{} : m_layers.back()->NativePath(path);
}

std::vector<std::string> OverlayMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    for (const auto& l : m_layers) {
        auto part = l->List(directory);
        out.insert(out.end(), part.begin(), part.end());
    }
    std::ranges::sort(out);
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---- VirtualFileSystem -------------------------------------------------------------------

void VirtualFileSystem::Mount(std::string scheme, std::unique_ptr<IMount> mount) { m_mounts[std::move(scheme)] = std::move(mount); }
void VirtualFileSystem::Unmount(std::string_view scheme) { m_mounts.erase(std::string(scheme)); }

std::unique_ptr<IMount> VirtualFileSystem::Take(std::string_view scheme) {
    auto it = m_mounts.find(std::string(scheme));
    if (it == m_mounts.end()) { return nullptr; }
    std::unique_ptr<IMount> m = std::move(it->second);
    m_mounts.erase(it);
    return m;
}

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

bool VirtualFileSystem::Remove(const Uri& uri) {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m && m->Remove(uri.Path());
}

bool VirtualFileSystem::IsPublic(const Uri& uri) const {
    IMount* m = uri.IsValid() ? GetMount(uri.Scheme()) : nullptr;
    return m && m->Visibility() == FileVisibility::Public;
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
