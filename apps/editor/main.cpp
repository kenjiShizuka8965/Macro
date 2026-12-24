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
#include "macro/core/Undo.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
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

class Editor final : public IModule {
public:
    explicit Editor(std::string scenePath) : m_scenePath(std::move(scenePath)) {}
    std::string_view Name() const override { return "Editor"; }

    bool Initialize(EngineContext& ctx) override {
        m_ctx = ctx;
        m_world = ctx.world;
        m_input = ctx.services->Get<IInput>();
        m_r2 = ctx.services->Get<IRenderer2D>();
        if (!m_input || !m_r2) { ctx.log->Error("Editor", "needs input and render modules"); return false; }
        ctx.events->Subscribe<TextInputEvent>([this](const TextInputEvent& e) { m_typed.push_back(e.codepoint); }, ctx.owner);
        using B = InputBinding;
        m_input->DefineAction({.name = "Editor.Undo", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::Z)}});
        m_input->DefineAction({.name = "Editor.Redo", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::Y), B::FromCombo(KeyMod::Command | KeyMod::Shift, Key::Z)}});
        m_input->DefineAction({.name = "Editor.Save", .type = ActionType::Button, .bindings = {B::FromCombo(KeyMod::Command, Key::S)}});
        m_input->DefineAction({.name = "Editor.Delete", .type = ActionType::Button, .bindings = {B::FromKey(Key::Delete)}});
        m_input->DefineAction({.name = "Editor.Frame", .type = ActionType::Button, .bindings = {B::FromKey(Key::F)}});
        // types used by the inspector must be registered before the first frame
        (void)MACRO_TYPEINFO(Spinner), (void)MACRO_TYPEINFO(Bobber), (void)MACRO_TYPEINFO(Marker);
        if (fs::exists(m_scenePath)) { Open(); } else { NewScene(); }
        ctx.scheduler->Add("Editor.Update", Phase::Update, [this](World&, const FrameTime& t) { Update(t.unscaledDeltaTime); }, ctx.owner);
        ctx.scheduler->Add("Editor.Draw", Phase::Render, [this](World&, const FrameTime&) { Draw(); }, ctx.owner);
        return true;
    }
    void Shutdown(EngineContext&) override {}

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
        if (!scene::Load(w, text, &r, &err)) { m_status = "open failed: " + err; NewScene(); return; }
        m_undo.Clear();
        m_selected = r.created.empty() ? kNullEntity : r.created[0];
        m_status = Format("opened {} ({} entities{})", m_scenePath, r.created.size(), r.warnings.empty() ? std::string() : ", " + r.warnings[0]);
    }
    void Save() {
        if (m_playing) { m_status = "stop playing before saving"; return; }
        m_status = WriteFile(m_scenePath, scene::Save(*m_world)) ? "saved " + m_scenePath : "could not write " + m_scenePath;
    }
    fs::path Folder() const { return fs::path(m_scenePath).parent_path(); }

    // ---- play -----------------------------------------------------------------------------------------------
    void StartPlay() {
        if (m_playing) { m_paused = false; return; }
        m_snapshot = scene::Save(*m_world);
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
            scene::Load(*m_world, m_snapshot, &r);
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
        const std::string after = scene::Save(*m_world);
        m_undo.Push({label, [this, before] { RestoreText(before); }, [this, after] { RestoreText(after); }});
    }
    void RestoreText(const std::string& text) {
        const std::string selectedName = NameOf(m_selected);
        m_world->Clear();
        scene::LoadResult r;
        scene::Load(*m_world, text, &r);
        m_selected = kNullEntity;
        for (Entity e : r.created) { if (NameOf(e) == selectedName) { m_selected = e; } }
    }
    void Delete(Entity e) {
        if (!m_world->IsAlive(e)) { return; }
        const std::string before = scene::Save(*m_world);
        for (Entity x : scene::Subtree(*m_world, e)) { m_world->Destroy(x); }
        m_selected = kNullEntity;
        PushSnapshotUndo("Delete", before);
    }
    void Duplicate(Entity e) {
        if (!m_world->IsAlive(e)) { return; }
        const std::string before = scene::Save(*m_world);
        const std::vector<Entity> tree = scene::Subtree(*m_world, e);
        const Parent* parent = m_world->Get<Parent>(e);
        const Entity keepParent = parent ? parent->entity : kNullEntity;
        scene::LoadResult r;
        scene::Load(*m_world, scene::Save(*m_world, &tree), &r);
        if (!r.created.empty()) {
            m_selected = r.created[0];
            if (keepParent.IsValid()) { m_world->Add(m_selected, Parent{keepParent}); } // (outside the copied set)
            if (Transform3D* t = m_world->Get<Transform3D>(m_selected)) { t->position.x += 1.0f; }
            if (macro::Name* n = m_world->Get<macro::Name>(m_selected)) { *n = macro::Name::From(std::string(n->View()) + " copy"); }
        }
        PushSnapshotUndo("Duplicate", before);
    }
    void SavePrefab(Entity e) {
        const std::vector<Entity> tree = scene::Subtree(*m_world, e);
        const fs::path p = Folder() / "prefabs" / (NameOf(e) + ".json");
        m_status = WriteFile(p, scene::Save(*m_world, &tree)) ? "prefab saved: " + p.string() : "could not write " + p.string();
    }
    void PlacePrefab(const fs::path& p) {
        const std::string before = scene::Save(*m_world);
        scene::LoadResult r;
        std::string err;
        if (!scene::Load(*m_world, ReadFile(p), &r, &err)) { m_status = "prefab: " + err; return; }
        if (!r.created.empty()) {
            m_selected = r.created[0];
            if (Transform3D* t = m_world->Get<Transform3D>(m_selected)) { t->position.x = m_camera.center.x, t->position.z = -m_camera.center.y; }
        }
        PushSnapshotUndo("Place prefab", before);
        m_status = "placed " + p.filename().string();
    }

    // ---- update ---------------------------------------------------------------------------------------------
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
            if (m_input->Action("Editor.Frame").pressed) {
                if (const Transform3D* t = m_world->Get<Transform3D>(m_selected)) { m_camera.center = {t->position.x, -t->position.z}; }
            }
        }
        Toolbar();
        Hierarchy();
        Inspector();
        Assets();
        SceneInput();
        m_ui.EndFrame();
    }

    void Toolbar() {
        const Vec2 view = m_input->WindowSize();
        if (!m_ui.Begin("Toolbar", {286, 8}, {std::max(view.x - 620.0f, 420.0f), 96})) { m_ui.End(); return; }
        if (m_ui.Button("New")) { const std::string before = scene::Save(*m_world); NewScene(); PushSnapshotUndo("New scene", before); }
        m_ui.SameLine();
        if (m_ui.Button("Open")) { Open(); }
        m_ui.SameLine();
        if (m_ui.Button("Save")) { Save(); }
        m_ui.SameLine();
        if (m_ui.Button("Undo") && m_undo.Undo()) { m_status = "undo"; }
        m_ui.SameLine();
        if (m_ui.Button("Redo") && m_undo.Redo()) { m_status = "redo"; }
        m_ui.SameLine();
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
            const std::string before = scene::Save(*m_world);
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
                    const std::string snap = scene::Save(*m_world);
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
                    const std::string snap = scene::Save(*m_world);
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
    float PixelSize() const { return m_camera.VisibleExtent(m_r2->ViewportPixels()).y / std::max(m_r2->ViewportPixels().y, 1.0f); }

    void SceneInput() {
        if (m_ui.WantMouse()) { if (!m_input->IsMouseDown(MouseButton::Left)) { m_drag = DragMode::None; } return; }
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
        const float px = PixelSize();
        Transform3D* sel = m_world->Get<Transform3D>(m_selected);
        if (m_input->WasMousePressed(MouseButton::Left)) {
            m_drag = DragMode::None;
            if (sel) { // gizmo first
                const Vec2 o = Top(*sel);
                const float len = 60 * px, grab = 9 * px;
                if (std::abs(mw.x - o.x) < grab && std::abs(mw.y - o.y) < grab) { m_drag = DragMode::Free; }
                else if (mw.x > o.x && mw.x < o.x + len + grab && std::abs(mw.y - o.y) < grab) { m_drag = DragMode::X; }
                else if (mw.y > o.y && mw.y < o.y + len + grab && std::abs(mw.x - o.x) < grab) { m_drag = DragMode::Z; }
                if (m_drag != DragMode::None) {
                    m_dragFrom = mw, m_dragStartPos = sel->position;
                    m_dragBefore.assign(reinterpret_cast<std::uint8_t*>(sel), reinterpret_cast<std::uint8_t*>(sel) + sizeof(Transform3D));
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
                std::vector<std::uint8_t> after(reinterpret_cast<std::uint8_t*>(sel), reinterpret_cast<std::uint8_t*>(sel) + sizeof(Transform3D));
                if (after != m_dragBefore) {
                    m_undo.Push(reflect::EditCommand(*m_world, m_selected, *reflect::Registry::Get().Find(TypeIdOf<Transform3D>()), m_dragBefore, after));
                    m_status = "moved " + NameOf(m_selected);
                }
                m_drag = DragMode::None;
                return;
            }
            const Vec2 d = mw - m_dragFrom;
            Vec3 p = m_dragStartPos;
            if (m_drag != DragMode::Z) { p.x += d.x; }
            if (m_drag != DragMode::X) { p.z -= d.y; }
            if (m_snap) { p.x = std::round(p.x * 2) / 2, p.z = std::round(p.z * 2) / 2; }
            const Vec3 delta = p - sel->position;
            sel->position = p;
            for (Entity k : scene::Subtree(*m_world, m_selected)) { // children move with their parent
                if (k == m_selected) { continue; }
                if (Transform3D* kt = m_world->Get<Transform3D>(k)) { kt->position = kt->position + delta; }
            }
        }
    }

    void Draw() {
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
        if (const Transform3D* t = m_world->Get<Transform3D>(m_selected)) {
            const Vec2 o = Top(*t);
            const float len = 60 * px;
            const bool x = m_drag == DragMode::X, z = m_drag == DragMode::Z, free = m_drag == DragMode::Free;
            m_r2->DrawLine(o, o + Vec2{len, 0}, px * (x ? 4 : 3), Color{0.95f, 0.3f, 0.3f, 1}, 10);
            m_r2->DrawCircle(o + Vec2{len, 0}, 5 * px, Color{0.95f, 0.3f, 0.3f, 1}, 10);
            m_r2->DrawLine(o, o + Vec2{0, len}, px * (z ? 4 : 3), Color{0.3f, 0.5f, 1.0f, 1}, 10);
            m_r2->DrawCircle(o + Vec2{0, len}, 5 * px, Color{0.3f, 0.5f, 1.0f, 1}, 10);
            m_r2->DrawRect(o, Vec2{12, 12} * px, 0, free ? Color{1, 1, 1, 1} : Color{1, 1, 1, 0.6f}, 11);
        }
        imui::Render(m_ui, *m_r2);
    }

    enum class DragMode { None, X, Z, Free };
    EngineContext m_ctx{};
    World* m_world = nullptr;
    IInput* m_input = nullptr;
    IRenderer2D* m_r2 = nullptr;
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
    std::vector<std::uint8_t> m_dragBefore;
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Macro editor";
    std::string scenePath = "user/editor/scene.json";
    CommandLine cli("editor", "The Macro scene editor: hierarchy, inspector (reflected components), top-down scene view with a move\n"
                              "gizmo, undo / redo, prefabs and play-in-editor.");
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
