#include "macro/core/Assets.hpp"
#include <algorithm>
#include <cctype>
#include "macro/core/Log.hpp"

namespace macro {

namespace {
std::string Lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
} // namespace

AssetManager::AssetManager(VirtualFileSystem& vfs, Logger& logger) : m_vfs(vfs), m_logger(logger) {}

void AssetManager::RegisterLoader(std::unique_ptr<IAssetLoader> loader) {
    if (!loader) { return; }
    const TypeId type = loader->AssetType();
    m_logger.Debug("Assets", "Registered loader '{}'", loader->DebugName());
    m_loaders[type] = std::move(loader);
}

void AssetManager::UnregisterLoader(TypeId type) {
    // Objects created by this loader must be dropped before its code goes away.
    for (auto& e : m_entries) {
        if (e.type == type) { e.object.reset(); e.state = AssetState::Unloaded; }
    }
    m_loaders.erase(type);
}

IAssetLoader* AssetManager::FindLoader(TypeId type) const noexcept {
    auto it = m_loaders.find(type);
    return it == m_loaders.end() ? nullptr : it->second.get();
}

IAssetLoader* AssetManager::FindLoaderByExtension(std::string_view ext) const noexcept {
    const std::string lower = Lower(ext);
    for (const auto& [type, loader] : m_loaders) {
        for (const auto& e : loader->Extensions()) { if (e == lower) { return loader.get(); } }
    }
    return nullptr;
}

void AssetManager::LoadInto(Entry& entry, IAssetLoader& loader) {
    entry.stamp = m_vfs.ModifiedStamp(entry.uri);
    if (auto bytes = m_vfs.ReadBytes(entry.uri)) {
        if (auto object = loader.Load(*bytes, entry.uri)) {
            entry.object = std::move(object);
            entry.state = AssetState::Loaded;
            return;
        }
        m_logger.Error("Assets", "Failed to decode '{}' - using fallback", entry.uri.ToString());
        entry.state = AssetState::Failed;
    } else {
        m_logger.Warn("Assets", "Missing asset '{}' - using fallback", entry.uri.ToString());
        entry.state = AssetState::Missing;
    }
    entry.object = loader.CreateFallback(entry.uri);
}

AssetId AssetManager::LoadErased(TypeId type, const Uri& uri) {
    const std::string key = uri.ToString();
    if (auto it = m_byUri.find(key); it != m_byUri.end()) {
        Entry& existing = m_entries[it->second];
        if (existing.type != type) {
            m_logger.Error("Assets", "'{}' requested as a different asset type", key);
            return kInvalidAsset;
        }
        // Dropped when its loader was unregistered (e.g. the game library that owns the loader was
        // hot-reloaded): load it again now that a loader is back.
        if (!existing.object) {
            if (IAssetLoader* loader = FindLoader(type)) { LoadInto(existing, *loader); }
        }
        return it->second;
    }
    IAssetLoader* loader = FindLoader(type);
    if (!loader) {
        m_logger.Error("Assets", "No loader registered for '{}'", key);
        return kInvalidAsset;
    }
    Entry entry;
    entry.uri = uri;
    entry.type = type;
    LoadInto(entry, *loader);
    const auto id = static_cast<AssetId>(m_entries.size());
    m_entries.push_back(std::move(entry));
    m_byUri.emplace(key, id);
    return id;
}

AssetId AssetManager::InsertErased(TypeId type, const Uri& uri, std::shared_ptr<void> object) {
    const std::string key = uri.ToString();
    if (auto it = m_byUri.find(key); it != m_byUri.end()) {
        Entry& existing = m_entries[it->second];
        existing.type = type;
        existing.object = std::move(object);
        existing.state = AssetState::Loaded;
        return it->second;
    }
    Entry entry{uri, type, std::move(object), AssetState::Loaded, 0};
    const auto id = static_cast<AssetId>(m_entries.size());
    m_entries.push_back(std::move(entry));
    m_byUri.emplace(key, id);
    return id;
}

void* AssetManager::GetErased(TypeId type, AssetId id) const noexcept {
    if (id == kInvalidAsset || id >= m_entries.size()) { return nullptr; }
    const Entry& e = m_entries[id];
    return e.type == type ? e.object.get() : nullptr;
}

AssetState AssetManager::State(AssetId id) const noexcept {
    return (id == kInvalidAsset || id >= m_entries.size()) ? AssetState::Unloaded : m_entries[id].state;
}

std::size_t AssetManager::Preload(const std::vector<std::string>& uris) {
    std::size_t loaded = 0;
    for (const auto& text : uris) {
        const Uri uri{text};
        IAssetLoader* loader = FindLoaderByExtension(uri.Extension());
        if (!loader) {
            m_logger.Warn("Assets", "Preload: no loader for extension of '{}'", text);
            continue;
        }
        if (LoadErased(loader->AssetType(), uri) != kInvalidAsset) { ++loaded; }
    }
    return loaded;
}

std::size_t AssetManager::PreloadManifest(const Uri& manifest) {
    auto text = m_vfs.ReadText(manifest);
    if (!text) {
        m_logger.Warn("Assets", "Manifest '{}' not found", manifest.ToString());
        return 0;
    }
    // Split into lines by hand (std::istringstream would drag iostreams + locales into every binary).
    std::vector<std::string> uris;
    std::string_view rest = *text;
    while (!rest.empty()) {
        const std::size_t eol = rest.find('\n');
        const std::string_view line = rest.substr(0, eol);
        rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 1);
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string_view::npos || line[first] == '#') { continue; }
        const auto last = line.find_last_not_of(" \t\r");
        uris.emplace_back(line.substr(first, last - first + 1));
    }
    return Preload(uris);
}

std::size_t AssetManager::PollHotReload() {
    std::size_t reloaded = 0;
    for (std::size_t i = 1; i < m_entries.size(); ++i) {
        Entry& e = m_entries[i];
        if (e.state == AssetState::Unloaded && !e.object) { continue; }
        const std::uint64_t stamp = m_vfs.ModifiedStamp(e.uri);
        if (stamp == 0 || stamp == e.stamp) { continue; }
        if (IAssetLoader* loader = FindLoader(e.type)) {
            LoadInto(e, *loader);
            m_logger.Info("Assets", "Hot-reloaded '{}'", e.uri.ToString());
            ++reloaded;
        }
    }
    return reloaded;
}

void AssetManager::ReleaseAll() {
    m_entries.resize(1);
    m_byUri.clear();
}

} // namespace macro
