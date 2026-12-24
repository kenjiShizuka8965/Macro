#pragma once
// Virtual file system addressed by URIs instead of OS paths.
//
//   game://textures/car.png     -> the running game's asset folder (or pack, or embedded data)
//   engine://fonts/debug.png    -> assets shipped with the engine
//   mem://generated/track.bin   -> in-memory files (generated or embedded)
//
// Per-user folders (runtime/UserFolders.hpp picks the OS location; docs/research/UserDataPaths.md):
//   save://slot1.sav            -> saves              (internal: hidden app folder / IndexedDB on the Web)
//   config://settings.txt       -> settings           (internal)
//   cache://shaders/x.bin       -> deletable cache    (internal)
//   logs://engine.log           -> logs               (internal)
//   mods://my_mod/...           -> user-installed mods (internal)
//   user://...                  -> the app's data root (internal; saves and mods live under it)
//   screenshots://shot.png      -> Pictures/<App>     (public: user-visible folder / browser download)
//   exports://replay.json       -> Documents/<App>    (public)
//   picked://1/name.png         -> a file the person chose in an open/save dialog
//
// Paths always use '/', are case-preserving and may not escape their mount ("..").
// Each scheme is backed by an IMount, so a folder on disk, a zip pack or a WebAssembly preload
// bundle are interchangeable and game code never sees an OS path.
#include "macro/core/SpinLock.hpp"
#include "macro/core/NonCopyable.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace macro {
#ifndef MACRO_STRING_HASH_DEFINED
#define MACRO_STRING_HASH_DEFINED
/// Hash / equality that accept string_view keys without constructing a std::string - hot-path lookups
/// (per-frame profiler names, per-request file paths) stop allocating (std::unordered_map transparent lookup).
struct StringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
};
struct StringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};
#endif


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

/// Who a file is for. Internal files are only read back by the game (saves, settings, caches) and live in hidden
/// per-app folders; public files are for the person to take elsewhere (screenshots, exports) and live in
/// user-visible folders, or become a browser download on the Web.
enum class FileVisibility : std::uint8_t { Internal, Public };

/// A source of files for one URI scheme.
class IMount : public NonCopyable {
public:
    virtual ~IMount() = default;
    virtual bool Exists(std::string_view path) const = 0;
    virtual std::optional<ByteBuffer> Read(std::string_view path) const = 0;
    /// Replaces the whole file. Native folders write a temporary file and rename it, so a crash or a full
    /// disk never leaves a half-written save behind.
    virtual bool Write(std::string_view path, const void* data, std::size_t size) = 0;
    /// Whether the mount accepts writes at all (OverlayMount skips the read-only layers and reports the first
    /// writable layer's failure instead of falling through to a lower one). Per-path refusals stay in Write.
    virtual bool Writable() const { return true; }
    virtual bool Remove(std::string_view path) { (void)path; return false; }
    virtual FileVisibility Visibility() const { return FileVisibility::Internal; }
    /// Monotonic modification stamp, 0 if unknown. Used for hot reload of assets and game modules.
    virtual std::uint64_t ModifiedStamp(std::string_view path) const = 0;
    /// Native path for the rare APIs that need one (dynamic library loading). Empty if not on disk.
    virtual std::string NativePath(std::string_view path) const { (void)path; return {}; }
    virtual std::vector<std::string> List(std::string_view directory) const = 0;
};

/// Mount backed by a directory on the native file system (std::filesystem; an inert stub on the Web).
/// Folders are created on the first write, so unused schemes leave nothing behind on disk.
class DirectoryMount final : public IMount {
public:
    explicit DirectoryMount(std::string rootDirectory, bool writable = false, FileVisibility visibility = FileVisibility::Internal);
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    bool Remove(std::string_view path) override;
    FileVisibility Visibility() const override { return m_visibility; }
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::string NativePath(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;
    const std::string& Root() const noexcept { return m_root; }
    bool Writable() const override { return m_writable; } // (OverlayMount picks its write layer by this)

private:
    std::string m_root;
    bool m_writable;
    FileVisibility m_visibility;
};

/// Individual native files the person chose in a file dialog, addressed as `picked://<n>/<file name>`.
/// The game never sees the native path; a file picked for saving is writable, a file picked for opening is not.
class PickedFileMount final : public IMount {
public:
    /// Registers a native file and returns its URI.
    Uri Add(std::string nativePath, bool writable);
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::string NativePath(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;

private:
    struct Entry { std::string native; bool writable = false; };
    const Entry* Find(std::string_view path) const;
    std::unordered_map<std::string, Entry, StringHash, StringEqual> m_files; // (transparent: string_view lookups)
    std::uint32_t m_next = 1;
};

/// Mount kept entirely in memory (embedded data, procedurally generated files, tests). With an observer it
/// becomes a write-through mirror: reads stay synchronous while every change is also handed to slower storage
/// (the Web host persists saves to IndexedDB this way, or triggers a download for public files).
class MemoryMount final : public IMount {
public:
    /// `data` is empty-and-null for a removal.
    using Observer = std::function<void(std::string_view path, const std::byte* data, std::size_t size, bool removed)>;

    explicit MemoryMount(FileVisibility visibility = FileVisibility::Internal, Observer observer = {})
        : m_visibility(visibility), m_observer(std::move(observer)) {}
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    bool Remove(std::string_view path) override;
    FileVisibility Visibility() const override { return m_visibility; }
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;
    /// Writes without notifying the observer (restoring files that came *from* the slower storage).
    void Restore(std::string_view path, std::span<const std::byte> data);

private:
    struct Entry { ByteBuffer data; std::uint64_t stamp = 0; };
    std::unordered_map<std::string, Entry, StringHash, StringEqual> m_files; // (transparent: string_view lookups)
    std::uint64_t m_counter = 0;
    FileVisibility m_visibility;
    Observer m_observer;
    mutable SpinLock m_lock; ///< jobs may read and write files at once (wasm-safe: no std::mutex)
};

/// Several mounts seen as one, searched first to last; writes go to the first writable layer. Used to let
/// mods override game assets (opt-in: EngineConfig::modsOverrideGame).
class OverlayMount final : public IMount {
public:
    explicit OverlayMount(std::vector<std::unique_ptr<IMount>> layers) : m_layers(std::move(layers)) {}
    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override;
    bool Write(std::string_view path, const void* data, std::size_t size) override;
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::string NativePath(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;

private:
    std::vector<std::unique_ptr<IMount>> m_layers;
};

class VirtualFileSystem {
public:
    void Mount(std::string scheme, std::unique_ptr<IMount> mount);
    void Unmount(std::string_view scheme);
    /// Removes a mount and hands it over (to wrap it: mods layer over game://). Null if none.
    std::unique_ptr<IMount> Take(std::string_view scheme);
    IMount* GetMount(std::string_view scheme) const;

    bool Exists(const Uri& uri) const;
    std::optional<ByteBuffer> ReadBytes(const Uri& uri) const;
    std::optional<std::string> ReadText(const Uri& uri) const;
    bool Write(const Uri& uri, const void* data, std::size_t size);
    bool WriteText(const Uri& uri, std::string_view text) { return Write(uri, text.data(), text.size()); }
    bool Remove(const Uri& uri);
    /// True for files meant for the person (screenshots, exports): see FileVisibility.
    bool IsPublic(const Uri& uri) const;
    std::uint64_t ModifiedStamp(const Uri& uri) const;
    std::string NativePath(const Uri& uri) const;
    std::vector<std::string> List(const Uri& directory) const;

private:
    std::unordered_map<std::string, std::unique_ptr<IMount>> m_mounts;
};

} // namespace macro
