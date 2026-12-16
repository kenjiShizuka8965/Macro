#include "macro/core/Assets.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>

#include "macro/core/Threading.hpp"
#if MACRO_HAS_STD_THREADS
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#endif
#include "macro/core/Log.hpp"

namespace macro {

namespace {
std::string Lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}
} // namespace

// Background loading: one loader thread reads files (and runs IAssetLoader::Decode); PumpAsync finishes on the main
// thread. Jobs carry everything they need, so entries can move (m_entries grows) while a job is in flight.
#if MACRO_HAS_STD_THREADS
struct AssetManager::Async {
    struct Job { AssetId id; Uri uri; IAssetLoader* loader; std::optional<ByteBuffer> bytes; std::shared_ptr<void> decoded; bool tried = false; };
    std::mutex mutex;
    std::condition_variable wake, idle;
    IAssetLoader* busy = nullptr; ///< the loader the worker is decoding with right now
    std::deque<Job> todo, done;
    bool stop = false;
    std::thread thread;
    std::size_t inFlight = 0;
};
#else
struct AssetManager::Async {}; // (no threads, e.g. the web build: LoadAsync loads at once)
#endif

AssetManager::AssetManager(VirtualFileSystem& vfs, Logger& logger) : m_vfs(vfs), m_logger(logger) {}

AssetManager::~AssetManager() {
#if MACRO_HAS_STD_THREADS
    if (m_async) {
        {
            std::lock_guard lock(m_async->mutex);
            m_async->stop = true;
        }
        m_async->wake.notify_all();
        if (m_async->thread.joinable()) { m_async->thread.join(); }
    }
#endif
}

AssetId AssetManager::LoadAsyncErased(TypeId type, const Uri& uri) {
    const std::string key = uri.ToString();
    if (auto it = m_byUri.find(key); it != m_byUri.end()) {
        Entry& existing = m_entries[it->second];
        if (existing.type != type) { m_logger.Error("Assets", "'{}' requested as a different asset type", key); return kInvalidAsset; }
        if (existing.object || existing.state == AssetState::Loading) { return it->second; }
    }
    IAssetLoader* loader = FindLoader(type);
    if (!loader) { m_logger.Error("Assets", "No loader registered for '{}'", key); return kInvalidAsset; }
    AssetId id;
    if (auto it = m_byUri.find(key); it != m_byUri.end()) {
        id = it->second;
    } else {
        Entry entry;
        entry.uri = uri, entry.type = type;
        id = static_cast<AssetId>(m_entries.size());
        m_entries.push_back(std::move(entry));
        m_byUri.emplace(key, id);
    }
    Entry& e = m_entries[id];
#if !MACRO_HAS_STD_THREADS
    LoadInto(e, *loader);
    return id;
#else
    e.state = AssetState::Loading, e.object = loader->CreateFallback(uri), e.stamp = m_vfs.ModifiedStamp(uri);
    if (!m_async) {
        m_async = std::make_unique<Async>();
        m_async->thread = std::thread([this] {
            Async& a = *m_async;
            for (;;) {
                Async::Job job;
                {
                    std::unique_lock lock(a.mutex);
                    a.wake.wait(lock, [&] { return a.stop || !a.todo.empty(); });
                    if (a.stop) { return; }
                    job = std::move(a.todo.front());
                    a.todo.pop_front();
                    a.busy = job.loader;
                }
                job.bytes = m_vfs.ReadBytes(job.uri);
                if (job.bytes) { job.decoded = job.loader->Decode(*job.bytes, job.uri), job.tried = true; }
                std::lock_guard lock(a.mutex);
                a.done.push_back(std::move(job));
                a.busy = nullptr;
                a.idle.notify_all();
            }
        });
    }
    {
        std::lock_guard lock(m_async->mutex);
        m_async->todo.push_back({id, uri, loader, std::nullopt, nullptr, false});
        ++m_async->inFlight;
    }
    m_async->wake.notify_one();
    return id;
#endif
}

AssetId AssetManager::LoadAsyncByExtension(std::string_view uri) {
    const Uri u{uri};
    const std::string path = u.ToString();
    const std::size_t dot = path.find_last_of('.');
    IAssetLoader* loader = dot == std::string::npos ? nullptr : FindLoaderByExtension(path.substr(dot + 1));
    if (!loader) { m_logger.Warn("Assets", "No loader for '{}'", path); return kInvalidAsset; }
    return LoadAsyncErased(loader->AssetType(), u);
}

std::size_t AssetManager::PumpAsync(double budgetMs) {
#if !MACRO_HAS_STD_THREADS
    (void)budgetMs;
    return 0;
#else
    if (!m_async) { return 0; }
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        Async::Job job;
        {
            std::lock_guard lock(m_async->mutex);
            if (m_async->done.empty()) { break; }
            job = std::move(m_async->done.front());
            m_async->done.pop_front();
            --m_async->inFlight;
        }
        if (job.id < m_entries.size() && m_entries[job.id].state == AssetState::Loading && FindLoader(m_entries[job.id].type) == job.loader) {
            Entry& e = m_entries[job.id];
            std::shared_ptr<void> object;
            if (!job.bytes) {
                m_logger.Warn("Assets", "Missing asset '{}' - using fallback", job.uri.ToString());
                e.state = AssetState::Missing;
            } else {
                object = job.decoded ? job.loader->Finish(std::move(job.decoded), job.uri) : job.loader->Load(*job.bytes, job.uri);
                if (object) { e.object = std::move(object), e.state = AssetState::Loaded; }
                else { m_logger.Error("Assets", "Failed to decode '{}' - using fallback", job.uri.ToString()), e.state = AssetState::Failed; }
            }
        }
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() > budgetMs) { break; }
    }
    std::lock_guard lock(m_async->mutex);
    return m_async->inFlight;
#endif
}

void AssetManager::Release(AssetId id) {
    if (id == kInvalidAsset || id >= m_entries.size()) { return; }
    m_entries[id].object.reset(), m_entries[id].state = AssetState::Unloaded;
}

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
#if MACRO_HAS_STD_THREADS
    // Background jobs hold the raw loader: drop its queued and finished jobs and wait out the one being decoded.
    if (auto it = m_loaders.find(type); it != m_loaders.end() && m_async) {
        IAssetLoader* loader = it->second.get();
        std::unique_lock lock(m_async->mutex);
        for (auto* q : {&m_async->todo, &m_async->done}) {
            const auto before = q->size();
            std::erase_if(*q, [&](const Async::Job& j) { return j.loader == loader; });
            m_async->inFlight -= before - q->size();
        }
        m_async->idle.wait(lock, [&] { return m_async->busy != loader; });
        std::erase_if(m_async->done, [&](const Async::Job& j) { return j.loader == loader && (--m_async->inFlight, true); });
    }
#endif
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
