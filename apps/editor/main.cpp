// editor: the first Macro scene editor (immediate-mode UI). Entities and their reflected components
// (macro/core/Reflect.hpp), JSON scene files with prefabs (macro/core/SceneFile.hpp), undo / redo, and
// play-in-editor (the scene is saved before play and restored on stop).
//
//   Hierarchy (left): the entity tree (Parent links); + adds an entity, Dup duplicates the selection with its children.
//   Inspector (right): every reflected component of the selection, edited in place; Add component / Remove.
//   Scene view (middle): top-down X / Z view. Click selects; drag the arrows (X red, Z blue) or the square to move
//                        (snapped to 0.5 m with Snap on); right-drag pans, the wheel zooms, F frames the selection.
//   Toolbar: New / Open / Save (the --scene file), Undo / Redo (Ctrl+Z / Ctrl+Y), Play / Pause / Step / Stop.
//   Assets: scenes and prefabs in the editor folder; click a prefab to place a copy.
// Play mode runs the demo systems below (Spinner, Bobber): a game links its own systems instead.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include "macro/core/Components.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/Reflect.hpp"
#include "macro/core/SceneFile.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Tilemap.hpp"
#include "macro/core/Undo.hpp"
#include "macro/core/media/ImageOps.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/ui/Imui.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"

using namespace macro;
namespace fs = std::filesystem;

// demo components (a game registers its own the same way)
struct Spinner { float degreesPerSecond = 90.0f; };
struct Bobber { float height = 0.5f, speed = 2.0f, phase = 0.0f; };
struct Marker { Color color{0.4f, 0.7f, 1.0f, 1.0f}; float radius = 0.35f; };
MACRO_REFLECT(Spinner, degreesPerSecond)
MACRO_REFLECT(Bobber, height, speed, phase)
MACRO_REFLECT(Marker, color, radius)

namespace {

std::string ReadFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
bool WriteFile(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f << text;
    return bool(f);
}

/// The editor's built-in tile set (no art needed to try tiles): 8 x 8 tiles of 16 px. 1 stone, 2 brick (solid),
/// 3 plank (one-way), 4/5 water (animated), 6 lava (hazard), 7 ladder, 8 dirt; 9..55 a grass terrain in
/// tiles::BlobMasks() order (Terrain::Blob47(1, 9)).
ImageRgba8 MakeDemoTiles() {
    constexpr int T = 16, W = 8 * T;
    ImageRgba8 im;
    im.width = W, im.height = W;
    im.rgba.assign(std::size_t(W) * W * 4, 0);
    auto put = [&](int tile, int x, int y, std::uint32_t c) {
        const int i = tile - 1, px = (i % 8) * T + x, py = (i / 8) * T + y;
        std::memcpy(&im.rgba[(std::size_t(py) * W + px) * 4], &c, 4);
    };
    auto rgb = [](int r, int g, int b) { return 0xff000000u | std::uint32_t(r) | (std::uint32_t(g) << 8) | (std::uint32_t(b) << 16); };
    for (int y = 0; y < T; ++y) {
        for (int x = 0; x < T; ++x) {
            const int n = int((std::uint32_t(x * 73 + y * 151) * 2654435761u) >> 28); // per-pixel grain
            put(1, x, y, (x % 8 == 0 || y % 8 == 0) ? rgb(70, 72, 80) : rgb(110 + n, 112 + n, 120 + n));
            put(2, x, y, (y % 4 == 0 || (x + (y / 4) * 4) % 8 == 0) ? rgb(90, 50, 40) : rgb(160 + n, 74, 56));
            if (y < 5) { put(3, x, y, y == 4 || x % 8 == 0 ? rgb(90, 60, 30) : rgb(170 + n, 120, 60)); }
            put(4, x, y, rgb(40, 90 + ((x + y) % 6 < 2 ? 40 : 0), 200));
            put(5, x, y, rgb(40, 90 + ((x - y + 32) % 6 < 2 ? 40 : 0), 200));
            put(6, x, y, rgb(230, 80 + ((x * y) % 7) * 18, 20));
            if (x == 2 || x == 13 || y % 5 == 2) { put(7, x, y, rgb(150, 100, 50)); }
            put(8, x, y, rgb(120 + n, 80 + n, 50));
        }
    }
    const auto masks = tiles::BlobMasks();
    for (std::size_t k = 0; k < masks.size(); ++k) {
        const int m = masks[k], tile = 9 + int(k);
        const bool N = m & 1, E = m & 4, S = m & 16, Wst = m & 64, NE = m & 2, SE = m & 8, SW = m & 32, NW = m & 128;
        for (int y = 0; y < T; ++y) { // image row 0 = north (+y)
            for (int x = 0; x < T; ++x) {
                const int b = 3; // border width
                bool edge = (!N && y < b) || (!S && y >= T - b) || (!Wst && x < b) || (!E && x >= T - b);
                edge = edge || (N && E && !NE && y < b && x >= T - b) || (S && E && !SE && y >= T - b && x >= T - b) ||
                       (S && Wst && !SW && y >= T - b && x < b) || (N && Wst && !NW && y < b && x < b);
                const int n = int((std::uint32_t(x * 31 + y * 17 + int(k)) * 2654435761u) >> 29);
                put(tile, x, y, edge ? rgb(40, 100, 40) : rgb(80 + n * 3, 170 + n * 4, 70));
            }
        }
    }
    return im;
}

class Editor final : public IModule {
public:
    explicit Editor(std::string scenePath) : m_scenePath(std::move(scenePath)) {
        m_opts.readPrefab = [this](std::string_view path) -> std::optional<std::string> { // relative to the scene's folder
            std::error_code ec;
            const fs::path p = Folder() / fs::path(std::string(path));
            if (!fs::is_regular_file(p, ec)) { return std::nullopt; }
            return ReadFile(p);
        };
    }
    std::string_view Name() const override { return "Editor"; }

    bool Initialize(EngineContext& ctx) override {
        m_ctx = ctx;
        m_world = ctx.world;
        m_input = ctx.services->Get<IInput>();
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_r3 = ctx.services->Get<IRenderer3D>();
        if (m_r3 && !m_r3->Supported()) { m_r3 = nullptr; }
        if (!m_input || !m_r2) { ctx.log->Error("Editor", "needs input and render modules"); return false; }
        ctx.events->Subscribe<TextInputEvent>([this](const TextInputEvent& e) { m_typed.push_back(e.codepoint); }, ctx.owner);
        using B = InputBinding;
        m_input->DefineAction({.name = "Editor.Undo", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::Z)}});
        m_input->DefineAction({.name = "Editor.Redo", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::Y), B::FromCombo(KeyMod::Command | KeyMod::Shift, Key::Z)}});
        m_input->DefineAction({.name = "Editor.Save", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::S)}});
        m_input->DefineAction({.name = "Editor.Delete", .type = ActionType::Button, .bindings = {B::FromKey(Key::Delete)}});
        m_input->DefineAction({.name = "Editor.Frame", .type = ActionType::Button, .bindings = {B::FromKey(Key::F)}});
 m_input->DefineAction({.name = "Editor.View", .type = ActionType::Button, .bindings = {B::FromKey(Key::Tab)}});
        m_input->DefineAction({.name = "Editor.Move", .type = ActionType::Button, .bindings = {B::FromKey(Key::W)}});
        m_input->DefineAction({.name = "Editor.Rotate", .type = ActionType::Button, .bindings = {B::FromKey(Key::E)}});
        m_input->DefineAction({.name = "Editor.Scale", .type = ActionType::Button, .bindings = {B::FromKey(Key::R)}});
        m_input->DefineAction({.name = "Editor.Tiles", .type = ActionType::Button, .bindings = {B::FromKey(Key::T)}});
        // types used by the inspector must be registered before the first frame
        (void)MACRO_TYPEINFO(Spinner), (void)MACRO_TYPEINFO(Bobber), (void)MACRO_TYPEINFO(Marker);
        // panels: docked (drag a title to an edge target to re-dock, drag a tab out to float); the layout is kept
        if (const std::string layout = ReadFile(LayoutPath()); !layout.empty()) { m_ui.LoadLayout(layout); }
        else {
            m_ui.LoadLayout("sizes 280 330 124 200\n");
            m_ui.DockWindow("Toolbar", imui::DockSide::Top);
            m_ui.DockWindow("Hierarchy", imui::DockSide::Left);
            m_ui.DockWindow("Assets", imui::DockSide::Left);
            m_ui.DockWindow("Inspector", imui::DockSide::Right);
            m_ui.DockWindow("Hierarchy", imui::DockSide::Left); // (its tab in front)
        }
        InitTiles();
        if (fs::exists(m_scenePath)) { Open(); } else { NewScene(); }
        ctx.scheduler->Add("Editor.Update", Phase::Update, [this](World&, const FrameTime& t) { Update(t.unscaledDeltaTime); }, ctx.owner);
        ctx.scheduler->Add("Editor.Draw", Phase::Render, [this](World&, const FrameTime&) { Draw(); }, ctx.owner);
        return true;
    }
    void Shutdown(EngineContext&) override { WriteFile(LayoutPath(), m_ui.SaveLayout()); }
    fs::path LayoutPath() const { return Folder() / "layout.txt"; }

private:
    // ---- scene ----------------------------------------------------------------------------------------------
    void NewScene() {
        StopPlay(false);
        m_world->Clear();
        m_undo.Clear();
        const Entity ground = Spawn("Ground", {0, 0, 0});
        m_world->Add(ground, Marker{{0.35f, 0.55f, 0.35f, 1}, 0.6f});
        const Entity spinner = Spawn("Spinner", {2, 0, 1});
        m_world->Add(spinner, Spinner{});
        const Entity child = Spawn("Moon", {3, 0, 1});
        m_world->Add(child, Parent{spinner});
        m_world->Add(child, Bobber{});
        m_selected = spinner;
        m_status = "new scene";
    }
    Entity Spawn(std::string_view name, Vec3 pos) {
        const Entity e = m_world->Create();
        m_world->Add(e, macro::Name::From(name));
        m_world->Add(e, Transform3D{pos});
        m_world->Add(e, Marker{});
        return e;
    }
    void Open() {
        StopPlay(false);
        const std::string text = ReadFile(m_scenePath);
        World& w = *m_world;
        w.Clear();
        scene::LoadResult r;
        std::string err;
        if (!scene::Load(w, text, &r, &err, &m_opts)) { m_status = "open failed: " + err; NewScene(); return; }
        m_undo.Clear();
        LoadTiles();
        m_selected = r.created.empty() ? kNullEntity : r.created[0];
        m_status = Format("opened {} ({} entities{})", m_scenePath, r.created.size(), r.warnings.empty() ? std::string() : ", " + r.warnings[0]);
    }
    void Save() {
        if (m_playing) { m_status = "stop playing before saving"; return; }
        m_status = WriteFile(m_scenePath, scene::Save(*m_world, nullptr, &m_opts)) ? "saved " + m_scenePath : "could not write " + m_scenePath;
        if (m_tilemap.ChunkCount() || fs::exists(TilesPath())) { WriteFile(TilesPath(), TilesText()); } // (tiles beside the scene, as a Tiled map)
    }
    fs::path Folder() const { return fs::path(m_scenePath).parent_path(); }
    fs::path TilesPath() const { fs::path p(m_scenePath); p.replace_extension(".tiles.tmj"); return p; }

    // ---- tiles ----------------------------------------------------------------------------------------------
    void InitTiles() {
        const ImageRgba8 sheet = MakeDemoTiles();
        TextureDesc desc;
        desc.width = sheet.width, desc.height = sheet.height;
        m_tileTexture = m_r2->CreateTexture(desc, sheet.rgba.data());
        m_tileSet = tiles::TileSet::Grid(m_tileTexture, sheet.width, sheet.height, 16, 16);
        m_tileSet.inset = 0.01f;
        m_tileSet.SetFlags(1, tiles::Solid), m_tileSet.SetFlags(2, tiles::Solid), m_tileSet.SetFlags(3, tiles::OneWay);
        m_tileSet.SetFlags(4, tiles::Water), m_tileSet.SetFlags(6, tiles::Hazard), m_tileSet.SetFlags(7, tiles::Ladder), m_tileSet.SetFlags(8, tiles::Solid);
        for (tiles::TileId id = 9; id < 9 + 47; ++id) { m_tileSet.SetFlags(id, tiles::Solid); }
        m_tileSet.animations.push_back({4, {4, 5}, {0.4f}});
        m_grass = tiles::Terrain::Blob47(1, 9);
        m_tilemap = tiles::Tilemap(2);
        m_tilemap.tileSet = &m_tileSet;
        m_tilemap.AddTerrain(m_grass);
    }
    void LoadTiles() {
        m_tilemap = tiles::Tilemap(2);
        m_tilemap.tileSet = &m_tileSet;
        m_tilemap.AddTerrain(m_grass);
        std::error_code ec;
        if (!fs::is_regular_file(TilesPath(), ec)) { return; }
        std::string err;
        if (auto t = tiles::LoadTiledJson(ReadFile(TilesPath()), &err)) {
            for (int l = 0; l < std::min(t->map.LayerCount(), 2); ++l) {
                const tiles::TileRect b = t->map.Bounds();
                for (int y = b.y; y < b.y + b.height; ++y) { for (int x = b.x; x < b.x + b.width; ++x) { m_tilemap.Set(x, y, t->map.Get(x, y, l), l); } }
            }
        } else {
            m_status = "tiles: " + err;
        }
    }
    std::string TilesText() const {
        static const std::string kLayers[] = {"Ground", "Detail"};
        return tiles::SaveTiledJson(m_tilemap, m_tileSet, "editor_tiles.png", kLayers);
    }
    void RestoreTiles(const std::string& text) {
        std::string err;
        auto t = tiles::LoadTiledJson(text, &err);
        m_tilemap.Clear();
        if (!t) { return; }
        for (int l = 0; l < std::min(t->map.LayerCount(), 2); ++l) {
            const tiles::TileRect b = t->map.Bounds();
            for (int y = b.y; y < b.y + b.height; ++y) { for (int x = b.x; x < b.x + b.width; ++x) { m_tilemap.Set(x, y, t->map.Get(x, y, l), l); } }
        }
    }
    void PaintAt(int x, int y) {
        switch (m_brush) {
        case Brush::Tile: m_tilemap.Set(x, y, tiles::Cell{m_tile, std::uint8_t(m_tileFlags), 0}, m_tileLayer); break;
        case Brush::Terrain: m_tilemap.PaintTerrain(x, y, m_grass, m_tileLayer); break;
        case Brush::Erase:
            if (m_tilemap.Get(x, y, m_tileLayer).terrain) { m_tilemap.EraseTerrain(x, y, m_tileLayer); } else { m_tilemap.Set(x, y, {}, m_tileLayer); }
            break;
        }
    }
    void TilesPanel() {
        if (!m_ui.Begin("Tiles", {8, 470}, {300, 340})) { m_ui.End(); return; }
        if (m_tool != Tool::Tiles && m_ui.Button("Paint tiles (T)")) { m_tool = Tool::Tiles; }
        int layer = m_tileLayer, brush = int(m_brush);
        m_ui.RadioButton("Ground", &layer, 0);
        m_ui.SameLine();
        m_ui.RadioButton("Detail", &layer, 1);
        m_ui.RadioButton("Tile", &brush, 0);
        m_ui.SameLine();
        m_ui.RadioButton("Grass", &brush, 1);
        m_ui.SameLine();
        m_ui.RadioButton("Erase", &brush, 2);
        m_tileLayer = layer, m_brush = Brush(brush);
        bool fx = m_tileFlags & tiles::FlipX, fy = m_tileFlags & tiles::FlipY;
        m_ui.Checkbox("Flip X", &fx);
        m_ui.SameLine();
        m_ui.Checkbox("Flip Y", &fy);
        m_tileFlags = (fx ? tiles::FlipX : 0) | (fy ? tiles::FlipY : 0);
        // palette: the 8 plain tiles, then the first grass tile standing for the terrain
        for (tiles::TileId id = 1; id <= 8; ++id) {
            if (id != 1 && id != 5) { m_ui.SameLine(); }
            if (m_ui.ImageButton(Format("tile{}", id), m_tileTexture, {24, 24}, m_tileSet.Uv(id), m_brush == Brush::Tile && m_tile == id)) { m_tile = id, m_brush = Brush::Tile, m_tool = Tool::Tiles; }
        }
        if (m_ui.ImageButton("grass", m_tileTexture, {24, 24}, m_tileSet.Uv(9 + 46), m_brush == Brush::Terrain)) { m_brush = Brush::Terrain, m_tool = Tool::Tiles; }
        m_ui.SameLine();
        m_ui.TextColored(m_ui.style.textDim, "autotiled grass");
        const std::uint8_t f = m_tileSet.Flags(m_tile);
        m_ui.TextColored(m_ui.style.textDim, Format("tile {}: {}{}{}{}{}", m_tile, f & tiles::Solid ? "solid " : "", f & tiles::OneWay ? "one-way " : "", f & tiles::Water ? "water " : "",
                                                   f & tiles::Hazard ? "hazard " : "", f & tiles::Ladder ? "ladder" : ""));
        m_ui.TextColored(m_ui.style.textDim, Format("{} chunks; left drag paints, right drag pans", m_tilemap.ChunkCount()));
        m_ui.End();
    }

    // ---- play -----------------------------------------------------------------------------------------------
    void StartPlay() {
        if (m_playing) { m_paused = false; return; }
        m_snapshot = scene::Save(*m_world, nullptr, &m_opts);
        m_playing = true, m_paused = false, m_time = 0;
        m_status = "playing (Stop restores the scene)";
    }
    void StopPlay(bool restore = true) {
        if (!m_playing) { return; }
        m_playing = false, m_paused = false;
        if (restore) {
            const std::string selectedName = NameOf(m_selected);
            m_world->Clear();
            scene::LoadResult r;
            scene::Load(*m_world, m_snapshot, &r, nullptr, &m_opts);
            m_selected = kNullEntity;
            for (Entity e : r.created) { if (NameOf(e) == selectedName) { m_selected = e; break; } }
            m_status = "stopped: scene restored";
        }
    }
    void Simulate(float dt) {
        m_time += dt;
        m_world->Each<Transform3D, Spinner>([&](Entity, Transform3D& t, Spinner& s) {
            t.rotation = Quat::AxisAngle({0, 1, 0}, s.degreesPerSecond * dt * 3.14159265f / 180.0f) * t.rotation;
        });
        m_world->Each<Transform3D, Bobber>([&](Entity, Transform3D& t, Bobber& b) {
            t.position.y = std::sin(m_time * b.speed + b.phase) * b.height;
        });
        // children of spinners orbit with them (a tiny transform hierarchy for the demo)
        m_world->Each<Transform3D, Parent>([&](Entity, Transform3D& t, Parent& p) {
            const Transform3D* pt = m_world->Get<Transform3D>(p.entity);
            const Spinner* sp = m_world->Get<Spinner>(p.entity);
            if (!pt || !sp) { return; }
            const float a = sp->degreesPerSecond * dt * 3.14159265f / 180.0f;
            const float dx = t.position.x - pt->position.x, dz = t.position.z - pt->position.z;
            t.position.x = pt->position.x + dx * std::cos(a) + dz * std::sin(a);
            t.position.z = pt->position.z - dx * std::sin(a) + dz * std::cos(a);
        });
    }

    // ---- helpers --------------------------------------------------------------------------------------------
    std::string NameOf(Entity e) const {
        const macro::Name* n = m_world->IsAlive(e) ? m_world->Get<macro::Name>(e) : nullptr;
        return n && !n->View().empty() ? std::string(n->View()) : Format("Entity {}", e.index);
    }
    std::vector<Entity> Roots() const {
        std::vector<Entity> out;
        for (std::uint32_t i = 0; i < m_world->SlotCount(); ++i) {
            const Entity e = m_world->EntityAt(i);
            if (!e.IsValid() || m_world->IsResourceEntity(e)) { continue; }
            const Parent* p = m_world->Get<Parent>(e);
            if (!p || !m_world->IsAlive(p->entity)) { out.push_back(e); }
        }
        return out;
    }
    std::vector<Entity> Children(Entity parent) const {
        std::vector<Entity> out;
        m_world->Each<Parent>([&](Entity e, Parent& p) { if (p.entity == parent) { out.push_back(e); } });
        std::sort(out.begin(), out.end(), [](Entity a, Entity b) { return a.index < b.index; });
        return out;
    }
    /// Structural edits (create / delete / duplicate) are undone by restoring a whole-scene snapshot: simple, and
    /// scenes edited by hand are small.
    void PushSnapshotUndo(const std::string& label, const std::string& before) {
        const std::string after = scene::Save(*m_world, nullptr, &m_opts);
        m_undo.Push({label, [this, before] { RestoreText(before); }, [this, after] { RestoreText(after); }});
    }
    void RestoreText(const std::string& text) {
        const std::string selectedName = NameOf(m_selected);
        m_world->Clear();
        scene::LoadResult r;
        scene::Load(*m_world, text, &r, nullptr, &m_opts);
        m_selected = kNullEntity;
        for (Entity e : r.created) { if (NameOf(e) == selectedName) { m_selected = e; } }
    }
    void Delete(Entity e) {
        if (!m_world->IsAlive(e)) { return; }
        const std::string before = scene::Save(*m_world, nullptr, &m_opts);
        for (Entity x : scene::Subtree(*m_world, e)) { m_world->Destroy(x); }
        m_selected = kNullEntity;
        PushSnapshotUndo("Delete", before);
    }
    void Duplicate(Entity e) {
        if (!m_world->IsAlive(e)) { return; }
        const std::string before = scene::Save(*m_world, nullptr, &m_opts);
        const std::vector<Entity> tree = scene::Subtree(*m_world, e);
        const Parent* parent = m_world->Get<Parent>(e);
        const Entity keepParent = parent ? parent->entity : kNullEntity;
        scene::LoadResult r;
        scene::Load(*m_world, scene::Save(*m_world, &tree, &m_opts), &r, nullptr, &m_opts);
        if (!r.created.empty()) {
            m_selected = r.created[0];
            if (keepParent.IsValid()) { m_world->Add(m_selected, Parent{keepParent}); } // (outside the copied set)
            if (Transform3D* t = m_world->Get<Transform3D>(m_selected)) { t->position.x += 1.0f; }
            if (macro::Name* n = m_world->Get<macro::Name>(m_selected)) { *n = macro::Name::From(std::string(n->View()) + " copy"); }
        }
        PushSnapshotUndo("Duplicate", before);
    }
    /// Writes the subtree of `root` as a prefab file: plain entities, the root at the origin with no parent.
    bool WritePrefab(Entity root, const fs::path& file) {
        World copy;
        scene::LoadResult r;
        const std::vector<Entity> tree = scene::Subtree(*m_world, root);
        scene::Load(copy, scene::Save(*m_world, &tree), &r); // (no reader: instances inside are written out plainly)
        if (!r.created.empty()) { // positions are world space: everything shifts with the root
            copy.Remove<Parent>(r.created[0]);
            const Transform3D* rt = copy.Get<Transform3D>(r.created[0]);
            const Vec3 origin = rt ? rt->position : Vec3{};
            for (Entity k : r.created) { if (Transform3D* ct = copy.Get<Transform3D>(k)) { ct->position = ct->position - origin; } }
        }
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        return WriteFile(file, scene::Save(copy));
    }
    void SavePrefab(Entity e) {
        if (!m_world->IsAlive(e)) { return; }
        const std::string rel = "prefabs/" + NameOf(e) + ".json";
        const std::string before = scene::Save(*m_world, nullptr, &m_opts);
        if (!WritePrefab(e, Folder() / rel)) { m_status = "could not write " + (Folder() / rel).string(); return; }
        // the selection becomes the prefab's first instance (subtree order = file order)
        const std::vector<Entity> tree = scene::Subtree(*m_world, e);
        for (std::size_t k = 0; k < tree.size(); ++k) {
            m_world->Remove<scene::PrefabInstance>(tree[k]);
            m_world->Add(tree[k], scene::PrefabMember{e, std::uint32_t(k)});
        }
        scene::PrefabInstance inst;
        std::memcpy(inst.path.data(), rel.data(), std::min(rel.size(), inst.path.size() - 1));
        m_world->Add(e, inst);
        PushSnapshotUndo("Make prefab", before);
        m_status = "prefab saved: " + rel;
    }
    void PlacePrefab(const fs::path& p) {
        const std::string before = scene::Save(*m_world, nullptr, &m_opts);
        std::string err;
        const Entity root = scene::Instantiate(*m_world, "prefabs/" + p.filename().string(), m_opts, &err);
        if (!root.IsValid()) { m_status = "prefab: " + err; return; }
        m_selected = root;
        if (const Transform3D* t = m_world->Get<Transform3D>(root)) { // the whole prefab moves to the view's centre
            const Vec3 delta = Vec3{m_camera.center.x, t->position.y, -m_camera.center.y} - t->position;
            for (Entity k : scene::Subtree(*m_world, root)) { if (Transform3D* kt = m_world->Get<Transform3D>(k)) { kt->position = kt->position + delta; } }
        }
        PushSnapshotUndo("Place prefab", before);
        m_status = "placed " + p.filename().string() + " (linked: edits to the prefab reach it)";
    }
    /// The prefab section of the inspector: which prefab, what this instance overrides, revert / apply / unpack.
    void PrefabPanel() {
        const scene::PrefabMember* member = m_world->Get<scene::PrefabMember>(m_selected);
        if (!member || !m_world->IsAlive(member->root)) { return; }
        const Entity root = member->root;
        const scene::PrefabInstance* inst = m_world->Get<scene::PrefabInstance>(root);
        if (!inst) { return; }
        const std::string path(inst->View());
        if (m_overridesFor != root || m_overridesAt != m_undo.Version()) { // recomputed after each edit
            m_overrides = scene::Overrides(*m_world, root, m_opts);
            m_overridesFor = root, m_overridesAt = m_undo.Version();
        }
        if (!m_ui.CollapsingHeader("Prefab: " + path)) { return; }
        if (root != m_selected && m_ui.Button("Select root")) { m_selected = root; return; }
        m_ui.TextColored(m_ui.style.textDim, m_overrides.empty() ? "no overrides" : Format("{} override(s):", m_overrides.size()));
        for (std::size_t i = 0; i < m_overrides.size() && i < 8; ++i) { m_ui.TextColored(m_ui.style.textDim, "  " + m_overrides[i]); }
        if (m_ui.Button("Revert")) { // a fresh instance in the same place, under the same parent
            const std::string before = scene::Save(*m_world, nullptr, &m_opts);
            const Transform3D* t = m_world->Get<Transform3D>(root);
            const Transform3D keep = t ? *t : Transform3D{};
            const Parent* parent = m_world->Get<Parent>(root);
            const Entity keepParent = parent ? parent->entity : kNullEntity;
            for (Entity x : scene::Subtree(*m_world, root)) { m_world->Destroy(x); }
            const Entity fresh = scene::Instantiate(*m_world, path, m_opts);
            if (fresh.IsValid()) {
                if (Transform3D* nt = m_world->Get<Transform3D>(fresh)) { nt->position = keep.position, nt->rotation = keep.rotation; }
                if (keepParent.IsValid()) { m_world->Add(fresh, Parent{keepParent}); }
            }
            m_selected = fresh;
            PushSnapshotUndo("Revert to prefab", before);
            m_status = "reverted to " + path;
            return;
        }
        m_ui.SameLine();
        if (m_ui.Button("Apply")) { // this instance becomes the prefab; every instance picks the change up
            const std::string before = scene::Save(*m_world, nullptr, &m_opts);
            const fs::path file = Folder() / path;
            if (WritePrefab(root, file)) {
                RestoreText(scene::Save(*m_world, nullptr, &m_opts)); // reload: instances now differ from the new prefab only by their overrides
                PushSnapshotUndo("Apply to prefab", before);
                m_status = "applied to " + path;
            } else {
                m_status = "could not write " + file.string();
            }
            return;
        }
        m_ui.SameLine();
        if (m_ui.Button("Unpack")) {
            const std::string before = scene::Save(*m_world, nullptr, &m_opts);
            scene::Unpack(*m_world, root);
            PushSnapshotUndo("Unpack prefab", before);
            m_status = "unpacked";
        }
    }
    void Update(float dt) {
        m_dt = dt;
        if (m_playing && !m_paused) { Simulate(dt); }
        if (m_stepOnce) { Simulate(1.0f / 60.0f); m_stepOnce = false; }
        m_ui.BeginFrame(imui::InputFrom(*m_input, m_typed, dt));
        m_typed.clear();
        const bool typing = m_ui.WantKeyboard();
        if (!typing) {
            if (m_input->Action("Editor.Undo").pressed && m_undo.Undo()) { m_status = "undo"; }
            if (m_input->Action("Editor.Redo").pressed && m_undo.Redo()) { m_status = "redo"; }
            if (m_input->Action("Editor.Save").pressed) { Save(); }
            if (m_input->Action("Editor.Delete").pressed) { Delete(m_selected); }
            if (m_input->Action("Editor.View").pressed && m_r3) { m_view3d = !m_view3d, m_drag = DragMode::None; }
            if (m_input->Action("Editor.Move").pressed) { m_tool = Tool::Move; }
            if (m_input->Action("Editor.Rotate").pressed) { m_tool = Tool::Rotate; }
            if (m_input->Action("Editor.Scale").pressed) { m_tool = Tool::Scale; }
            if (m_input->Action("Editor.Tiles").pressed) { m_tool = Tool::Tiles, m_view3d = false; }
            if (m_input->Action("Editor.Frame").pressed) {
                if (const Transform3D* t = m_world->Get<Transform3D>(m_selected)) { m_camera.center = {t->position.x, -t->position.z}, m_orbitTarget = t->position; }
            }
        }
        Toolbar();
        if (m_tool == Tool::Tiles) { m_view3d = false; } // (tiles are painted in the top view)
        Hierarchy();
        Inspector();
        Assets();
        TilesPanel();
        SceneInput();
        m_ui.EndFrame();
    }

    void Toolbar() {
        const Vec2 view = m_input->WindowSize();
        if (!m_ui.Begin("Toolbar", {286, 8}, {std::max(view.x - 620.0f, 420.0f), 124})) { m_ui.End(); return; }
        if (m_ui.BeginMenuBar()) {
            if (m_ui.BeginMenu("File")) {
                if (m_ui.MenuItem("New")) { const std::string before = scene::Save(*m_world, nullptr, &m_opts); NewScene(); PushSnapshotUndo("New scene", before); }
                if (m_ui.MenuItem("Open", "reload")) { Open(); }
                if (m_ui.MenuItem("Save", "Ctrl+S")) { Save(); }
                m_ui.MenuSeparator();
                if (m_ui.MenuItem("Save layout")) { WriteFile(LayoutPath(), m_ui.SaveLayout()); m_status = "layout saved"; }
                m_ui.EndMenu();
            }
            if (m_ui.BeginMenu("Edit")) {
                if (m_ui.MenuItem("Undo", "Ctrl+Z", nullptr, m_undo.CanUndo()) && m_undo.Undo()) { m_status = "undo"; }
                if (m_ui.MenuItem("Redo", "Ctrl+Y", nullptr, m_undo.CanRedo()) && m_undo.Redo()) { m_status = "redo"; }
                m_ui.MenuSeparator();
                if (m_ui.MenuItem("Delete", "Del", nullptr, m_world->IsAlive(m_selected))) { Delete(m_selected); }
                m_ui.EndMenu();
            }
            if (m_ui.BeginMenu("Tools")) {
                if (m_ui.MenuItem("Move", "W")) { m_tool = Tool::Move; }
                if (m_ui.MenuItem("Rotate", "E")) { m_tool = Tool::Rotate; }
                if (m_ui.MenuItem("Scale", "R")) { m_tool = Tool::Scale; }
                if (m_ui.BeginMenu("Tiles")) {
                    if (m_ui.MenuItem("Paint tile", "T")) { m_tool = Tool::Tiles, m_brush = Brush::Tile; }
                    if (m_ui.MenuItem("Paint grass (autotile)")) { m_tool = Tool::Tiles, m_brush = Brush::Terrain; }
                    if (m_ui.MenuItem("Erase")) { m_tool = Tool::Tiles, m_brush = Brush::Erase; }
                    m_ui.MenuSeparator();
                    if (m_ui.MenuItem("Clear all tiles")) {
                        const std::string before = TilesText();
                        m_tilemap.Clear();
                        m_undo.Push({"Clear tiles", [this, before] { RestoreTiles(before); }, [this] { m_tilemap.Clear(); }});
                    }
                    m_ui.EndMenu();
                }
                m_ui.EndMenu();
            }
            if (m_ui.BeginMenu("View")) {
                m_ui.MenuItem("Snap to grid", {}, &m_snap);
                if (m_r3) { bool v3 = m_view3d; if (m_ui.MenuItem("3D view", "Tab", &v3)) { m_view3d = v3, m_drag = DragMode::None; } }
                if (m_ui.MenuItem("Frame selection", "F")) {
                    if (const Transform3D* t = m_world->Get<Transform3D>(m_selected)) { m_camera.center = {t->position.x, -t->position.z}, m_orbitTarget = t->position; }
                }
                m_ui.EndMenu();
            }
            m_ui.EndMenuBar();
        }
        if (!m_playing) { if (m_ui.Button("Play")) { StartPlay(); } }
        else {
            if (m_ui.Button(m_paused ? "Resume" : "Pause")) { m_paused = !m_paused; }
            m_ui.SameLine();
            if (m_ui.Button("Step")) { m_paused = true, m_stepOnce = true; }
            m_ui.SameLine();
            if (m_ui.Button("Stop")) { StopPlay(); }
        }
        m_ui.SameLine();
        m_ui.Checkbox("Snap", &m_snap);
        if (m_r3) { m_ui.SameLine(); if (m_ui.Checkbox("3D (Tab)", &m_view3d)) { m_drag = DragMode::None; } }
        int tool = int(m_tool);
        m_ui.RadioButton("Move (W)", &tool, 0);
        m_ui.SameLine();
        m_ui.RadioButton("Rotate (E)", &tool, 1);
        m_ui.SameLine();
        m_ui.RadioButton("Scale (R)", &tool, 2);
        m_ui.SameLine();
        m_ui.RadioButton("Tiles (T)", &tool, 3);
        m_tool = Tool(tool);
        m_ui.TextColored(m_ui.style.textDim, Format("{}  |  {} entities  |  {:.0f} fps", m_status, m_world->AliveCount(), m_dt > 0 ? 1.0f / m_dt : 0.0f));
        m_ui.End();
    }

    void TreeRow(Entity e, int depth) {
        if (depth > 32) { return; }
        const std::vector<Entity> kids = Children(e);
        bool clicked = false;
        m_ui.PushId(int(e.index));
        const bool open = m_ui.TreeNode(NameOf(e), e == m_selected, kids.empty(), &clicked, true);
        if (clicked) { m_selected = e; }
        if (open) {
            for (Entity k : kids) { TreeRow(k, depth + 1); }
            m_ui.TreePop();
        }
        m_ui.PopId();
    }

    void Hierarchy() {
        const Vec2 view = m_input->WindowSize();
        if (!m_ui.Begin("Hierarchy", {8, 8}, {270, std::max(view.y * 0.6f, 240.0f)})) { m_ui.End(); return; }
        if (m_ui.Button("+")) {
            const std::string before = scene::Save(*m_world, nullptr, &m_opts);
            m_selected = Spawn("Entity", {m_camera.center.x, 0, -m_camera.center.y});
            PushSnapshotUndo("Add entity", before);
        }
        m_ui.SameLine();
        if (m_ui.Button("Dup")) { Duplicate(m_selected); }
        m_ui.SameLine();
        if (m_ui.Button("Del")) { Delete(m_selected); }
        m_ui.SameLine();
        if (m_ui.Button("Prefab")) { SavePrefab(m_selected); }
        m_ui.Separator();
        for (Entity e : Roots()) { TreeRow(e, 0); }
        m_ui.End();
    }

    /// One field of a component in the inspector; returns true when it changed.
    bool FieldWidget(const reflect::Field& f, std::uint8_t* base, std::string& label) {
        void* p = base + f.offset;
        label = std::string(f.name);
        switch (f.type) {
        case reflect::FieldType::Bool: { bool v; std::memcpy(&v, p, 1); const bool c = m_ui.Checkbox(label, &v); std::memcpy(p, &v, 1); return c; }
        case reflect::FieldType::F32: return m_ui.DragFloat(label, static_cast<float*>(p), 0.02f, 3);
        case reflect::FieldType::F64: { float v = float(*static_cast<double*>(p)); const bool c = m_ui.DragFloat(label, &v, 0.02f, 3); if (c) { *static_cast<double*>(p) = v; } return c; }
        case reflect::FieldType::I32: case reflect::FieldType::U32: {
            std::int32_t iv; std::memcpy(&iv, p, 4);
            float v = float(iv);
            const bool c = m_ui.DragFloat(label, &v, 0.1f, 0);
            if (c) { iv = std::int32_t(std::lround(v)); if (f.type == reflect::FieldType::U32) { iv = std::max(iv, 0); } std::memcpy(p, &iv, 4); }
            return c;
        }
        case reflect::FieldType::Vec2: { float v[3] = {static_cast<float*>(p)[0], static_cast<float*>(p)[1], 0}; const bool c = m_ui.DragFloat3(label, v, 0.02f, 2); if (c) { std::memcpy(p, v, 8); } return c; }
        case reflect::FieldType::Vec3: return m_ui.DragFloat3(label, static_cast<float*>(p), 0.02f, 2);
        case reflect::FieldType::Quat: { // as yaw / pitch / roll degrees (rebuilt from the angles while dragged)
            float& yaw = m_euler[0];
            Quat q; std::memcpy(&q, p, sizeof q);
            if (!m_ui.ItemActive()) { yaw = std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.y * q.y + q.x * q.x)) * 57.29578f; }
            float deg[3] = {yaw, 0, 0};
            const bool c = m_ui.DragFloat3(label + " (yaw)", deg, 0.5f, 1);
            if (c) { q = Quat::AxisAngle({0, 1, 0}, deg[0] / 57.29578f); std::memcpy(p, &q, sizeof q); yaw = deg[0]; }
            return c;
        }
        case reflect::FieldType::Color: case reflect::FieldType::Vec4: {
            float* c4 = static_cast<float*>(p);
            bool c = false;
            const char* names[4] = {"r", "g", "b", "a"};
            for (int k = 0; k < 4; ++k) { c |= m_ui.SliderFloat(label + "." + names[k], &c4[k], 0.0f, 1.0f); }
            return c;
        }
        case reflect::FieldType::Text: {
            std::string s(static_cast<const char*>(p), strnlen(static_cast<const char*>(p), f.size));
            const bool c = m_ui.InputText(label, s);
            if (c) { std::memset(p, 0, f.size); std::memcpy(p, s.data(), std::min(s.size(), f.size - 1)); }
            return c;
        }
        case reflect::FieldType::Entity: { Entity e; std::memcpy(&e, p, sizeof e); m_ui.Text(label + ": " + (m_world->IsAlive(e) ? NameOf(e) : std::string("(none)"))); return false; }
        case reflect::FieldType::Struct: {
            if (!f.nested) { return false; }
            bool c = false;
            m_ui.Text(label);
            m_ui.Indent();
            m_ui.PushId(label);
            std::string sub;
            for (const reflect::Field& nf : f.nested->fields) { c |= FieldWidget(nf, static_cast<std::uint8_t*>(p), sub); }
            m_ui.PopId();
            m_ui.Unindent();
            return c;
        }
        default: m_ui.Text(label + ": " + reflect::FieldToString(f, base)); return false;
        }
    }

    void Inspector() {
        const Vec2 view = m_input->WindowSize();
        if (!m_ui.Begin("Inspector", {view.x - 326, 8}, {318, std::max(view.y - 16, 300.0f)})) { m_ui.End(); return; }
        if (!m_world->IsAlive(m_selected)) { m_ui.TextColored(m_ui.style.textDim, "select an entity"); m_ui.End(); return; }
        m_ui.Text(Format("{}  (#{})", NameOf(m_selected), m_selected.index));
        PrefabPanel();
        if (!m_world->IsAlive(m_selected)) { m_ui.End(); return; }
        std::vector<std::string_view> addable;
        std::vector<const reflect::TypeInfo*> addTypes;
        for (const auto& tp : reflect::Registry::Get().All()) {
            const reflect::TypeInfo& t = *tp;
            if (!t.component) { continue; }
            const ComponentPool* pool = m_world->FindPool(t.id);
            void* data = pool ? const_cast<ComponentPool*>(pool)->Get(m_selected.index) : nullptr;
            if (!data) { addable.push_back(t.name), addTypes.push_back(&t); continue; }
            m_ui.PushId(t.name);
            if (m_ui.CollapsingHeader(t.name)) {
                std::vector<std::uint8_t> before(static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + t.size);
                bool changed = false, active = false;
                std::string label;
                for (const reflect::Field& f : t.fields) {
                    changed |= FieldWidget(f, static_cast<std::uint8_t*>(data), label);
                    active |= m_ui.ItemActive();
                }
                if (changed) {
                    std::vector<std::uint8_t> after(static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + t.size);
                    const std::uint64_t key = (std::uint64_t(m_selected.index) << 32) ^ t.id; // one undo step per drag
                    m_undo.Push(reflect::EditCommand(*m_world, m_selected, t, before, after, key));
                }
                if (!active && m_wasEditing) { m_undo.Seal(); }
                m_wasEditing = active;
                if (m_ui.Button("Remove")) {
                    const std::string snap = scene::Save(*m_world, nullptr, &m_opts);
                    if (ComponentPool* pool2 = m_world->FindPool(t.id)) { pool2->Remove(m_selected.index); }
                    PushSnapshotUndo("Remove " + std::string(t.name), snap);
                }
            }
            m_ui.PopId();
        }
        if (!addable.empty()) {
            m_ui.Separator();
            if (m_ui.Combo("Add component", &m_addIndex, addable)) {
                if (m_addIndex >= 0 && std::size_t(m_addIndex) < addTypes.size()) {
                    const std::string snap = scene::Save(*m_world, nullptr, &m_opts);
                    const reflect::TypeInfo& t = *addTypes[std::size_t(m_addIndex)];
                    std::memcpy(t.emplace(*m_world, m_selected), t.defaults, t.size);
                    PushSnapshotUndo("Add " + std::string(t.name), snap);
                }
                m_addIndex = -1;
            }
        }
        m_ui.End();
    }

    void Assets() {
        const Vec2 view = m_input->WindowSize();
        if (!m_ui.Begin("Assets", {8, std::max(view.y * 0.6f, 240.0f) + 16}, {270, std::max(view.y * 0.4f - 24, 120.0f)})) { m_ui.End(); return; }
        std::error_code ec;
        const fs::path prefabs = Folder() / "prefabs";
        bool any = false;
        if (fs::is_directory(prefabs, ec)) {
            for (const auto& entry : fs::directory_iterator(prefabs, ec)) {
                if (entry.path().extension() != ".json") { continue; }
                any = true;
                if (m_ui.Selectable("prefab: " + entry.path().stem().string(), false)) { PlacePrefab(entry.path()); }
            }
        }
        if (!any) { m_ui.TextColored(m_ui.style.textDim, "no prefabs yet: select an entity, press Prefab"); }
        m_ui.TextColored(m_ui.style.textDim, "scene: " + m_scenePath);
        m_ui.End();
    }

    // ---- scene view -----------------------------------------------------------------------------------------
    Vec2 MouseWorld() const {
        const Vec2 win = m_input->WindowSize(), px = m_r2->ViewportPixels();
        const Vec2 m = m_input->MousePosition();
        return m_camera.ScreenToWorld({m.x * px.x / std::max(win.x, 1.0f), m.y * px.y / std::max(win.y, 1.0f)}, px);
    }
    static Vec2 Top(const Transform3D& t) { return {t.position.x, -t.position.z}; } // top view: +X right, -Z up
    /// The gizmo's X and Z handle directions in the top view: world axes to move, the entity's own to scale.
    void HandleAxes(const Transform3D& t, Vec2& ux, Vec2& uz) const {
        ux = {1, 0}, uz = {0, 1};
        if (m_tool != Tool::Scale) { return; }
        const Vec3 x = t.rotation.Rotate(Vec3{1, 0, 0}), z = t.rotation.Rotate(Vec3{0, 0, -1});
        const Vec2 tx{x.x, -x.z}, tz{z.x, -z.z};
        if (tx.Length() > 1e-3f) { ux = tx * (1.0f / tx.Length()); }
        if (tz.Length() > 1e-3f) { uz = tz * (1.0f / tz.Length()); }
    }
    float PixelSize() const { return m_camera.VisibleExtent(m_r2->ViewportPixels()).y / std::max(m_r2->ViewportPixels().y, 1.0f); }


    // ---- 3D view --------------------------------------------------------------------------------------------
    // Gizmo maths in framebuffer pixels (origin bottom-left); the 2D overlay is drawn with a camera whose world unit is
    // one pixel.
    Vec2 MousePx() const {
        const Vec2 win = m_input->WindowSize(), px = m_r2->ViewportPixels(), m = m_input->MousePosition();
        return {m.x * px.x / std::max(win.x, 1.0f), m.y * px.y / std::max(win.y, 1.0f)};
    }
    Camera3D OrbitCamera() const {
        const Vec3 dir{std::sin(m_orbitYaw) * std::cos(m_orbitPitch), std::sin(m_orbitPitch), std::cos(m_orbitYaw) * std::cos(m_orbitPitch)};
        Camera3D c = Camera3D::LookAt(m_orbitTarget + dir * m_orbitDistance, m_orbitTarget, 0.9f);
        c.zNear = 0.05f, c.zFar = 500.0f;
        return c;
    }
    float FocalPx(const Camera3D& c) const { return 0.5f * m_r2->ViewportPixels().y / std::tan(c.fovY * 0.5f); }
    /// World point -> framebuffer pixel; false behind the camera. `depth`: distance along the view direction.
    bool Project(const Camera3D& c, Vec3 p, Vec2& out, float* depth = nullptr) const {
        const Vec3 v = c.rotation.Conjugate().Rotate(p - c.position);
        if (v.z > -c.zNear) { return false; }
        const Vec2 px = m_r2->ViewportPixels();
        const float f = FocalPx(c);
        out = {px.x * 0.5f + f * v.x / -v.z, px.y * 0.5f + f * v.y / -v.z};
        if (depth) { *depth = -v.z; }
        return true;
    }
    Vec3 RayDir(const Camera3D& c, Vec2 pixel) const {
        const Vec2 px = m_r2->ViewportPixels();
        const float f = FocalPx(c);
        return c.rotation.Rotate(Vec3{(pixel.x - px.x * 0.5f) / f, (pixel.y - px.y * 0.5f) / f, -1.0f}).Normalized();
    }
    static float SegmentDistance(Vec2 p, Vec2 a, Vec2 b) {
        const Vec2 ab = b - a;
        const float t = std::clamp((p - a).Dot(ab) / std::max(ab.Dot(ab), 1e-6f), 0.0f, 1.0f);
        return (p - (a + ab * t)).Length();
    }
    /// The gizmo's axes (world for move / rotate, the entity's own for scale) and their length in metres (~70 px).
    void Axes3D(const Camera3D& c, const Transform3D& t, Vec3 axes[3], float& len) const {
        axes[0] = {1, 0, 0}, axes[1] = {0, 1, 0}, axes[2] = {0, 0, 1};
        if (m_tool == Tool::Scale) { for (int k = 0; k < 3; ++k) { axes[k] = t.rotation.Rotate(axes[k]); } }
        Vec2 o;
        float depth = 1.0f;
        if (!Project(c, t.position, o, &depth)) { depth = 1.0f; }
        len = 70.0f * depth / FocalPx(c);
    }
    std::vector<Vec2> RingPoints(const Camera3D& c, Vec3 centre, float radius) const {
        std::vector<Vec2> pts;
        for (int i = 0; i <= 48; ++i) {
            const float a = float(i) / 48.0f * 6.2831853f;
            Vec2 p;
            if (Project(c, centre + Vec3{std::cos(a), 0, std::sin(a)} * radius, p)) { pts.push_back(p); }
        }
        return pts;
    }

    void SceneInput3D() {
        const Camera3D cam = OrbitCamera();
        const Vec2 wheel = m_input->MouseWheel();
        if (wheel.y != 0) { m_orbitDistance = std::clamp(m_orbitDistance * (wheel.y > 0 ? 1.0f / 1.15f : 1.15f), 1.0f, 200.0f); }
        const Vec2 mp = MousePx();
        if (m_input->IsMouseDown(MouseButton::Right)) { // orbit; with Shift: pan
            if (m_orbiting) {
                const Vec2 d = mp - m_orbitFrom;
                if (m_input->IsKeyDown(Key::LeftShift) || m_input->IsKeyDown(Key::RightShift)) {
                    const float metresPerPx = m_orbitDistance / FocalPx(cam);
                    m_orbitTarget = m_orbitTarget - cam.rotation.Rotate(Vec3{d.x, d.y, 0}) * metresPerPx;
                } else {
                    m_orbitYaw -= d.x * 0.008f;
                    m_orbitPitch = std::clamp(m_orbitPitch - d.y * 0.008f, -1.5f, 1.5f);
                }
            }
            m_orbiting = true, m_orbitFrom = mp;
        } else {
            m_orbiting = false;
        }
        Transform3D* sel = m_world->Get<Transform3D>(m_selected);
        if (m_input->WasMousePressed(MouseButton::Left)) {
            m_drag = DragMode::None;
            Vec2 o;
            if (sel && Project(cam, sel->position, o)) { // gizmo first
                Vec3 axes[3];
                float len;
                Axes3D(cam, *sel, axes, len);
                if (m_tool == Tool::Rotate) {
                    const std::vector<Vec2> ring = RingPoints(cam, sel->position, len);
                    for (std::size_t i = 1; i < ring.size(); ++i) { if (SegmentDistance(mp, ring[i - 1], ring[i]) < 9) { m_drag = DragMode::Free; break; } }
                } else if ((mp - o).Length() < 9) {
                    m_drag = DragMode::Free;
                } else {
                    float best = 9;
                    for (int k = 0; k < 3; ++k) {
                        Vec2 e;
                        if (!Project(cam, sel->position + axes[k] * len, e)) { continue; }
                        const float d = SegmentDistance(mp, o, e);
                        if (d < best) { best = d, m_drag = k == 0 ? DragMode::X : k == 1 ? DragMode::Y : DragMode::Z; }
                    }
                }
                if (m_drag != DragMode::None) {
                    m_dragFrom = mp, m_dragStartPos = sel->position;
                    m_dragStart.clear();
                    for (Entity k : scene::Subtree(*m_world, m_selected)) {
                        if (const Transform3D* kt = m_world->Get<Transform3D>(k)) { m_dragStart.push_back({k, *kt}); }
                    }
                    m_dragSnapshot = scene::Save(*m_world, nullptr, &m_opts);
                }
            }
            if (m_drag == DragMode::None) { // pick: the nearest marker sphere the ray hits
                const Vec3 dir = RayDir(cam, mp);
                Entity best = kNullEntity;
                float bestT = 1e9f;
                m_world->Each<Transform3D>([&](Entity e, Transform3D& t) {
                    const Marker* mk = m_world->Get<Marker>(e);
                    const float r = (mk ? mk->radius : 0.3f) * std::max({t.scale.x, t.scale.y, t.scale.z, 0.2f});
                    const Vec3 oc = cam.position - t.position;
                    const float b = Dot(oc, dir), cc = Dot(oc, oc) - r * r, disc = b * b - cc;
                    if (disc < 0) { return; }
                    const float hit = -b - std::sqrt(disc);
                    if (hit > 0 && hit < bestT) { best = e, bestT = hit; }
                });
                m_selected = best;
            }
        }
        if (m_drag == DragMode::None || !sel || m_dragStart.empty()) { return; }
        if (!m_input->IsMouseDown(MouseButton::Left)) { EndDrag(); return; }
        const Transform3D& start = m_dragStart.front().second;
        const Vec3 pivot = start.position;
        Vec3 axes[3];
        float len;
        Axes3D(cam, start, axes, len);
        Vec2 o;
        if (!Project(cam, pivot, o)) { return; }
        const int k = m_drag == DragMode::X ? 0 : m_drag == DragMode::Y ? 1 : 2;
        auto alongAxis = [&](int axis) -> float { // pointer travel along the axis' screen direction, in metres
            Vec2 e;
            if (!Project(cam, pivot + axes[axis] * len, e)) { return 0.0f; }
            const Vec2 a = e - o;
            const float l = std::max(a.Length(), 1.0f);
            return (mp - m_dragFrom).Dot(a * (1.0f / l)) / l * len;
        };
        if (m_tool == Tool::Move) {
            Vec3 delta{};
            if (m_drag == DragMode::Free) { // in the horizontal plane through the pivot, where the pointer's ray meets it
                const Vec3 d0 = RayDir(cam, m_dragFrom), d1 = RayDir(cam, mp);
                if (std::abs(d0.y) > 1e-3f && std::abs(d1.y) > 1e-3f) {
                    const float t0 = (pivot.y - cam.position.y) / d0.y, t1 = (pivot.y - cam.position.y) / d1.y;
                    if (t0 > 0 && t1 > 0) { delta = (cam.position + d1 * t1) - (cam.position + d0 * t0); }
                }
            } else {
                delta = axes[k] * alongAxis(k);
            }
            Vec3 p = pivot + delta;
            if (m_snap) { p = {std::round(p.x * 2) / 2, std::round(p.y * 2) / 2, std::round(p.z * 2) / 2}; }
            delta = p - pivot;
            for (const auto& [e, before] : m_dragStart) { if (Transform3D* kt = m_world->Get<Transform3D>(e)) { kt->position = before.position + delta; } }
        } else if (m_tool == Tool::Rotate) { // about +Y: the pointer's angle around the pivot on screen
            const Vec2 a0 = m_dragFrom - o, a1 = mp - o;
            float angle = std::atan2(a1.y, a1.x) - std::atan2(a0.y, a0.x);
            if (cam.position.y < pivot.y) { angle = -angle; } // seen from below, screen turns the other way
            if (m_snap) { const float step = 15.0f * 3.14159265f / 180.0f; angle = std::round(angle / step) * step; }
            const Quat q = Quat::AxisAngle({0, 1, 0}, angle);
            for (const auto& [e, before] : m_dragStart) {
                if (Transform3D* kt = m_world->Get<Transform3D>(e)) { kt->position = pivot + q.Rotate(before.position - pivot), kt->rotation = q * before.rotation; }
            }
        } else { // scale along the entity's own axes, or uniformly from the centre square
            const Vec2 d = mp - m_dragFrom;
            float f = 1.0f + (m_drag == DragMode::Free ? (d.x + d.y) * 0.5f / 70.0f : alongAxis(k) / len);
            f = std::max(0.01f, f);
            if (m_snap) { f = std::max(0.1f, std::round(f * 10) / 10); }
            const Vec3 s = m_drag == DragMode::Free ? Vec3{f, f, f} : k == 0 ? Vec3{f, 1, 1} : k == 1 ? Vec3{1, f, 1} : Vec3{1, 1, f};
            for (const auto& [e, before] : m_dragStart) {
                if (Transform3D* kt = m_world->Get<Transform3D>(e)) {
                    kt->scale = {before.scale.x * s.x, before.scale.y * s.y, before.scale.z * s.z};
                    const Vec3 off = start.rotation.Conjugate().Rotate(before.position - pivot);
                    kt->position = pivot + start.rotation.Rotate(Vec3{off.x * s.x, off.y * s.y, off.z * s.z});
                }
            }
        }
    }
    /// Ends a gizmo drag: one undo step for the whole subtree, if anything changed.
    void EndDrag() {
        bool changed = false;
        for (const auto& [k, before] : m_dragStart) {
            const Transform3D* kt = m_world->Get<Transform3D>(k);
            changed |= kt && std::memcmp(kt, &before, sizeof(Transform3D)) != 0;
        }
        if (changed) {
            const char* verb = m_tool == Tool::Move ? "Move" : m_tool == Tool::Rotate ? "Rotate" : "Scale";
            PushSnapshotUndo(std::string(verb) + " " + NameOf(m_selected), m_dragSnapshot);
            m_status = std::string(verb) + " " + NameOf(m_selected);
        }
        m_drag = DragMode::None;
    }

    void Draw3D() {
        const Vec2 px = m_r2->ViewportPixels();
        const int w = std::max(int(px.x), 16), h = std::max(int(px.y), 16);
        if (!m_target.IsValid() || w != m_targetW || h != m_targetH) {
            if (m_target.IsValid()) { m_r3->DestroyViewTarget(m_target); }
            m_target = m_r3->CreateViewTarget(w, h), m_targetW = w, m_targetH = h;
        }
        if (!m_sphere.IsValid()) { m_sphere = m_r3->CreateMesh(MakeSphere(1.0f, 24, 12)), m_box = m_r3->CreateMesh(MakeBox({1, 1, 1})); }
        const Camera3D cam = OrbitCamera();
        m_r3->BeginView(m_target, cam, Color{0.09f, 0.1f, 0.12f, 1});
        m_r3->SetAmbient(Color{0.45f, 0.5f, 0.58f, 1}, Color{0.2f, 0.19f, 0.18f, 1});
        m_r3->AddLight(Light3D::Sun({-0.4f, -1.0f, -0.3f}, Color{1, 0.97f, 0.9f, 1}, 2.5f, true));
        Material3D grid;
        grid.unlit = true, grid.castsShadows = false;
        for (int i = -10; i <= 10; ++i) { // 1 m grid, every 5th brighter
            grid.baseColor = i % 5 == 0 ? Color{0.3f, 0.32f, 0.36f, 1} : Color{0.18f, 0.19f, 0.22f, 1};
            m_r3->Draw(m_box, grid, Mat4::Trs({float(i), -0.005f, 0}, {}, {0.015f, 0.01f, 20.0f}));
            m_r3->Draw(m_box, grid, Mat4::Trs({0, -0.005f, float(i)}, {}, {20.0f, 0.01f, 0.015f}));
        }
        m_world->Each<Transform3D>([&](Entity e, Transform3D& t) {
            const Marker* mk = m_world->Get<Marker>(e);
            Material3D m;
            m.baseColor = mk ? mk->color : Color{0.7f, 0.7f, 0.7f, 1};
            if (e == m_selected) { m.emissive = {0.12f, 0.09f, 0.0f}; }
            const float r = mk ? mk->radius : 0.3f;
            m_r3->Draw(m_sphere, m, Mat4::Trs(t.position, t.rotation, t.scale * r));
            Material3D nose; // the facing (-Z): a small dark box at the front
            nose.baseColor = {0.05f, 0.05f, 0.06f, 1};
            m_r3->Draw(m_box, nose, Mat4::Trs(t.position + t.rotation.Rotate(Vec3{0, 0, -r}), t.rotation, t.scale * (r * 0.3f)));
        });
        m_r3->EndView();
        // the picture and an overlay (parent links, names, the gizmo) in world space with one unit per pixel
        m_r2->SetClearColor(Color{0.09f, 0.1f, 0.12f, 1});
        m_r2->SetCamera(Camera2D{{px.x * 0.5f, px.y * 0.5f}, 0, px, 1});
        SpriteDraw sprite;
        sprite.texture = m_target, sprite.space = DrawSpace::World, sprite.transform.position = px * 0.5f, sprite.size = px, sprite.layer = -30000;
        m_r2->DrawSprite(sprite);
        m_world->Each<Transform3D, Parent>([&](Entity, Transform3D& t, Parent& p) {
            const Transform3D* pt = m_world->Get<Transform3D>(p.entity);
            Vec2 a, b;
            if (pt && Project(cam, t.position, a) && Project(cam, pt->position, b)) { m_r2->DrawLine(a, b, 1.5f, Color{0.6f, 0.6f, 0.65f, 0.6f}, -5); }
        });
        m_world->Each<Transform3D>([&](Entity e, Transform3D& t) {
            const Marker* mk = m_world->Get<Marker>(e);
            Vec2 p;
            float depth;
            if (Project(cam, t.position, p, &depth)) {
                const float r = (mk ? mk->radius : 0.3f) * FocalPx(cam) / depth;
                m_r2->DrawText(NameOf(e), p + Vec2{r + 4, r}, 14, Color{0.9f, 0.92f, 0.95f, 0.9f}, 3, DrawSpace::World);
            }
        });
        const Transform3D* t = m_world->Get<Transform3D>(m_selected);
        Vec2 o;
        if (!t || !Project(cam, t->position, o)) { return; }
        Vec3 axes[3];
        float len;
        Axes3D(cam, *t, axes, len);
        const Color colours[3] = {{0.95f, 0.3f, 0.3f, 1}, {0.4f, 0.9f, 0.35f, 1}, {0.3f, 0.5f, 1.0f, 1}};
        if (m_tool == Tool::Rotate) {
            const std::vector<Vec2> ring = RingPoints(cam, t->position, len);
            for (std::size_t i = 1; i < ring.size(); ++i) { m_r2->DrawLine(ring[i - 1], ring[i], m_drag == DragMode::Free ? 4.0f : 3.0f, colours[1], 10); }
            return;
        }
        const DragMode modes[3] = {DragMode::X, DragMode::Y, DragMode::Z};
        for (int k = 0; k < 3; ++k) {
            Vec2 e;
            if (!Project(cam, t->position + axes[k] * len, e)) { continue; }
            m_r2->DrawLine(o, e, m_drag == modes[k] ? 4.0f : 3.0f, colours[k], 10);
            if (m_tool == Tool::Move) { m_r2->DrawCircle(e, 5, colours[k], 10); }
            else { m_r2->DrawRect(e, {10, 10}, 0, colours[k], 10); }
        }
        m_r2->DrawRect(o, {12, 12}, 0, m_drag == DragMode::Free ? Color{1, 1, 1, 1} : Color{1, 1, 1, 0.6f}, 11);
    }

    void SceneInput() {
        if (m_ui.WantMouse()) { if (!m_input->IsMouseDown(MouseButton::Left)) { m_drag = DragMode::None; } return; }
        if (m_view3d) { SceneInput3D(); return; }
        const Vec2 wheel = m_input->MouseWheel();
        if (wheel.y != 0) { m_camera.zoom = std::clamp(m_camera.zoom * (wheel.y > 0 ? 1.15f : 1.0f / 1.15f), 0.1f, 20.0f); }
        const Vec2 mw = MouseWorld();
        if (m_input->IsMouseDown(MouseButton::Right)) {
            if (m_panning) { m_camera.center = m_camera.center - (mw - m_panFrom); }
            else { m_panning = true; }
            m_panFrom = MouseWorld();
        } else {
            m_panning = false;
        }
        if (m_tool == Tool::Tiles) { // left drag paints (one undo step per stroke)
            int tx = 0, ty = 0;
            m_tilemap.WorldToTile(mw, tx, ty);
            if (m_input->WasMousePressed(MouseButton::Left)) { m_strokeBefore = TilesText(), m_painting = true, m_lastTileX = INT32_MIN; }
            if (m_painting && m_input->IsMouseDown(MouseButton::Left) && (tx != m_lastTileX || ty != m_lastTileY)) {
                if (m_lastTileX == INT32_MIN) { PaintAt(tx, ty); }
                else { // every tile on the line from the last one (a fast drag leaves no gaps)
                    int x = m_lastTileX, y = m_lastTileY;
                    const int dx = std::abs(tx - x), dy = -std::abs(ty - y), sx = x < tx ? 1 : -1, sy = y < ty ? 1 : -1;
                    for (int err = dx + dy, guard = 0; guard < 4096; ++guard) {
                        if (x == tx && y == ty) { break; }
                        const int e2 = 2 * err;
                        if (e2 >= dy) { err += dy, x += sx; }
                        if (e2 <= dx) { err += dx, y += sy; }
                        PaintAt(x, y);
                    }
                }
                m_lastTileX = tx, m_lastTileY = ty;
            }
            if (m_painting && !m_input->IsMouseDown(MouseButton::Left)) {
                m_painting = false;
                const std::string after = TilesText();
                if (after != m_strokeBefore) {
                    m_undo.Push({"Paint tiles", [this, b = m_strokeBefore] { RestoreTiles(b); }, [this, after] { RestoreTiles(after); }});
                }
            }
            return;
        }
        const float px = PixelSize();
        Transform3D* sel = m_world->Get<Transform3D>(m_selected);
        if (m_input->WasMousePressed(MouseButton::Left)) {
            m_drag = DragMode::None;
            if (sel) { // gizmo first
                const Vec2 o = Top(*sel);
                const float len = 60 * px, grab = 9 * px;
                if (m_tool == Tool::Rotate) {
                    if (std::abs((mw - o).Length() - len) < grab) { m_drag = DragMode::Free; }
                } else {
                    Vec2 ux, uz;
                    HandleAxes(*sel, ux, uz);
                    const Vec2 rel = mw - o;
                    auto onAxis = [&](Vec2 u) { const float a = rel.Dot(u); return a > 0 && a < len + grab && std::abs(rel.Dot({-u.y, u.x})) < grab; };
                    if (std::abs(rel.x) < grab && std::abs(rel.y) < grab) { m_drag = DragMode::Free; }
                    else if (onAxis(ux)) { m_drag = DragMode::X; }
                    else if (onAxis(uz)) { m_drag = DragMode::Z; }
                }
                if (m_drag != DragMode::None) {
                    m_dragFrom = mw, m_dragStartPos = sel->position;
                    m_dragStart.clear(); // the subtree's transforms when the drag began (children follow their parent)
                    for (Entity k : scene::Subtree(*m_world, m_selected)) {
                        if (const Transform3D* kt = m_world->Get<Transform3D>(k)) { m_dragStart.push_back({k, *kt}); }
                    }
                    m_dragSnapshot = scene::Save(*m_world, nullptr, &m_opts);
                }
            }
            if (m_drag == DragMode::None) { // pick the nearest marker under the pointer
                Entity best = kNullEntity;
                float bestD = 1e9f;
                m_world->Each<Transform3D>([&](Entity e, Transform3D& t) {
                    const Marker* mk = m_world->Get<Marker>(e);
                    const float r = std::max(mk ? mk->radius : 0.3f, 8 * px);
                    const float d = (Top(t) - mw).Length();
                    if (d < r && d < bestD) { best = e, bestD = d; }
                });
                m_selected = best;
            }
        }
        if (m_drag != DragMode::None && sel) {
            if (!m_input->IsMouseDown(MouseButton::Left)) {
                bool changed = false;
                for (const auto& [k, before] : m_dragStart) {
                    const Transform3D* kt = m_world->Get<Transform3D>(k);
                    changed |= kt && std::memcmp(kt, &before, sizeof(Transform3D)) != 0;
                }
                if (changed) { // one undo step for the whole subtree (a snapshot: children moved too)
                    const char* verb = m_tool == Tool::Move ? "Move" : m_tool == Tool::Rotate ? "Rotate" : "Scale";
                    PushSnapshotUndo(std::string(verb) + " " + NameOf(m_selected), m_dragSnapshot);
                    m_status = std::string(verb) + " " + NameOf(m_selected);
                }
                m_drag = DragMode::None;
                return;
            }
            const Vec2 o = Top(m_dragStart.front().second);
            const Vec3 pivot = m_dragStart.front().second.position;
            if (m_tool == Tool::Move) {
                const Vec2 d = mw - m_dragFrom;
                Vec3 p = m_dragStartPos;
                if (m_drag != DragMode::Z) { p.x += d.x; }
                if (m_drag != DragMode::X) { p.z -= d.y; }
                if (m_snap) { p.x = std::round(p.x * 2) / 2, p.z = std::round(p.z * 2) / 2; }
                const Vec3 delta = p - m_dragStartPos;
                for (const auto& [k, before] : m_dragStart) {
                    if (Transform3D* kt = m_world->Get<Transform3D>(k)) { kt->position = before.position + delta; }
                }
            } else if (m_tool == Tool::Rotate) { // about +Y: the top view looks down it, so the angle turns counter-clockwise
                const Vec2 a0 = m_dragFrom - o, a1 = mw - o;
                float angle = std::atan2(a1.y, a1.x) - std::atan2(a0.y, a0.x);
                if (m_snap) { const float step = 15.0f * 3.14159265f / 180.0f; angle = std::round(angle / step) * step; }
                const Quat q = Quat::AxisAngle({0, 1, 0}, angle);
                for (const auto& [k, before] : m_dragStart) {
                    if (Transform3D* kt = m_world->Get<Transform3D>(k)) {
                        kt->position = pivot + q.Rotate(before.position - pivot);
                        kt->rotation = q * before.rotation;
                    }
                }
            } else { // scale: along X / Z, or uniformly from the centre square
                const float len = 60 * px;
                const Vec2 d = mw - m_dragFrom;
                Vec2 ux, uz;
                HandleAxes(m_dragStart.front().second, ux, uz);
                const float along = m_drag == DragMode::X ? d.Dot(ux) : m_drag == DragMode::Z ? d.Dot(uz) : (d.x + d.y) * 0.5f;
                float f = std::max(0.01f, 1.0f + along / len);
                if (m_snap) { f = std::max(0.1f, std::round(f * 10) / 10); }
                const Vec3 axes = m_drag == DragMode::X ? Vec3{f, 1, 1} : m_drag == DragMode::Z ? Vec3{1, 1, f} : Vec3{f, f, f};
                for (const auto& [k, before] : m_dragStart) {
                    if (Transform3D* kt = m_world->Get<Transform3D>(k)) {
                        kt->scale = {before.scale.x * axes.x, before.scale.y * axes.y, before.scale.z * axes.z};
                        // children keep their place relative to the parent, scaled along the parent's own axes
                        const Quat frame = m_dragStart.front().second.rotation;
                        const Vec3 off = frame.Conjugate().Rotate(before.position - pivot);
                        kt->position = pivot + frame.Rotate(Vec3{off.x * axes.x, off.y * axes.y, off.z * axes.z});
                    }
                }
            }
        }
    }

    void Draw() {
        m_clock += m_dt;
        if (m_view3d) { Draw3D(); imui::Render(m_ui, *m_r2); return; }
        m_r2->SetClearColor(Color{0.09f, 0.1f, 0.12f, 1});
        m_r2->SetCamera(m_camera);
        const Vec2 extent = m_camera.VisibleExtent(m_r2->ViewportPixels());
        const float px = PixelSize();
        // grid (1 m, every 5th brighter)
        const Vec2 lo = m_camera.center - extent * 0.5f, hi = m_camera.center + extent * 0.5f;
        const float step = m_camera.zoom < 0.4f ? 5.0f : 1.0f;
        for (float x = std::floor(lo.x / step) * step; x <= hi.x; x += step) {
            const bool major = std::fmod(std::abs(x), step * 5) < 0.01f;
            m_r2->DrawLine({x, lo.y}, {x, hi.y}, px * (major ? 1.5f : 1.2f), major ? Color{0.25f, 0.27f, 0.3f, 1} : Color{0.16f, 0.17f, 0.2f, 1}, -10);
        }
        for (float y = std::floor(lo.y / step) * step; y <= hi.y; y += step) {
            const bool major = std::fmod(std::abs(y), step * 5) < 0.01f;
            m_r2->DrawLine({lo.x, y}, {hi.x, y}, px * (major ? 1.5f : 1.2f), major ? Color{0.25f, 0.27f, 0.3f, 1} : Color{0.16f, 0.17f, 0.2f, 1}, -10);
        }
        // tiles (both layers), and the brush square under the mouse
        {
            const Rect view{lo, hi};
            for (int l = 0; l < m_tilemap.LayerCount(); ++l) { m_tilemap.Draw(*m_r2, view, m_time + m_clock, l, std::int16_t(-9 + l)); }
            if (m_tool == Tool::Tiles && !m_ui.WantMouse()) {
                int tx = 0, ty = 0;
                m_tilemap.WorldToTile(MouseWorld(), tx, ty);
                const Vec2 c = m_tilemap.TileToWorld(tx, ty) + Vec2{0.5f, 0.5f} * m_tilemap.tileSize;
                m_r2->DrawRect(c, Vec2{1, 1} * m_tilemap.tileSize, 0, m_brush == Brush::Erase ? Color{1, 0.3f, 0.3f, 0.35f} : Color{1, 1, 1, 0.25f}, -6);
            }
        }
        // parent links, markers, names
        m_world->Each<Transform3D, Parent>([&](Entity, Transform3D& t, Parent& p) {
            if (const Transform3D* pt = m_world->Get<Transform3D>(p.entity)) { m_r2->DrawLine(Top(t), Top(*pt), px * 1.5f, Color{0.5f, 0.5f, 0.55f, 0.6f}, -5); }
        });
        m_world->Each<Transform3D>([&](Entity e, Transform3D& t) {
            const Marker* mk = m_world->Get<Marker>(e);
            const float r = mk ? mk->radius : 0.3f;
            const Color c = mk ? mk->color : Color{0.7f, 0.7f, 0.7f, 1};
            m_r2->DrawCircle(Top(t), r, c, 0);
            // facing (the rotation's forward, -Z, seen from above)
            const Vec3 f = t.rotation.Rotate(Vec3{0, 0, -1});
            m_r2->DrawLine(Top(t), Top(t) + Vec2{f.x, -f.z} * r, px * 2, Color{0, 0, 0, 0.6f}, 1);
            if (e == m_selected) { m_r2->DrawRing(Top(t), r + 4 * px, 2 * px, Color{1, 0.8f, 0.2f, 1}, 2); }
            m_r2->DrawText(NameOf(e), Top(t) + Vec2{r + 4 * px, r}, 14 * px, Color{0.9f, 0.92f, 0.95f, 0.9f}, 3, DrawSpace::World);
        });
        // gizmo
        if (const Transform3D* t = m_tool == Tool::Tiles ? nullptr : m_world->Get<Transform3D>(m_selected)) {
            const Vec2 o = Top(*t);
            const float len = 60 * px;
            const bool x = m_drag == DragMode::X, z = m_drag == DragMode::Z, free = m_drag == DragMode::Free;
            const Color red{0.95f, 0.3f, 0.3f, 1}, blue{0.3f, 0.5f, 1.0f, 1};
            if (m_tool == Tool::Rotate) {
                m_r2->DrawRing(o, len, px * (free ? 4 : 3), Color{0.4f, 0.95f, 0.4f, 1}, 10);
                const Vec3 f = t->rotation.Rotate(Vec3{0, 0, -1});
                m_r2->DrawLine(o, o + Vec2{f.x, -f.z} * len, px * 2, Color{0.4f, 0.95f, 0.4f, 0.8f}, 10);
            } else {
                Vec2 ux, uz;
                HandleAxes(*t, ux, uz);
                m_r2->DrawLine(o, o + ux * len, px * (x ? 4 : 3), red, 10);
                m_r2->DrawLine(o, o + uz * len, px * (z ? 4 : 3), blue, 10);
                if (m_tool == Tool::Move) {
                    m_r2->DrawCircle(o + ux * len, 5 * px, red, 10);
                    m_r2->DrawCircle(o + uz * len, 5 * px, blue, 10);
                } else {
                    m_r2->DrawRect(o + ux * len, Vec2{10, 10} * px, std::atan2(ux.y, ux.x), red, 10);
                    m_r2->DrawRect(o + uz * len, Vec2{10, 10} * px, std::atan2(ux.y, ux.x), blue, 10);
                }
                m_r2->DrawRect(o, Vec2{12, 12} * px, 0, free ? Color{1, 1, 1, 1} : Color{1, 1, 1, 0.6f}, 11);
            }
        }
        imui::Render(m_ui, *m_r2);
    }

    enum class DragMode { None, X, Y, Z, Free };
    enum class Tool { Move, Rotate, Scale, Tiles };
    enum class Brush { Tile, Terrain, Erase };
    tiles::TileSet m_tileSet;
    tiles::Tilemap m_tilemap{2};
    tiles::Terrain m_grass;
    TextureId m_tileTexture{};
    tiles::TileId m_tile = 1;
    int m_tileLayer = 0, m_tileFlags = 0, m_lastTileX = 0, m_lastTileY = 0;
    Brush m_brush = Brush::Tile;
    bool m_painting = false;
    std::string m_strokeBefore;
    double m_clock = 0;
    EngineContext m_ctx{};
    World* m_world = nullptr;
    IInput* m_input = nullptr;
    IRenderer2D* m_r2 = nullptr;
    IRenderer3D* m_r3 = nullptr;
    // 3D view: an orbit camera around `m_orbitTarget`; meshes created on first use
    bool m_view3d = false;
    Vec3 m_orbitTarget{0, 0, 0};
    float m_orbitYaw = 0.6f, m_orbitPitch = 0.6f, m_orbitDistance = 12.0f;
    TextureId m_target{};
    int m_targetW = 0, m_targetH = 0;
    MeshId m_sphere{}, m_box{};
    Vec2 m_orbitFrom{};
    bool m_orbiting = false;
    imui::Context m_ui;
    std::vector<char32_t> m_typed;
    UndoStack m_undo;
    std::string m_scenePath, m_status, m_snapshot;
    Entity m_selected{};
    Camera2D m_camera{{0, 0}, 0, {16, 9}, 1};
    bool m_snap = true, m_playing = false, m_paused = false, m_stepOnce = false, m_panning = false, m_wasEditing = false;
    float m_time = 0, m_dt = 0;
    float m_euler[3] = {};
    int m_addIndex = -1;
    DragMode m_drag = DragMode::None;
    Vec2 m_dragFrom{}, m_panFrom{};
    Vec3 m_dragStartPos{};
    std::vector<std::pair<Entity, Transform3D>> m_dragStart;
    std::string m_dragSnapshot;
    Tool m_tool = Tool::Move;
    scene::Options m_opts;
    std::vector<std::string> m_overrides;
    Entity m_overridesFor{};
    std::uint64_t m_overridesAt = ~0ull;
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Macro editor";
    std::string scenePath = "user/editor/scene.json";
    CommandLine cli("editor", "The Macro scene editor: hierarchy, inspector (reflected components), top-down scene view with move /\n"
                              "rotate / scale gizmos (W / E / R), undo / redo, prefabs and play-in-editor.");
    cli.Option("--scene", "FILE", "scene file to open / save (default user/editor/scene.json)", scenePath);
    cli.Example("", "open the default scene (a demo scene the first time)").Example("--scene levels/one.json", "edit another file");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<Editor>(scenePath));
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
