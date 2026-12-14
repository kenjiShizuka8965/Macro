#pragma once
// Generic asset manager. Knows nothing about textures or sounds: modules register IAssetLoader
// implementations for their own asset types (render -> Texture, audio -> SoundClip, ...).
//
// * Assets are addressed by URI and cached: loading the same URI twice returns the same handle.
// * Handles are small POD values, safe to store in ECS components and across DLL reloads.
// * A failed load never returns "nothing": the loader supplies a *fallback* (magenta/black
//   checkerboard texture, error beep, ...) and the asset is flagged as missing, Source-engine style.
// * Preload() / manifests front-load assets; PollHotReload() reloads files changed on disk in place,
//   so existing handles see the new data.
#include "macro/core/NonCopyable.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "macro/core/FileSystem.hpp"
#include "macro/core/Hash.hpp"

namespace macro {

class Logger;

using AssetId = std::uint32_t;
inline constexpr AssetId kInvalidAsset = 0;

/// Typed, trivially copyable handle to a cached asset.
template <typename T>
struct AssetHandle {
    AssetId id = kInvalidAsset;
    constexpr bool IsValid() const noexcept { return id != kInvalidAsset; }
    constexpr bool operator==(const AssetHandle&) const noexcept = default;
};

enum class AssetState : std::uint8_t { Unloaded, Loaded, Missing, Failed };

/// Implemented by modules for each asset type they own.
class IAssetLoader : public NonCopyable {
public:
    virtual ~IAssetLoader() = default;
    virtual TypeId AssetType() const = 0;
    virtual std::string_view DebugName() const = 0;
    /// File extensions handled (lower-case, without dot), used for untyped preloading.
    virtual std::vector<std::string> Extensions() const = 0;
    /// Builds the asset object from file bytes. Returns nullptr on failure.
    virtual std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri& uri) = 0;
    /// Procedurally generated replacement used when a file is missing or corrupt.
    virtual std::shared_ptr<void> CreateFallback(const Uri& uri) = 0;
};

class AssetManager {
public:
    AssetManager(VirtualFileSystem& vfs, Logger& logger);

    void RegisterLoader(std::unique_ptr<IAssetLoader> loader);
    void UnregisterLoader(TypeId type);

    template <typename T>
    AssetHandle<T> Load(std::string_view uri) { return {LoadErased(TypeIdOf<T>(), Uri{uri})}; }
    /// Registers an asset object created in code (e.g. a procedurally drawn texture) under a mem:// URI.
    template <typename T>
    AssetHandle<T> Insert(std::string_view uri, std::shared_ptr<T> object) {
        return {InsertErased(TypeIdOf<T>(), Uri{uri}, std::static_pointer_cast<void>(std::move(object)))};
    }
    template <typename T>
    T* Get(AssetHandle<T> handle) const noexcept { return static_cast<T*>(GetErased(TypeIdOf<T>(), handle.id)); }

    /// Loads (or queues) every URI; types are inferred from loader extensions.
    std::size_t Preload(const std::vector<std::string>& uris);
    /// Reads a text manifest (one URI per line, '#' comments) and preloads it.
    std::size_t PreloadManifest(const Uri& manifest);
    /// Re-reads assets whose files changed on disk. Returns number reloaded.
    std::size_t PollHotReload();

    AssetState State(AssetId id) const noexcept;
    bool IsMissing(AssetId id) const noexcept { return State(id) == AssetState::Missing; }
    std::size_t Count() const noexcept { return m_entries.size() - 1; }
    void ReleaseAll(); ///< drops every cached object (handles become invalid -> fallback)

private:
    struct Entry {
        Uri uri;
        TypeId type = 0;
        std::shared_ptr<void> object;
        AssetState state = AssetState::Unloaded;
        std::uint64_t stamp = 0;
    };
    AssetId LoadErased(TypeId type, const Uri& uri);
    AssetId InsertErased(TypeId type, const Uri& uri, std::shared_ptr<void> object);
    void* GetErased(TypeId type, AssetId id) const noexcept;
    IAssetLoader* FindLoader(TypeId type) const noexcept;
    IAssetLoader* FindLoaderByExtension(std::string_view ext) const noexcept;
    void LoadInto(Entry& entry, IAssetLoader& loader);

    VirtualFileSystem& m_vfs;
    Logger& m_logger;
    std::unordered_map<TypeId, std::unique_ptr<IAssetLoader>> m_loaders;
    std::vector<Entry> m_entries{Entry{}}; // index 0 = invalid
    std::unordered_map<std::string, AssetId> m_byUri;
};

} // namespace macro
