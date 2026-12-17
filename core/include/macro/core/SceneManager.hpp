#pragma once
// Scenes and streaming on top of AssetManager's background loading.
//   SceneManager: named scenes (an asset manifest + enter / exit callbacks). Request() preloads the next scene's
//     assets in the background while the current one keeps running (or a loading screen shows Progress()), then
//     swaps: exit, release the assets only the old scene used, enter.
//   StreamingGrid: an open world cut into square cells, each with its assets and callbacks; Update(viewer) loads
//     cells within loadRadius and unloads beyond unloadRadius (the gap is hysteresis: no thrashing on a border).
//     Assets shared by cells are counted, released when the last cell lets go.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "macro/core/Assets.hpp"
#include "macro/core/Math3D.hpp"

namespace macro {

struct SceneDesc {
    std::string name;
    std::vector<std::string> assets;    ///< URIs preloaded before entering (types from extensions)
    std::function<void()> enter, exit;  ///< build / tear down the scene's entities
};

class SceneManager {
public:
    explicit SceneManager(AssetManager& assets) : m_assets(assets) {}
    void Register(SceneDesc scene) { m_scenes[scene.name] = std::move(scene); }
    /// Starts loading `name`; the swap happens in a later Update() once every asset is in. False if unknown.
    bool Request(const std::string& name) {
        const auto it = m_scenes.find(name);
        if (it == m_scenes.end()) { return false; }
        m_target = name, m_targetIds.clear();
        for (const std::string& uri : it->second.assets) {
            if (const AssetId id = m_assets.LoadAsyncByExtension(uri); id != kInvalidAsset) { m_targetIds.push_back(id); }
        }
        return true;
    }
    /// Once per frame: pumps background loads; swaps scenes when the requested one is ready.
    void Update(double budgetMs = 2.0) {
        m_assets.PumpAsync(budgetMs);
        if (m_target.empty() || Progress() < 1.0f) { return; }
        const SceneDesc& next = m_scenes[m_target];
        if (!m_current.empty()) {
            const SceneDesc& old = m_scenes[m_current];
            if (old.exit) { old.exit(); }
            for (AssetId id : m_currentIds) { // release what the new scene does not use
                if (std::find(m_targetIds.begin(), m_targetIds.end(), id) == m_targetIds.end()) { m_assets.Release(id); }
            }
        }
        m_current = m_target, m_currentIds = std::move(m_targetIds), m_target.clear(), m_targetIds.clear();
        if (next.enter) { next.enter(); }
    }
    /// Share of the requested scene's assets loaded (1 when nothing is loading).
    float Progress() const {
        if (m_targetIds.empty()) { return 1.0f; }
        std::size_t ready = 0;
        for (AssetId id : m_targetIds) { ready += m_assets.State(id) != AssetState::Loading ? 1 : 0; }
        return float(ready) / float(m_targetIds.size());
    }
    const std::string& Current() const { return m_current; }
    bool Loading() const { return !m_target.empty(); }

private:
    AssetManager& m_assets;
    std::map<std::string, SceneDesc> m_scenes;
    std::string m_current, m_target;
    std::vector<AssetId> m_currentIds, m_targetIds;
};

struct StreamingCell {
    std::vector<std::string> assets;
    std::function<void()> load, unload; ///< spawn / despawn the cell's entities (called once its assets are in / on unload)
};

class StreamingGrid {
public:
    StreamingGrid(AssetManager& assets, float cellSize, float loadRadius, float unloadRadius)
        : m_assets(assets), m_cellSize(cellSize), m_load(loadRadius), m_unload(std::max(unloadRadius, loadRadius)) {}
    void SetCell(int x, int z, StreamingCell cell) { m_cells[Key(x, z)].desc = std::move(cell); }
    /// Once per frame with the viewer's position (x, z plane).
    void Update(Vec3 viewer, double budgetMs = 2.0) {
        m_assets.PumpAsync(budgetMs);
        // Decide per cell first and run the load / unload callbacks after the map loop: a callback may add a cell
        // (SetCell) or remove one, which would invalidate the iterator it is called from.
        std::vector<std::uint64_t> toLoad, toUnload;
        for (auto& [key, cell] : m_cells) {
            const int x = int(std::int32_t(key >> 32)), z = int(std::int32_t(key & 0xffffffffu));
            const float cx = (float(x) + 0.5f) * m_cellSize - viewer.x, cz = (float(z) + 0.5f) * m_cellSize - viewer.z;
            const float d = std::sqrt(cx * cx + cz * cz);
            if (!cell.requested && d <= m_load) {
                cell.requested = true, cell.ids.clear();
                for (const std::string& uri : cell.desc.assets) {
                    const AssetId id = m_assets.LoadAsyncByExtension(uri);
                    if (id != kInvalidAsset) { cell.ids.push_back(id), ++m_refs[id]; }
                }
            } else if (cell.requested && d > m_unload) {
                cell.requested = false, toUnload.push_back(key); // (ids released below, after the unload callback)
            }
            if (cell.requested && !cell.live) {
                bool ready = true;
                for (AssetId id : cell.ids) { ready = ready && m_assets.State(id) != AssetState::Loading; }
                if (ready) { cell.live = true, toLoad.push_back(key); }
            }
        }
        for (const std::uint64_t key : toUnload) { // the cell still exists (only callbacks add / remove cells)
            const auto it = m_cells.find(key);
            if (it == m_cells.end() || !it->second.requested) { continue; } // a callback already handled it
            Cell& cell = it->second;
            if (cell.live && cell.desc.unload) { cell.desc.unload(); }
            for (AssetId id : cell.ids) {
                if (--m_refs[id] == 0) { m_assets.Release(id), m_refs.erase(id); }
            }
            cell.requested = cell.live = false, cell.ids.clear();
        }
        for (const std::uint64_t key : toLoad) {
            if (const auto it = m_cells.find(key); it != m_cells.end() && it->second.live && it->second.desc.load) { it->second.desc.load(); }
        }
    }
    std::size_t LiveCells() const {
        std::size_t n = 0;
        for (const auto& [key, cell] : m_cells) { n += cell.live ? 1 : 0; }
        return n;
    }
    bool Live(int x, int z) const {
        const auto it = m_cells.find(Key(x, z));
        return it != m_cells.end() && it->second.live;
    }

private:
    struct Cell { StreamingCell desc; bool requested = false, live = false; std::vector<AssetId> ids; };
    static std::uint64_t Key(int x, int z) { return std::uint64_t(std::uint32_t(x)) << 32 | std::uint32_t(z); }
    AssetManager& m_assets;
    float m_cellSize, m_load, m_unload;
    std::unordered_map<std::uint64_t, Cell> m_cells;
    std::unordered_map<AssetId, int> m_refs;
};

} // namespace macro
