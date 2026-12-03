#pragma once
// Virtual file system addressed by URIs instead of OS paths.
//
//   game://textures/car.png     -> the running game's asset folder (or pack, or embedded data)
//   engine://fonts/debug.png    -> assets shipped with the engine
//   user://settings.cfg         -> per-user writable directory
//   mem://generated/track.bin   -> in-memory files (generated or embedded)
//
// Paths always use '/', are case-preserving and may not escape their mount ("..").
// Each scheme is backed by an IMount, so a folder on disk, a zip pack or a WebAssembly preload
// bundle are interchangeable and game code never sees an OS path.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace macro {

using ByteBuffer = std::vector<std::byte>;

class Uri {
public:
    Uri() = default;
    /// Parses "scheme://path". Text without a scheme defaults to `game://`.
    explicit Uri(std::string_view text);

    const std::string& Scheme() const noexcept { return m_scheme; }
    const std::string& Path() const noexcept { return m_path; }
    std::string ToString() const { return m_scheme + "://" + m_path; }
    std::string_view Extension() const noexcept;
    bool IsValid() const noexcept { return m_valid; }

    bool operator==(const Uri&) const = default;

    /// Normalises a relative path: collapses "//" and ".", rejects "..". Returns nullopt on escape.
    static std::optional<std::string> NormalizePath(std::string_view path);

private:
    std::string m_scheme;
    std::string m_path;
    bool m_valid = false;
};

/// A source of files for one URI scheme.
class IMount {
public:
    virtual ~IMount() = default;
    virtual bool Exists(std::string_view path) const = 0;
    virtual std::optional<ByteBuffer> Read(std::string_view path) const = 0;
    virtual bool Write(std::string_view path, const void* data, std::size_t size) = 0;
    /// Monotonic modification stamp, 0 if unknown. Used for hot reload of assets and game modules.
    virtual std::uint64_t ModifiedStamp(std::string_view path) const = 0;
    /// Native path for the rare APIs that need one (dynamic library loading). Empty if not on disk.
    virtual std::string NativePath(std::string_view path) const { (void)path; return {}; }
    virtual std::vector<std::string> List(std::string_view directory) const = 0;
};

/// Mount backed by a directory on the native file system (std::filesystem; portable incl. Emscripten MEMFS).
class DirectoryMount final : public IMount {
public:
    explicit DirectoryMount(std::string rootDirectory, bool writable = false);
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::string NativePath(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;

private:
    std::string m_root;
    bool m_writable;
};

/// Mount kept entirely in memory (embedded data, procedurally generated files, tests).
class MemoryMount final : public IMount {
public:
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;

private:
    struct Entry { ByteBuffer data; std::uint64_t stamp = 0; };
    std::unordered_map<std::string, Entry> m_files;
    std::uint64_t m_counter = 0;
};

class VirtualFileSystem {
public:
    void Mount(std::string scheme, std::unique_ptr<IMount> mount);
    void Unmount(std::string_view scheme);
    IMount* GetMount(std::string_view scheme) const;

    bool Exists(const Uri& uri) const;
    std::optional<ByteBuffer> ReadBytes(const Uri& uri) const;
    std::optional<std::string> ReadText(const Uri& uri) const;
    bool Write(const Uri& uri, const void* data, std::size_t size);
    bool WriteText(const Uri& uri, std::string_view text) { return Write(uri, text.data(), text.size()); }
    std::uint64_t ModifiedStamp(const Uri& uri) const;
    std::string NativePath(const Uri& uri) const;
    std::vector<std::string> List(const Uri& directory) const;

private:
    std::unordered_map<std::string, std::unique_ptr<IMount>> m_mounts;
};

} // namespace macro
