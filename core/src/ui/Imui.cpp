#include "macro/core/ui/Imui.hpp"
#include "macro/core/Profiler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"

namespace macro::imui {
namespace {
std::uint64_t Fnv(std::string_view s, std::uint64_t h) {
    for (const char c : s) { h = (h ^ std::uint8_t(c)) * 1099511628211ull; }
    return h;
}
Color Mix(Color a, Color b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }
bool Inside(Rect r, Vec2 p) { return p.x >= r.min.x && p.x < r.max.x && p.y >= r.min.y && p.y < r.max.y; }
} // namespace

Input InputFrom(const IInput& input, std::span<const char32_t> typed, float dt) {
    Input in;
    in.viewport = input.WindowSize();
    const Vec2 m = input.MousePosition();
    in.mouse = {m.x, in.viewport.y - m.y}; // (platform: origin bottom-left)
    in.mouseDown[0] = input.IsMouseDown(MouseButton::Left), in.mouseDown[1] = input.IsMouseDown(MouseButton::Right), in.mouseDown[2] = input.IsMouseDown(MouseButton::Middle);
    in.wheel = input.MouseWheel();
    in.typed.assign(typed.begin(), typed.end());
    TextEdit::Modifiers mods;
    mods.shift = input.IsKeyDown(Key::LeftShift) || input.IsKeyDown(Key::RightShift);
#if defined(__APPLE__)
    mods.ctrl = input.IsKeyDown(Key::LeftSuper) || input.IsKeyDown(Key::RightSuper);
#else
    mods.ctrl = input.IsKeyDown(Key::LeftControl) || input.IsKeyDown(Key::RightControl);
#endif
    mods.alt = input.IsKeyDown(Key::LeftAlt) || input.IsKeyDown(Key::RightAlt);
    for (const Key k : {Key::Left, Key::Right, Key::Home, Key::End, Key::Backspace, Key::Delete, Key::Enter, Key::Escape, Key::Tab, Key::Space, Key::A, Key::C, Key::V, Key::X, Key::Z, Key::Y}) {
        const bool letter = k == Key::A || k == Key::C || k == Key::V || k == Key::X || k == Key::Z || k == Key::Y;
        if (input.WasKeyPressed(k) && (!letter || mods.ctrl)) { in.keys.push_back({k, mods}); }
    }
    in.dt = dt;
    return in;
}

// ---- frame -------------------------------------------------------------------------------------------------------

void Context::BeginFrame(const Input& input) {
    const bool down = input.mouseDown[0];
    m_pressed = down && !m_mouseWasDown, m_released = !down && m_mouseWasDown;
    m_mouseWasDown = down;
    m_in = input;
    ++m_frame;
    m_hot = 0, m_overlay.clear(), m_out.clear();
    // the window under the mouse: the topmost one containing it (from last frame's rectangles)
    DockLayout();
    m_hoverWindow = 0;
    int best = -1;
    for (auto& [id, w] : m_windows) {
        if (w.lastFrame + 1 < m_frame || w.hiddenTab) { continue; }
        if (w.dock != DockSide::None) { // docked: below every floating window
            const Rect a = m_dockRect[int(w.dock)];
            if (Inside(a, m_in.mouse) && best < 0) { best = 0, m_hoverWindow = id; }
            continue;
        }
        const Rect r{w.pos, w.pos + (w.collapsed ? Vec2{w.size.x, style.titleHeight} : w.size)};
        if (Inside(r, m_in.mouse) && w.order > best) { best = w.order, m_hoverWindow = id; }
    }
    // menus: last frame's popups are above every window
    m_menuRectsLast.swap(m_menuRects), m_menuRects.clear();
    m_menuRowsLast.swap(m_menuRows), m_menuRows.clear();
    m_menuHeaders.clear();
    m_menuHover = 0;
    for (std::size_t k = 0; k < m_menuOpen.size(); ++k) {
        const auto it = m_menuRectsLast.find(m_menuOpen[k]);
        if (it != m_menuRectsLast.end() && Inside(it->second, m_in.mouse)) { m_menuHover = m_menuOpen[k]; }
    }
    if (m_menuHover) { m_hoverWindow = 0; }
    m_wantMouse = m_hoverWindow != 0 || m_active != 0 || m_menuHover != 0;
    if (m_pressed && m_hoverWindow && m_windows[m_hoverWindow].dock == DockSide::None) { m_windows[m_hoverWindow].order = ++m_topOrder; } // raise
    if (m_pressed && !m_hoverWindow) { m_focus = 0; }                                  // click outside: no text focus
    // keyboard navigation (not while a text field has the keys)
    m_navLast.swap(m_navOrder), m_navOrder.clear(), m_navMove = 0, m_navPress = false;
    if (m_pressed) { m_nav = 0; } // (the mouse took over)
    if (m_focus == 0) {
        for (const Input::KeyPress& k : m_in.keys) {
            if (k.key == Key::Tab) { m_navMove = k.mods.shift ? -1 : 1; }
            else if ((k.key == Key::Enter || k.key == Key::Space) && m_nav) { m_navPress = true; }
            else if (k.key == Key::Escape) { m_nav = 0; if (!m_menuOpen.empty()) { m_menuOpen.pop_back(); } }
        }
    }
    if (m_navMove && !m_navLast.empty()) {
        const auto at = std::find(m_navLast.begin(), m_navLast.end(), m_nav);
        const std::ptrdiff_t n = std::ptrdiff_t(m_navLast.size());
        const std::ptrdiff_t i = at == m_navLast.end() ? (m_navMove > 0 ? 0 : n - 1) : ((at - m_navLast.begin()) + m_navMove + n) % n;
        m_nav = m_navLast[std::size_t(i)];
    }
}

void Context::EndFrame() {
    if (!m_in.mouseDown[0]) { m_active = 0; }
    // menus: a press outside every popup and bar entry closes them; a menu nobody drew this frame is gone
    if (!m_menuOpen.empty()) {
        bool inside = false;
        for (const auto& [id, r] : m_menuRects) { inside = inside || Inside(r, m_in.mouse); }
        for (const Rect& r : m_menuHeaders) { inside = inside || Inside(r, m_in.mouse); }
        if ((m_pressed && !inside) || m_menuRects.empty()) { m_menuOpen.clear(); }
    }
    std::vector<Window*> shown;
    for (auto& [id, w] : m_windows) { if (w.lastFrame == m_frame) { shown.push_back(&w); } }
    std::sort(shown.begin(), shown.end(), [](const Window* a, const Window* b) { // docked first (underneath), then by z
        const bool da = a->dock != DockSide::None, db = b->dock != DockSide::None;
        return da != db ? da : a->order < b->order;
    });
    for (Window* w : shown) { m_out.insert(m_out.end(), w->draws.begin(), w->draws.end()); }
    m_out.insert(m_out.end(), m_overlay.begin(), m_overlay.end());
}

// ---- helpers -------------------------------------------------------------------------------------------------------

Context::Id Context::MakeId(std::string_view label) const {
    std::uint64_t h = m_idStack.empty() ? 1469598103934665603ull : m_idStack.back();
    if (m_current) { h = Fnv(m_current->title, h ^ 0x5bd1e995ull); }
    return Fnv(label, h) | 1u;
}
std::string_view Context::Shown(std::string_view label) {
    const std::size_t at = label.find("##");
    return at == std::string_view::npos ? label : label.substr(0, at);
}
float Context::Measure(std::string_view t, float height) const {
    const float h = height > 0 ? height : style.fontSize;
    return measure ? measure(t, h) : float(t.size()) * h * 0.55f;
}
bool Context::MouseIn(Rect r) const { return Inside(r, m_in.mouse); }

void Context::Add(Draw d) { if (m_current) { m_current->draws.push_back(std::move(d)); } }
void Context::AddRect(Rect r, Color c, float rounding) { Add({Draw::Kind::Rect, r, c, rounding < 0 ? style.rounding : rounding, {}}); }
void Context::AddText(Vec2 topLeft, std::string_view t, Color c, float height) {
    if (t.empty()) { return; }
    Add({Draw::Kind::Text, {topLeft, topLeft + Vec2{Measure(t, height), height > 0 ? height : style.fontSize}}, c, height > 0 ? height : style.fontSize, std::string(t)});
}

Rect Context::Place(Vec2 size) {
    if (m_sameLine) {
        m_cursor = {m_lastItem.x, m_lineStart.y};
        m_sameLine = false;
    } else {
        m_lineStart = m_cursor = {m_current->pos.x + style.padding + m_indent, m_cursor.y};
        m_lineHeight = 0;
    }
    const Rect r{m_cursor, m_cursor + size};
    m_lineHeight = std::max(m_lineHeight, size.y);
    m_lastItem = {r.max.x + style.spacingX, r.min.y}; // (SameLine continues here)
    m_cursor = {m_lineStart.x, m_lineStart.y + m_lineHeight + style.spacing};
    return r;
}

bool Context::Behaviour(Id id, Rect r, bool* held) {
    const bool clipped = m_current && (r.max.y < m_current->pos.y + style.titleHeight || r.min.y > m_current->pos.y + m_current->size.y);
    const bool hover = !clipped && MouseIn(r) && m_hoverWindow == (m_current ? m_current->id : 0) && (m_active == 0 || m_active == id);
    m_lastHovered = hover;
    if (hover) { m_hot = id; }
    if (hover && m_pressed) { m_active = id; }
    const bool clicked = m_active == id && m_released && hover;
    if (held) { *held = m_active == id && m_in.mouseDown[0]; }
    m_lastActive = m_active == id && m_in.mouseDown[0];
    return clicked;
}

bool Context::Nav(Id id, Rect r) {
    m_navOrder.push_back(id);
    if (m_nav != id) { return false; }
    Add({Draw::Kind::Outline, {r.min - Vec2{2, 2}, r.max + Vec2{2, 2}}, style.accent, style.rounding + 1, {}}); // the focus ring
    return m_navPress;
}
int Context::NavStep(Id id) const {
    if (m_nav != id || m_focus != 0) { return 0; }
    int step = 0;
    for (const Input::KeyPress& k : m_in.keys) { step += k.key == Key::Right ? 1 : k.key == Key::Left ? -1 : 0; }
    return step;
}

// ---- windows -------------------------------------------------------------------------------------------------------

Context::Id Context::WindowId(std::string_view title) { return Fnv(title, 0x77696e646f77ull) | 1u; }

void Context::Dock(Window& w, DockSide side) {
    if (w.dock == side) { if (side != DockSide::None) { m_dockActive[int(side)] = w.id; } return; } // (again: its tab shown)
    if (w.dock == DockSide::None) { w.floatSize = w.size; }
    else if (side == DockSide::None) { w.size = w.floatSize.x > 0 ? w.floatSize : w.size; }
    w.dock = side, w.collapsed = false;
    if (side != DockSide::None) { w.dockSerial = ++m_dockSerial, m_dockActive[int(side)] = w.id; }
}

void Context::DockWindow(std::string_view title, DockSide side) {
    auto [it, fresh] = m_windows.try_emplace(WindowId(title));
    Window& w = it->second;
    if (fresh) { w.title = std::string(title), w.id = it->first, w.size = {300, 240}, w.pos = {40, 40}, w.order = ++m_topOrder; }
    Dock(w, side);
}

void Context::DockLayout() {
    bool used[5] = {};
    for (const auto& [id, w] : m_windows) { if (w.dock != DockSide::None && w.lastFrame + 1 >= m_frame) { used[int(w.dock)] = true; } }
    const Vec2 v = m_in.viewport;
    for (int s = 1; s < 5; ++s) { m_dockSize[s] = std::clamp(m_dockSize[s], 60.0f, (s <= 2 ? v.x : v.y) * 0.45f); }
    const float top = used[3] ? m_dockSize[3] : 0, bottom = used[4] ? m_dockSize[4] : 0;
    const float left = used[1] ? m_dockSize[1] : 0, right = used[2] ? m_dockSize[2] : 0;
    m_dockRect[3] = {{0, 0}, {v.x, top}};
    m_dockRect[4] = {{0, v.y - bottom}, {v.x, v.y}};
    m_dockRect[1] = {{0, top}, {left, v.y - bottom}};
    m_dockRect[2] = {{v.x - right, top}, {v.x, v.y - bottom}};
    m_free = {{left, top}, {v.x - right, v.y - bottom}};
}

bool Context::BeginDocked(Window& w, Id id) {
    const int side = int(w.dock);
    const Rect area = m_dockRect[side];
    w.pos = area.min, w.size = area.max - area.min;
    // the edge's tabs, in docking order; the shown one is m_dockActive (the first if that one is gone)
    std::vector<Window*> tabs;
    for (auto& [tid, t] : m_windows) { if (t.dock == w.dock && (t.lastFrame + 1 >= m_frame || &t == &w)) { tabs.push_back(&t); } }
    std::sort(tabs.begin(), tabs.end(), [](const Window* a, const Window* b) { return a->dockSerial < b->dockSerial; });
    if (std::none_of(tabs.begin(), tabs.end(), [&](const Window* t) { return t->id == m_dockActive[side]; })) { m_dockActive[side] = tabs.front()->id; }
    w.hiddenTab = m_dockActive[side] != id;
    if (w.hiddenTab) { return false; }
    const float th = style.titleHeight;
    AddRect({w.pos, w.pos + w.size}, style.window, 0);
    AddRect({w.pos, w.pos + Vec2{w.size.x, th}}, style.title, 0);
    float x = w.pos.x + 2;
    for (Window* t : tabs) { // a tab: click shows it, dragging it out floats it
        const std::string_view label = Shown(t->title);
        const float tw = Measure(label) + 18;
        const Rect r{{x, w.pos.y + 2}, {x + tw, w.pos.y + th}};
        const Id tabId = t->id ^ 0x5;
        bool held = false;
        const bool wasActive = m_active == tabId;
        Behaviour(tabId, r, &held);
        if (held && !wasActive) { m_dragOffset = m_in.mouse; }
        if (held) {
            m_dockActive[side] = t->id;
            if ((m_in.mouse - m_dragOffset).Length() > 10) { // out: float at the pointer, keep dragging by its title
                Dock(*t, DockSide::None);
                t->pos = m_in.mouse - Vec2{30, th * 0.5f}, t->order = ++m_topOrder;
                m_active = t->id ^ 0x1, m_dragOffset = m_in.mouse - t->pos, m_dockDrag = t->id;
            }
        }
        AddRect(r, t->id == id ? style.titleActive : (m_hot == tabId ? style.frameHot : style.title), 3);
        AddText(r.min + Vec2{9, (th - 2 - style.fontSize) * 0.5f}, label, t->id == id ? style.text : style.textDim);
        x += tw + 2;
    }
    // splitter: the inner edge
    Rect split{};
    if (w.dock == DockSide::Left) { split = {{area.max.x - 5, area.min.y}, {area.max.x, area.max.y}}; }
    if (w.dock == DockSide::Right) { split = {{area.min.x, area.min.y}, {area.min.x + 5, area.max.y}}; }
    if (w.dock == DockSide::Top) { split = {{area.min.x, area.max.y - 5}, {area.max.x, area.max.y}}; }
    if (w.dock == DockSide::Bottom) { split = {{area.min.x, area.min.y}, {area.max.x, area.min.y + 5}}; }
    bool resizing = false;
    Behaviour(id ^ 0x6, split, &resizing);
    if (resizing) {
        const Vec2 v = m_in.viewport;
        m_dockSize[side] = w.dock == DockSide::Left ? m_in.mouse.x : w.dock == DockSide::Right ? v.x - m_in.mouse.x
                         : w.dock == DockSide::Top ? m_in.mouse.y : v.y - m_in.mouse.y;
    }
    if (resizing || m_hot == (id ^ 0x6)) { AddRect(split, style.accent, 0); }
    Add({Draw::Kind::Outline, {w.pos, w.pos + w.size}, style.border, 0, {}});
    return true;
}

bool Context::Begin(std::string_view title, Vec2 position, Vec2 size, bool* open) {
    const Id id = WindowId(title);
    auto [it, fresh] = m_windows.try_emplace(id);
    Window& w = it->second;
    if (fresh) { w.title = std::string(title), w.pos = position, w.size = size, w.order = ++m_topOrder, w.id = id; }
    if (w.title.empty()) { w.title = std::string(title); }
    w.lastFrame = m_frame, w.draws.clear(), w.hiddenTab = false;
    m_current = &w;
    m_idStack.push_back(Fnv(title, 0x9e3779b97f4a7c15ull));
    const float th = style.titleHeight;
    if (w.dock != DockSide::None) {
        if (!BeginDocked(w, id)) { return false; }
    } else {
    // title bar: drag; the triangle collapses; the cross closes
    const Rect bar{w.pos, w.pos + Vec2{w.size.x, th}};
    const Rect toggle{w.pos, w.pos + Vec2{th, th}};
    const Rect close{w.pos + Vec2{w.size.x - th, 0}, w.pos + Vec2{w.size.x, th}};
    const Id barId = id ^ 0x1, toggleId = id ^ 0x2, closeId = id ^ 0x3, gripId = id ^ 0x4;
    bool dragging = false;
    if (Behaviour(toggleId, toggle)) { w.collapsed = !w.collapsed; }
    if (open && Behaviour(closeId, close)) { *open = false; }
    if (m_active != toggleId && m_active != closeId) {
        const bool wasActive = m_active == barId;
        Behaviour(barId, bar, &dragging);
        if (dragging && !wasActive) { m_dragOffset = m_in.mouse - w.pos; }
        if (dragging) { w.pos = m_in.mouse - m_dragOffset; }
    }
    // resize grip (bottom-right)
    if (!w.collapsed) {
        const Rect grip{w.pos + w.size - Vec2{14, 14}, w.pos + w.size};
        bool resizing = false;
        const bool was = m_active == gripId;
        Behaviour(gripId, grip, &resizing);
        if (resizing && !was) { m_dragOffset = w.pos + w.size - m_in.mouse; }
        if (resizing) { w.size = {std::max(m_in.mouse.x + m_dragOffset.x - w.pos.x, 120.0f), std::max(m_in.mouse.y + m_dragOffset.y - w.pos.y, th + 40)}; }
    }
    // docking: while the title is dragged, targets at the screen edges; let go over one to dock there
    const DockSide sides[4] = {DockSide::Left, DockSide::Right, DockSide::Top, DockSide::Bottom};
    const Vec2 v = m_in.viewport, mid = v * 0.5f;
    const Rect targets[4] = {{{8, mid.y - 22}, {52, mid.y + 22}}, {{v.x - 52, mid.y - 22}, {v.x - 8, mid.y + 22}},
                             {{mid.x - 22, 8}, {mid.x + 22, 52}}, {{mid.x - 22, v.y - 52}, {mid.x + 22, v.y - 8}}};
    if (dragging) { m_dockDrag = id; }
    if (m_dockDrag == id) {
        for (int k = 0; k < 4; ++k) {
            const bool over = Inside(targets[k], m_in.mouse);
            if (dragging) {
                m_overlay.push_back({Draw::Kind::Rect, targets[k], over ? style.accent : style.frameActive, style.rounding, {}});
                m_overlay.push_back({Draw::Kind::Outline, targets[k], style.border, style.rounding, {}});
            } else if (over && m_released) {
                Dock(w, sides[k]);
            }
        }
        if (!dragging) { m_dockDrag = 0; }
        if (w.dock != DockSide::None) { DockLayout(); m_idStack.pop_back(); m_current = nullptr; return Begin(title, position, size, open); }
    }
    const bool top = w.order == m_topOrder;
    const float full = w.collapsed ? th : w.size.y;
    AddRect({w.pos, w.pos + Vec2{w.size.x, full}}, style.window);
    AddRect(bar, top ? style.titleActive : style.title);
    AddText(w.pos + Vec2{7, (th - style.fontSize) * 0.5f}, w.collapsed ? ">" : "v", style.textDim); // (collapse toggle)
    AddText(w.pos + Vec2{th, (th - style.fontSize) * 0.5f}, Shown(title), style.text);
    if (open) { AddText(close.min + Vec2{(th - Measure("x")) * 0.5f, (th - style.fontSize) * 0.5f}, "x", m_hot == closeId ? style.accent : style.textDim); }
    Add({Draw::Kind::Outline, {w.pos, w.pos + Vec2{w.size.x, full}}, style.border, style.rounding, {}});
    if (w.collapsed || (open && !*open)) { return false; }
    }
    // content: scrolled by the wheel when the mouse is over this window, clipped to the client area
    const Rect client{w.pos + Vec2{0, th}, w.pos + w.size};
    const float viewH = client.max.y - client.min.y - style.padding;
    if (m_hoverWindow == id && m_in.wheel.y != 0 && m_active == 0) { w.scroll -= m_in.wheel.y * style.itemHeight * 2; }
    w.scroll = std::clamp(w.scroll, 0.0f, std::max(0.0f, w.contentHeight - viewH));
    Add({Draw::Kind::PushClip, {client.min, client.max}, {}, 0, {}});
    m_cursor = {w.pos.x + style.padding, client.min.y + style.padding - w.scroll};
    m_lineStart = m_cursor, m_lineHeight = 0, m_indent = 0, m_sameLine = false;
    return true;
}

void Context::End() {
    Window* w = m_current;
    if (!w) { return; }
    if (!w->collapsed && !w->draws.empty()) {
        const float top = w->pos.y + style.titleHeight + style.padding - w->scroll;
        w->contentHeight = m_cursor.y - top;
        const bool clipping = std::any_of(w->draws.begin(), w->draws.end(), [](const Draw& d) { return d.kind == Draw::Kind::PushClip; });
        if (clipping) { Add({Draw::Kind::PopClip, {}, {}, 0, {}}); }
        // scrollbar when the content is taller than the window
        const float viewH = w->size.y - style.titleHeight - style.padding;
        if (w->contentHeight > viewH && viewH > 0) {
            const float trackTop = w->pos.y + style.titleHeight + 2, trackH = w->size.y - style.titleHeight - 18;
            const float barH = std::max(16.0f, trackH * viewH / w->contentHeight);
            const float t = w->scroll / std::max(w->contentHeight - viewH, 1.0f);
            const float x = w->pos.x + w->size.x - style.scrollbar - 2;
            AddRect({{x, trackTop + (trackH - barH) * t}, {x + style.scrollbar, trackTop + (trackH - barH) * t + barH}}, style.frameActive, style.scrollbar * 0.5f);
        }
        // resize grip (floating windows)
        const Vec2 c = w->pos + w->size;
        if (w->dock == DockSide::None) {
        Add({Draw::Kind::Line, {c - Vec2{12, 3}, c - Vec2{3, 12}}, style.textDim, 1.5f, {}});
        Add({Draw::Kind::Line, {c - Vec2{7, 3}, c - Vec2{3, 7}}, style.textDim, 1.5f, {}});
        }
    }
    m_idStack.pop_back();
    m_current = nullptr;
}

std::string Context::SaveLayout() const {
    std::string out = "sizes";
    for (int s = 1; s < 5; ++s) { out += " " + std::to_string(int(m_dockSize[s])); }
    out += "\n";
    for (const auto& [id, w] : m_windows) { // title last: it may hold spaces
        const Vec2 size = w.dock == DockSide::None ? w.size : w.floatSize;
        out += "window " + std::to_string(int(w.dock)) + " " + std::to_string(w.dockSerial) + " " + std::to_string(int(w.pos.x)) + " " +
               std::to_string(int(w.pos.y)) + " " + std::to_string(int(size.x)) + " " + std::to_string(int(size.y)) + " " + w.title + "\n";
    }
    return out;
}

void Context::LoadLayout(std::string_view text) {
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string line(text.substr(at, end - at));
        at = end + 1;
        int d = 0, serial = 0, x = 0, y = 0, w = 0, h = 0, n = 0;
        int s1 = 0, s2 = 0, s3 = 0, s4 = 0;
        if (std::sscanf(line.c_str(), "sizes %d %d %d %d", &s1, &s2, &s3, &s4) == 4) {
            m_dockSize[1] = float(s1), m_dockSize[2] = float(s2), m_dockSize[3] = float(s3), m_dockSize[4] = float(s4);
        } else if (std::sscanf(line.c_str(), "window %d %d %d %d %d %d %n", &d, &serial, &x, &y, &w, &h, &n) == 6 && n > 0 && d >= 0 && d < 5) {
            const std::string title = line.substr(std::size_t(n));
            auto [it, fresh] = m_windows.try_emplace(WindowId(title));
            Window& win = it->second;
            if (fresh) { win.id = it->first, win.order = ++m_topOrder; }
            win.title = title, win.pos = {float(x), float(y)}, win.size = win.floatSize = {float(std::max(w, 120)), float(std::max(h, 60))};
            win.dock = DockSide(d), win.dockSerial = std::uint32_t(serial);
            m_dockSerial = std::max(m_dockSerial, win.dockSerial);
        }
    }
}

// ---- layout --------------------------------------------------------------------------------------------------------

void Context::SameLine(float spacing) {
    m_sameLine = true;
    if (spacing >= 0) { m_lastItem.x += spacing - style.spacingX; }
}
void Context::Spacing() { if (m_current) { m_cursor.y += style.spacing * 2; } }
void Context::Separator() {
    if (!m_current) { return; }
    const Rect r = Place({m_current->size.x - style.padding * 2 - m_indent, 1});
    AddRect(r, style.separator, 0);
}
void Context::Indent() { m_indent += style.indent; }
void Context::Unindent() { m_indent = std::max(0.0f, m_indent - style.indent); }
void Context::PushId(std::string_view id) { m_idStack.push_back(Fnv(id, m_idStack.empty() ? 7 : m_idStack.back())); }
void Context::PushId(int id) { char b[16]; std::snprintf(b, sizeof b, "#%d", id); PushId(b); }
void Context::PopId() { if (!m_idStack.empty()) { m_idStack.pop_back(); } }

// ---- widgets -------------------------------------------------------------------------------------------------------

void Context::Text(std::string_view text) { TextColored(style.text, text); }
void Context::TextColored(Color colour, std::string_view text) {
    if (!m_current) { return; }
    const Rect r = Place({Measure(text), style.itemHeight});
    m_lastHovered = MouseIn(r) && m_hoverWindow == m_current->id;
    AddText({r.min.x, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, text, colour);
}

bool Context::Button(std::string_view label, Vec2 size) {
    if (!m_current) { return false; }
    const std::string_view shown = Shown(label);
    const Vec2 s{size.x > 0 ? size.x : Measure(shown) + style.padding * 2, size.y > 0 ? size.y : style.itemHeight};
    const Rect r = Place(s);
    const Id id = MakeId(label);
    bool held = false;
    const bool clicked = Behaviour(id, r, &held) | Nav(id, r);
    AddRect(r, held ? style.buttonActive : m_hot == id ? style.buttonHot : style.button);
    AddText({r.min.x + (s.x - Measure(shown)) * 0.5f, r.min.y + (s.y - style.fontSize) * 0.5f}, shown, style.text);
    return clicked;
}

void Context::Image(TextureId texture, Vec2 size, Rect uv, Color tint) {
    if (!m_current) { return; }
    const Rect r = Place(size);
    Draw d{Draw::Kind::Image, r, tint, 0, {}};
    d.texture = texture, d.uv = uv;
    Add(std::move(d));
}

bool Context::ImageButton(std::string_view label, TextureId texture, Vec2 size, Rect uv, bool selected) {
    if (!m_current) { return false; }
    const Rect r = Place({size.x + 4, size.y + 4});
    const Id id = MakeId(label);
    bool held = false;
    const bool clicked = Behaviour(id, r, &held) | Nav(id, r);
    AddRect(r, selected ? style.accent : held ? style.buttonActive : m_hot == id ? style.frameHot : style.frame, 2);
    Draw d{Draw::Kind::Image, {{r.min.x + 2, r.min.y + 2}, {r.max.x - 2, r.max.y - 2}}, Color::White(), 0, {}};
    d.texture = texture, d.uv = uv;
    Add(std::move(d));
    return clicked;
}

bool Context::Checkbox(std::string_view label, bool* value) {
    if (!m_current || !value) { return false; }
    const std::string_view shown = Shown(label);
    const float box = style.itemHeight - 4;
    const Rect r = Place({box + style.spacing + Measure(shown), style.itemHeight});
    const Id id = MakeId(label);
    const bool clicked = Behaviour(id, r) | Nav(id, r);
    if (clicked) { *value = !*value; }
    const Rect b{{r.min.x, r.min.y + 2}, {r.min.x + box, r.min.y + 2 + box}};
    AddRect(b, m_hot == id ? style.frameHot : style.frame);
    if (*value) { AddRect({b.min + Vec2{4, 4}, b.max - Vec2{4, 4}}, style.accent, 2); }
    AddText({b.max.x + style.spacing, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, style.text);
    return clicked;
}

bool Context::RadioButton(std::string_view label, int* value, int option) {
    if (!m_current || !value) { return false; }
    const std::string_view shown = Shown(label);
    const float box = style.itemHeight - 4;
    const Rect r = Place({box + style.spacing + Measure(shown), style.itemHeight});
    const Id id = MakeId(label);
    const bool clicked = Behaviour(id, r) | Nav(id, r);
    if (clicked) { *value = option; }
    const Rect b{{r.min.x, r.min.y + 2}, {r.min.x + box, r.min.y + 2 + box}};
    AddRect(b, m_hot == id ? style.frameHot : style.frame, box * 0.5f);
    if (*value == option) { AddRect({b.min + Vec2{5, 5}, b.max - Vec2{5, 5}}, style.accent, (box - 10) * 0.5f); }
    AddText({b.max.x + style.spacing, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, style.text);
    return clicked;
}

bool Context::SliderFloat(std::string_view label, float* value, float min, float max, int decimals) {
    if (!m_current || !value || !(max > min)) { return false; }
    const std::string_view shown = Shown(label);
    const Rect r = Place({style.sliderWidth + style.spacing + Measure(shown), style.itemHeight});
    const Rect track{r.min, {r.min.x + style.sliderWidth, r.max.y}};
    const Id id = MakeId(label);
    bool held = false;
    Behaviour(id, track, &held);
    Nav(id, track);
    const float before = *value;
    if (held) { *value = min + std::clamp((m_in.mouse.x - track.min.x) / style.sliderWidth, 0.0f, 1.0f) * (max - min); }
    if (const int step = NavStep(id)) { *value = std::clamp(*value + float(step) * (max - min) / 100.0f, min, max); } // (1 % a key)
    const float t = std::clamp((*value - min) / (max - min), 0.0f, 1.0f);
    AddRect(track, held ? style.frameActive : m_hot == id ? style.frameHot : style.frame);
    const float knobX = track.min.x + 3 + t * (style.sliderWidth - 14);
    AddRect({{knobX, track.min.y + 3}, {knobX + 8, track.max.y - 3}}, style.accent, 2);
    char text[48];
    std::snprintf(text, sizeof text, "%.*f", std::clamp(decimals, 0, 6), double(*value));
    AddText({track.min.x + (style.sliderWidth - Measure(text)) * 0.5f, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, text, style.text);
    AddText({track.max.x + style.spacing, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, style.text);
    return *value != before;
}

bool Context::DragFloat(std::string_view label, float* value, float speed, int decimals, float width) {
    if (!m_current || !value) { return false; }
    const std::string_view shown = Shown(label);
    const float w = width > 0 ? width : style.sliderWidth;
    const Rect r = Place({w + (shown.empty() ? 0.0f : style.spacing + Measure(shown)), style.itemHeight});
    const Rect box{r.min, {r.min.x + w, r.max.y}};
    const Id id = MakeId(label);
    bool held = false;
    if (m_active != id) { m_dragStart[id] = m_in.mouse.x; }
    Behaviour(id, box, &held);
    m_lastActive = held;
    const float before = *value;
    if (held) {
        float& last = m_dragStart[id];
        const float dx = m_in.mouse.x - last;
        last = m_in.mouse.x;
        *value += dx * speed;
    }
    AddRect(box, held ? style.frameActive : m_hot == id ? style.frameHot : style.frame);
    char text[48];
    std::snprintf(text, sizeof text, "%.*f", std::clamp(decimals, 0, 6), double(*value));
    AddText({box.min.x + (w - Measure(text)) * 0.5f, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, text, style.text);
    if (!shown.empty()) { AddText({box.max.x + style.spacing, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, style.text); }
    return *value != before;
}

bool Context::DragFloat3(std::string_view label, float* xyz, float speed, int decimals) {
    if (!m_current || !xyz) { return false; }
    const float w = (style.sliderWidth - 2 * style.spacing) / 3.0f;
    bool changed = false, active = false;
    PushId(label);
    for (int k = 0; k < 3; ++k) {
        if (k) { SameLine(style.spacing); }
        const char* axis[3] = {"##x", "##y", "##z"};
        changed |= DragFloat(axis[k], &xyz[k], speed, decimals, w);
        active |= m_lastActive;
    }
    PopId();
    SameLine(style.spacing);
    Text(Shown(label));
    m_lastActive = active;
    return changed;
}

bool Context::Selectable(std::string_view label, bool selected) {
    if (!m_current) { return false; }
    const Rect r = Place({std::max(m_current->size.x - style.padding * 2 - m_indent, 40.0f), style.itemHeight});
    const Id id = MakeId(label);
    const bool clicked = Behaviour(id, r) | Nav(id, r);
    if (selected || m_hot == id) { AddRect(r, selected ? style.frameActive : style.frameHot); }
    AddText({r.min.x + 4, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, Shown(label), style.text);
    return clicked;
}

bool Context::TreeNode(std::string_view label, bool selected, bool leaf, bool* clicked, bool openByDefault) {
    if (clicked) { *clicked = false; }
    if (!m_current) { return false; }
    const Id id = MakeId(label);
    auto [it, fresh] = m_open.try_emplace(id, openByDefault);
    const Rect r = Place({std::max(m_current->size.x - style.padding * 2 - m_indent, 40.0f), style.itemHeight});
    const Rect arrow{r.min, {r.min.x + style.fontSize + 4, r.max.y}};
    const Rect body{{arrow.max.x, r.min.y}, r.max};
    if (!leaf && Behaviour(id ^ 0x9e3779b97f4a7c15ull, arrow)) { it->second = !it->second; }
    const bool hit = Behaviour(id, body);
    if (clicked) { *clicked = hit; }
    if (selected || m_hot == id) { AddRect(r, selected ? style.frameActive : style.frameHot); }
    if (!leaf) { AddText({r.min.x + 3, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, it->second ? "v" : ">", style.textDim); }
    AddText({body.min.x + 2, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, Shown(label), style.text);
    const bool open = !leaf && it->second;
    if (open) { Indent(); }
    return open;
}

bool Context::SliderInt(std::string_view label, int* value, int min, int max) {
    if (!value) { return false; }
    float f = float(*value);
    SliderFloat(label, &f, float(min), float(max), 0);
    const int v = std::clamp(int(std::lround(f)), min, max);
    const bool changed = v != *value;
    *value = v;
    // (the number shown was drawn from the float: redraw it rounded)
    return changed;
}

bool Context::InputText(std::string_view label, std::string& value, float width) {
    if (!m_current) { return false; }
    const std::string_view shown = Shown(label);
    const float w = width > 0 ? width : style.sliderWidth;
    const Rect r = Place({w + style.spacing + Measure(shown), style.itemHeight});
    const Rect box{r.min, {r.min.x + w, r.max.y}};
    const Id id = MakeId(label);
    TextEdit& edit = m_edits[id];
    if (m_focus != id && edit.Text() != value) { edit.SetText(value); }
    if (Behaviour(id, box)) { m_focus = id; }
    if (m_nav == id && m_focus != id && m_navMove) { m_focus = id; } // (tabbed into: typing goes here)
    Nav(id, box);
    if (m_pressed && m_hot == id) { // caret where clicked: the nearest character boundary
        std::size_t best = 0;
        float bestD = 1e30f;
        for (std::size_t i = 0; i <= value.size(); i = i < value.size() ? edit.NextChar(i) : i + 1) {
            const float x = box.min.x + 6 + Measure(std::string_view(value).substr(0, i));
            if (std::fabs(x - m_in.mouse.x) < bestD) { bestD = std::fabs(x - m_in.mouse.x), best = i; }
            if (i >= value.size()) { break; }
        }
        edit.SetText(value), edit.SetCaret(best);
    }
    bool changed = false;
    if (m_focus == id) {
        for (const char32_t c : m_in.typed) { changed |= edit.Type(c); }
        for (const Input::KeyPress& k : m_in.keys) {
            const TextEdit::Result res = edit.HandleKey(k.key, k.mods, clipboard);
            changed |= res == TextEdit::Result::Edited;
            if (res == TextEdit::Result::Submit || res == TextEdit::Result::Cancel || k.key == Key::Tab) { m_focus = 0; }
        }
        if (changed) { value = edit.Text(); }
    }
    const bool focused = m_focus == id;
    AddRect(box, focused ? style.frameActive : m_hot == id ? style.frameHot : style.frame);
    if (focused) { Add({Draw::Kind::Outline, box, style.accent, style.rounding, {}}); }
    Add({Draw::Kind::PushClip, {box.min + Vec2{2, 0}, box.max - Vec2{2, 0}}, {}, 0, {}});
    const float ty = r.min.y + (style.itemHeight - style.fontSize) * 0.5f;
    if (focused && edit.HasSelection()) {
        const auto [a, b] = edit.Selection();
        const float xa = box.min.x + 6 + Measure(std::string_view(value).substr(0, a)), xb = box.min.x + 6 + Measure(std::string_view(value).substr(0, b));
        AddRect({{xa, ty - 1}, {xb, ty + style.fontSize + 1}}, Mix(style.frameActive, style.accent, 0.6f), 0);
    }
    AddText({box.min.x + 6, ty}, value, style.text);
    if (focused && std::fmod(float(m_frame) * m_in.dt, 1.0f) < 0.6f) { // blinking caret
        const float x = box.min.x + 6 + Measure(std::string_view(value).substr(0, edit.Caret()));
        AddRect({{x, ty - 1}, {x + 1.5f, ty + style.fontSize + 1}}, style.text, 0);
    }
    Add({Draw::Kind::PopClip, {}, {}, 0, {}});
    AddText({box.max.x + style.spacing, ty}, shown, style.text);
    return changed;
}

void Context::ProgressBar(float fraction, std::string_view overlay) {
    if (!m_current) { return; }
    const Rect r = Place({std::max(m_current->size.x - style.padding * 2 - m_indent, 40.0f), style.itemHeight});
    AddRect(r, style.frame);
    const float t = std::clamp(fraction, 0.0f, 1.0f);
    if (t > 0) { AddRect({r.min, {r.min.x + (r.max.x - r.min.x) * t, r.max.y}}, style.accent); }
    char text[32];
    if (overlay.empty()) { std::snprintf(text, sizeof text, "%.0f%%", double(t * 100)), overlay = text; }
    AddText({(r.min.x + r.max.x - Measure(overlay)) * 0.5f, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, overlay, style.text);
}

bool Context::CollapsingHeader(std::string_view label, bool openByDefault) {
    if (!m_current) { return false; }
    const Id id = MakeId(label);
    auto [it, fresh] = m_open.try_emplace(id, openByDefault);
    const Rect r = Place({std::max(m_current->size.x - style.padding * 2 - m_indent, 40.0f), style.itemHeight});
    if (Behaviour(id, r) | Nav(id, r)) { it->second = !it->second; }
    AddRect(r, m_hot == id ? style.frameHot : style.frame);
    AddText({r.min.x + 6, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, it->second ? "v" : ">", style.textDim);
    AddText({r.min.x + 6 + style.fontSize, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, Shown(label), style.text);
    return it->second;
}

bool Context::Combo(std::string_view label, int* current, std::span<const std::string_view> items) {
    if (!m_current || !current) { return false; }
    const std::string_view shown = Shown(label);
    const Rect r = Place({style.sliderWidth + style.spacing + Measure(shown), style.itemHeight});
    const Rect box{r.min, {r.min.x + style.sliderWidth, r.max.y}};
    const Id id = MakeId(label);
    const bool wasOpen = m_comboOpen == id;
    if (Behaviour(id, box)) { m_comboOpen = wasOpen ? 0 : id; }
    Nav(id, box);
    const int before = *current;
    if (const int step = NavStep(id); step && !items.empty()) { *current = std::clamp(*current + step, 0, int(items.size()) - 1); } // (Left / Right pick)
    AddRect(box, m_hot == id || m_comboOpen == id ? style.frameHot : style.frame);
    const float ty = r.min.y + (style.itemHeight - style.fontSize) * 0.5f;
    if (*current >= 0 && std::size_t(*current) < items.size()) { AddText({box.min.x + 6, ty}, items[std::size_t(*current)], style.text); }
    AddText({box.max.x - style.fontSize, ty}, "v", style.textDim);
    AddText({box.max.x + style.spacing, ty}, shown, style.text);
    bool changed = *current != before;
    if (m_comboOpen == id && wasOpen) { // the list, above everything (the overlay); picked on release
        for (std::size_t i = 0; i < items.size(); ++i) {
            const Rect row{{box.min.x, box.max.y + float(i) * style.itemHeight}, {box.max.x, box.max.y + float(i + 1) * style.itemHeight}};
            const bool hover = MouseIn(row);
            m_overlay.push_back({Draw::Kind::Rect, row, hover ? style.buttonHot : style.window, 0, {}});
            m_overlay.push_back({Draw::Kind::Text, {{row.min.x + 6, row.min.y + (style.itemHeight - style.fontSize) * 0.5f}, row.max}, style.text, style.fontSize, std::string(items[i])});
            if (hover) { m_wantMouse = true; }
            if (hover && m_released) { *current = int(i), changed = true, m_comboOpen = 0; }
        }
        const Rect list{{box.min.x, box.max.y}, {box.max.x, box.max.y + float(items.size()) * style.itemHeight}};
        m_overlay.push_back({Draw::Kind::Outline, list, style.border, 0, {}});
        if (m_released && !MouseIn(list) && !MouseIn(box)) { m_comboOpen = 0; }
    }
    return changed;
}

// ---- tables, plots, colours ------------------------------------------------------------------------------------------

bool Context::BeginTable(std::string_view id, int columns, float width) {
    if (!m_current || columns < 1) { return false; }
    PushId(id);
    Table& t = m_table;
    t = {};
    t.columns = columns, t.column = -1, t.savedIndent = m_indent;
    t.x0 = m_current->pos.x + style.padding + m_indent;
    t.width = width > 0 ? width : std::max(m_current->size.x - style.padding * 2 - m_indent - style.scrollbar, 40.0f);
    t.rowTop = t.rowBottom = m_cursor.y;
    m_sameLine = false;
    return true;
}

void Context::TableNextColumn() {
    Table& t = m_table;
    if (!m_current || t.columns == 0) { return; }
    if (t.column >= 0) { t.rowBottom = std::max(t.rowBottom, m_cursor.y - style.spacing); }
    if (++t.column == t.columns || t.column == 0) { // a new row: under the tallest cell of the last one
        if (t.column == t.columns) {
            t.rowTop = t.rowBottom + style.spacing;
            AddRect({{t.x0, t.rowTop - style.spacing * 0.5f - 0.5f}, {t.x0 + t.width, t.rowTop - style.spacing * 0.5f + 0.5f}}, style.separator, 0);
        }
        t.column = 0, t.rowBottom = t.rowTop;
    }
    const float cell = t.width / float(t.columns);
    m_indent = t.x0 + cell * float(t.column) - (m_current->pos.x + style.padding);
    m_cursor = {t.x0 + cell * float(t.column), t.rowTop};
    m_sameLine = false;
}

void Context::TableHeaders(std::span<const std::string_view> labels) {
    if (!m_current || m_table.columns == 0) { return; }
    for (int c = 0; c < m_table.columns; ++c) {
        TableNextColumn();
        const float cell = m_table.width / float(m_table.columns);
        const Rect r = Place({cell - 2, style.itemHeight});
        AddRect(r, style.title, 0);
        if (std::size_t(c) < labels.size()) { AddText({r.min.x + 4, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, labels[std::size_t(c)], style.text); }
    }
}

void Context::EndTable() {
    Table& t = m_table;
    if (!m_current || t.columns == 0) { return; }
    if (t.column >= 0) { t.rowBottom = std::max(t.rowBottom, m_cursor.y - style.spacing); }
    m_indent = t.savedIndent;
    m_cursor = {m_current->pos.x + style.padding + m_indent, t.rowBottom + style.spacing};
    m_sameLine = false;
    t = {};
    PopId();
}

namespace {
void Range(std::span<const float> v, float& lo, float& hi) {
    if (lo != hi) { return; }
    lo = v.empty() ? 0.0f : *std::min_element(v.begin(), v.end()), hi = v.empty() ? 1.0f : *std::max_element(v.begin(), v.end());
    if (hi <= lo) { hi = lo + 1.0f; }
}
} // namespace

void Context::PlotLines(std::string_view label, std::span<const float> values, float min, float max, Vec2 size) {
    if (!m_current) { return; }
    const std::string_view shown = Shown(label);
    const Vec2 s{size.x > 0 ? size.x : style.sliderWidth, size.y > 0 ? size.y : style.itemHeight * 3};
    const Rect r = Place({s.x + (shown.empty() ? 0.0f : style.spacing + Measure(shown)), s.y});
    const Rect box{r.min, r.min + s};
    AddRect(box, style.frame);
    Range(values, min, max);
    auto at = [&](std::size_t i) {
        const float x = box.min.x + 2 + (s.x - 4) * (values.size() > 1 ? float(i) / float(values.size() - 1) : 0.5f);
        return Vec2{x, box.max.y - 2 - (s.y - 4) * std::clamp((values[i] - min) / (max - min), 0.0f, 1.0f)};
    };
    for (std::size_t i = 1; i < values.size(); ++i) { Add({Draw::Kind::Line, {at(i - 1), at(i)}, style.accent, 1.5f, {}}); }
    if (MouseIn(box) && !values.empty()) { // hover: the value under the pointer
        const std::size_t i = std::min(values.size() - 1, std::size_t(std::max(0.0f, (m_in.mouse.x - box.min.x) / s.x * float(values.size()))));
        char text[32];
        std::snprintf(text, sizeof text, "%zu: %.3g", i, double(values[i]));
        m_lastHovered = true;
        Tooltip(text);
    }
    if (!shown.empty()) { AddText({box.max.x + style.spacing, box.min.y}, shown, style.text); }
}

void Context::PlotHistogram(std::string_view label, std::span<const float> values, float min, float max, Vec2 size) {
    if (!m_current) { return; }
    const std::string_view shown = Shown(label);
    const Vec2 s{size.x > 0 ? size.x : style.sliderWidth, size.y > 0 ? size.y : style.itemHeight * 3};
    const Rect r = Place({s.x + (shown.empty() ? 0.0f : style.spacing + Measure(shown)), s.y});
    const Rect box{r.min, r.min + s};
    AddRect(box, style.frame);
    if (min == max) { min = 0, max = values.empty() ? 1.0f : std::max(*std::max_element(values.begin(), values.end()), 1e-6f); } // (bars from zero)
    const float bar = values.empty() ? 0.0f : (s.x - 4) / float(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        const float h = (s.y - 4) * std::clamp((values[i] - min) / (max - min), 0.0f, 1.0f);
        if (h > 0) { AddRect({{box.min.x + 2 + bar * float(i), box.max.y - 2 - h}, {box.min.x + 2 + bar * float(i + 1) - (bar > 3 ? 1.0f : 0.0f), box.max.y - 2}}, style.accent, 0); }
    }
    if (!shown.empty()) { AddText({box.max.x + style.spacing, box.min.y}, shown, style.text); }
}

bool Context::ColorEdit(std::string_view label, float* rgba, bool alpha) {
    if (!m_current || !rgba) { return false; }
    const std::string_view shown = Shown(label);
    PushId(label);
    const float channelW = 46.0f, sw = style.itemHeight;
    const int n = alpha ? 4 : 3;
    const Rect r = Place({sw + (channelW + 4) * float(n) + style.spacing + Measure(shown), style.itemHeight});
    AddRect({r.min, r.min + Vec2{sw, sw}}, Color{rgba[0], rgba[1], rgba[2], 1.0f});
    bool changed = false;
    static constexpr const char* kNames[4] = {"R", "G", "B", "A"};
    for (int c = 0; c < n; ++c) { // a small slider per channel: drag, or Left / Right when focused
        const Rect box{{r.min.x + sw + 4 + float(c) * (channelW + 4), r.min.y}, {r.min.x + sw + 4 + float(c) * (channelW + 4) + channelW, r.max.y}};
        const Id id = MakeId(kNames[c]);
        bool held = false;
        Behaviour(id, box, &held);
        Nav(id, box);
        const float before = rgba[c];
        if (held) { rgba[c] = std::clamp((m_in.mouse.x - box.min.x) / channelW, 0.0f, 1.0f); }
        if (const int step = NavStep(id)) { rgba[c] = std::clamp(rgba[c] + float(step) / 100.0f, 0.0f, 1.0f); }
        changed |= rgba[c] != before;
        AddRect(box, held ? style.frameActive : m_hot == id ? style.frameHot : style.frame);
        AddRect({box.min, {box.min.x + channelW * std::clamp(rgba[c], 0.0f, 1.0f), box.max.y}}, Color{c == 0 ? 0.6f : 0.25f, c == 1 ? 0.6f : 0.25f, c == 2 ? 0.7f : 0.25f, 0.8f}, 0);
        char text[16];
        std::snprintf(text, sizeof text, "%s %d", kNames[c], int(std::lround(rgba[c] * 255.0f)));
        AddText({box.min.x + 3, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, text, style.text);
    }
    AddText({r.min.x + sw + 4 + float(n) * (channelW + 4) + style.spacing - 4, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, style.text);
    PopId();
    return changed;
}

namespace {
Vec3 HsvToRgb(float h, float s, float v) {
    h = (h - std::floor(h)) * 6.0f;
    const int i = int(h);
    const float f = h - float(i), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    switch (i % 6) {
    case 0: return {v, t, p};
    case 1: return {q, v, p};
    case 2: return {p, v, t};
    case 3: return {p, q, v};
    case 4: return {t, p, v};
    default: return {v, p, q};
    }
}
Vec3 RgbToHsv(float r, float g, float b) {
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    float h = 0;
    if (d > 1e-6f) { h = mx == r ? std::fmod((g - b) / d, 6.0f) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4; h /= 6.0f; if (h < 0) { h += 1; } }
    return {h, mx > 0 ? d / mx : 0.0f, mx};
}
} // namespace

bool Context::ColorPicker(std::string_view label, float* rgb) {
    if (!m_current || !rgb) { return false; }
    const std::string_view shown = Shown(label);
    PushId(label);
    const float side = style.sliderWidth, hueW = 16.0f;
    const Rect r = Place({side + 6 + hueW + style.spacing + Measure(shown), side});
    const Rect sv{r.min, r.min + Vec2{side, side}}, hue{{sv.max.x + 6, sv.min.y}, {sv.max.x + 6 + hueW, sv.max.y}};
    Vec3 hsv = RgbToHsv(rgb[0], rgb[1], rgb[2]);
    const Id svId = MakeId("sv"), hueId = MakeId("hue");
    bool svHeld = false, hueHeld = false;
    Behaviour(svId, sv, &svHeld);
    Behaviour(hueId, hue, &hueHeld);
    Nav(hueId, hue);
    if (hueHeld) { hsv.x = std::clamp((m_in.mouse.y - hue.min.y) / side, 0.0f, 0.9999f); }
    if (const int step = NavStep(hueId)) { hsv.x = std::fmod(hsv.x + float(step) / 72.0f + 1.0f, 1.0f); }
    if (svHeld) { hsv.y = std::clamp((m_in.mouse.x - sv.min.x) / side, 0.0f, 1.0f), hsv.z = 1.0f - std::clamp((m_in.mouse.y - sv.min.y) / side, 0.0f, 1.0f); }
    constexpr int kCells = 12; // (the square and the bar as coarse cells: plain rectangles, any renderer)
    const float cell = side / float(kCells);
    for (int y = 0; y < kCells; ++y) {
        for (int x = 0; x < kCells; ++x) {
            const Vec3 c = HsvToRgb(hsv.x, (float(x) + 0.5f) / kCells, 1.0f - (float(y) + 0.5f) / kCells);
            AddRect({{sv.min.x + float(x) * cell, sv.min.y + float(y) * cell}, {sv.min.x + float(x + 1) * cell, sv.min.y + float(y + 1) * cell}}, Color{c.x, c.y, c.z, 1}, 0);
        }
        const Vec3 h = HsvToRgb((float(y) + 0.5f) / kCells, 1, 1);
        AddRect({{hue.min.x, hue.min.y + float(y) * cell}, {hue.max.x, hue.min.y + float(y + 1) * cell}}, Color{h.x, h.y, h.z, 1}, 0);
    }
    const Vec2 mark{sv.min.x + hsv.y * side, sv.min.y + (1.0f - hsv.z) * side};
    Add({Draw::Kind::Outline, {mark - Vec2{4, 4}, mark + Vec2{4, 4}}, Color{1, 1, 1, 1}, 4, {}});
    AddRect({{hue.min.x - 2, hue.min.y + hsv.x * side - 1}, {hue.max.x + 2, hue.min.y + hsv.x * side + 1}}, Color{1, 1, 1, 1}, 0);
    AddText({hue.max.x + style.spacing, r.min.y}, shown, style.text);
    PopId();
    const Vec3 out = HsvToRgb(hsv.x, hsv.y, hsv.z);
    const bool changed = svHeld || hueHeld || NavStep(hueId) != 0;
    if (changed) { rgb[0] = out.x, rgb[1] = out.y, rgb[2] = out.z; }
    return changed;
}

// ---- menus ----------------------------------------------------------------------------------------------------------

namespace {
bool InTriangle(Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
    auto side = [](Vec2 p0, Vec2 p1, Vec2 p2) { return (p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x); };
    const float d1 = side(a, b, p), d2 = side(b, c, p), d3 = side(c, a, p);
    const bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}
} // namespace

bool InMenuSafeZone(Vec2 pointer, Vec2 anchor, Rect row, Rect sub) {
    if (Inside(sub, pointer)) { return true; }
    const bool right = sub.min.x >= (row.min.x + row.max.x) * 0.5f;
    const float nearX = right ? sub.min.x : sub.max.x, farX = right ? row.max.x : row.min.x;
    // the triangle, its apex pulled back a few pixels so a pointer resting on the row's edge is inside
    const Vec2 apex{anchor.x + (right ? -4.0f : 4.0f), anchor.y};
    if (InTriangle(pointer, apex, {nearX, sub.min.y}, {nearX, sub.max.y})) { return true; }
    // the gap between the row and the sub-menu (a trapezoid: the row's edge to the sub-menu's whole near edge)
    return InTriangle(pointer, {farX, row.min.y}, {farX, row.max.y}, {nearX, sub.max.y}) ||
           InTriangle(pointer, {farX, row.min.y}, {nearX, sub.max.y}, {nearX, sub.min.y});
}

bool Context::BeginMenuBar() {
    if (!m_current) { return false; }
    const Rect r = Place({std::max(m_current->size.x - style.padding * 2 - m_indent, 40.0f), style.itemHeight});
    AddRect(r, style.frame, 0);
    m_menuBarCursor = r.min, m_inMenuBar = true;
    return true;
}
void Context::EndMenuBar() { m_inMenuBar = false; }

Rect Context::MenuRow(float height) {
    MenuLevel& level = m_menuLevels.back();
    const Rect r{level.cursor, {level.rect.min.x + level.width - 4, level.cursor.y + height}};
    level.cursor.y += height;
    return r;
}

void Context::MenuRowHovered(Id row, bool submenu) {
    const std::size_t p = m_menuLevels.size() - 1; // the popup holding the row; its sub-menu would be popup p + 1
    if (m_menuOpen.size() > p + 1 && m_menuOpen[p + 1] != row) { // a sibling's sub-menu is open: heading there?
        const Id open = m_menuOpen[p + 1];
        const auto sub = m_menuRectsLast.find(open), from = m_menuRowsLast.find(open);
        if (sub != m_menuRectsLast.end() && from != m_menuRowsLast.end() && m_menuZoneTime < 0.35f &&
            InMenuSafeZone(m_in.mouse, m_menuAnchor, from->second, sub->second)) {
            m_menuZoneTime += m_in.dt;
            return;
        }
        m_menuOpen.resize(p + 1), m_menuZoneTime = 0;
    }
    if (m_menuOpen.size() > p + 1 && m_menuOpen[p + 1] == row) { m_menuAnchor = m_in.mouse, m_menuZoneTime = 0; return; }
    if (submenu && m_menuOpen.size() == p + 1) { m_menuOpen.push_back(row), m_menuAnchor = m_in.mouse, m_menuZoneTime = 0; }
}

bool Context::BeginMenu(std::string_view label, bool enabled) {
    if (!m_current) { return false; }
    const std::string_view shown = Shown(label);
    const Id id = MakeId(label);
    Vec2 pos{};
    const auto last = m_menuRectsLast.find(id);
    const Vec2 guess = last != m_menuRectsLast.end() ? last->second.max - last->second.min : Vec2{160, 0};
    if (m_menuLevels.empty()) { // an entry on the bar (or a lone menu button)
        const Vec2 size{Measure(shown) + style.padding * 2, style.itemHeight};
        Rect header;
        if (m_inMenuBar) { header = {m_menuBarCursor, m_menuBarCursor + size}, m_menuBarCursor.x += size.x; }
        else { header = Place(size); }
        m_menuHeaders.push_back(header);
        bool held = false;
        const bool clicked = enabled && (Behaviour(id, header, &held) | Nav(id, header));
        const bool open = !m_menuOpen.empty() && m_menuOpen[0] == id;
        if (enabled && (m_pressed && m_hot == id)) { m_menuOpen = open ? std::vector<Id>{} : std::vector<Id>{id}; } // (opens on press, like a desktop)
        else if (clicked && !open && m_menuOpen.empty()) { m_menuOpen = {id}; }
        if (enabled && m_hot == id && !m_menuOpen.empty() && m_menuOpen[0] != id) { m_menuOpen = {id}; } // slide along the bar
        const bool nowOpen = !m_menuOpen.empty() && m_menuOpen[0] == id;
        if (nowOpen || m_hot == id) { AddRect(header, nowOpen ? style.frameActive : style.frameHot, 0); }
        AddText({header.min.x + style.padding, header.min.y + (style.itemHeight - style.fontSize) * 0.5f}, shown, enabled ? style.text : style.textDim);
        if (!nowOpen) { return false; }
        pos = {header.min.x, header.max.y};
        pos.x = std::min(pos.x, m_in.viewport.x - guess.x);
    } else { // a sub-menu row inside the current popup
        MenuLevel& parent = m_menuLevels.back();
        const Rect row = MenuRow(style.itemHeight);
        parent.content = std::max(parent.content, Measure(shown) + style.padding * 2 + 24);
        const bool hover = enabled && Inside(row, m_in.mouse) && m_menuHover == parent.id;
        if (hover) { MenuRowHovered(id, true); }
        const std::size_t p = m_menuLevels.size() - 1;
        const bool open = m_menuOpen.size() > p + 1 && m_menuOpen[p + 1] == id;
        if (hover || open) { m_overlay.push_back({Draw::Kind::Rect, row, open ? style.frameActive : style.buttonHot, 2, {}}); }
        const float ty = row.min.y + (style.itemHeight - style.fontSize) * 0.5f;
        m_overlay.push_back({Draw::Kind::Text, {{row.min.x + style.padding, ty}, row.max}, enabled ? style.text : style.textDim, style.fontSize, std::string(shown)});
        m_overlay.push_back({Draw::Kind::Text, {{row.max.x - style.fontSize, ty}, row.max}, style.textDim, style.fontSize, ">"});
        if (!open) { return false; }
        m_menuRows[id] = row;
        pos = {row.max.x + 2, row.min.y - 4};
        if (pos.x + guess.x > m_in.viewport.x) { pos.x = parent.rect.min.x - guess.x - 2; } // no room on the right: open to the left
    }
    pos.y = std::max(0.0f, std::min(pos.y, m_in.viewport.y - guess.y));
    MenuLevel level;
    level.id = id, level.rect = {pos, pos}, level.cursor = pos + Vec2{4, 4};
    level.width = std::max(guess.x, 120.0f);
    level.background = m_overlay.size();
    m_overlay.push_back({Draw::Kind::Rect, {}, style.window, style.rounding, {}});
    m_overlay.push_back({Draw::Kind::Outline, {}, style.border, style.rounding, {}});
    m_menuLevels.push_back(level);
    return true;
}

void Context::EndMenu() {
    if (m_menuLevels.empty()) { return; }
    const MenuLevel level = m_menuLevels.back();
    m_menuLevels.pop_back();
    const Rect r{level.rect.min, {level.rect.min.x + std::max(level.content + 8.0f, 120.0f), level.cursor.y + 4}};
    m_overlay[level.background].rect = r;
    m_overlay[level.background].color = Color{style.window.r, style.window.g, style.window.b, 1.0f};
    m_overlay[level.background + 1].rect = r;
    m_menuRects[level.id] = r;
}

bool Context::MenuItem(std::string_view label, std::string_view shortcut, bool* checked, bool enabled) {
    if (m_menuLevels.empty()) { return false; }
    MenuLevel& level = m_menuLevels.back();
    const std::string_view shown = Shown(label);
    const Id id = MakeId(label);
    const Rect row = MenuRow(style.itemHeight);
    level.content = std::max(level.content, Measure(shown) + (shortcut.empty() ? 0.0f : Measure(shortcut) + 28) + style.padding * 2 + 18);
    const bool hover = Inside(row, m_in.mouse) && m_menuHover == level.id;
    if (hover) { MenuRowHovered(id, false); }
    const bool picked = hover && enabled && m_released;
    if (hover && enabled) { m_overlay.push_back({Draw::Kind::Rect, row, style.buttonHot, 2, {}}); }
    const float ty = row.min.y + (style.itemHeight - style.fontSize) * 0.5f;
    if (checked && *checked) { m_overlay.push_back({Draw::Kind::Text, {{row.min.x + 4, ty}, row.max}, style.accent, style.fontSize, "*"}); }
    m_overlay.push_back({Draw::Kind::Text, {{row.min.x + style.padding + 10, ty}, row.max}, enabled ? style.text : style.textDim, style.fontSize, std::string(shown)});
    if (!shortcut.empty()) { m_overlay.push_back({Draw::Kind::Text, {{row.max.x - Measure(shortcut) - style.padding, ty}, row.max}, style.textDim, style.fontSize, std::string(shortcut)}); }
    if (picked) {
        if (checked) { *checked = !*checked; }
        m_menuOpen.clear();
    }
    return picked;
}

void Context::MenuSeparator() {
    if (m_menuLevels.empty()) { return; }
    const Rect row = MenuRow(7);
    const float y = (row.min.y + row.max.y) * 0.5f;
    m_overlay.push_back({Draw::Kind::Line, {{row.min.x + 4, y}, {row.max.x - 4, y}}, style.separator, 1, {}});
}

void Context::Tooltip(std::string_view text) {
    if (!m_lastHovered || text.empty()) { return; }
    const Vec2 at = m_in.mouse + Vec2{14, 18};
    const Rect r{at, at + Vec2{Measure(text) + style.padding * 2, style.itemHeight}};
    m_overlay.push_back({Draw::Kind::Rect, r, style.window, style.rounding, {}});
    m_overlay.push_back({Draw::Kind::Outline, r, style.border, style.rounding, {}});
    m_overlay.push_back({Draw::Kind::Text, {{r.min.x + style.padding, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, r.max}, style.text, style.fontSize, std::string(text)});
}

// ---- rendering through IRenderer2D ------------------------------------------------------------------------------------

void ProfilerPanel(Context& ui, const FrameProfiler& profiler, std::size_t frames) {
    const FrameProfiler::Summary sum = profiler.Summarize(frames);
    char line[160];
    std::snprintf(line, sizeof line, "%.0f fps  %.2f ms (p50 %.2f, p99 %.2f, max %.2f)  cpu %.2f ms", sum.fps, sum.averageMs, sum.p50Ms, sum.p99Ms, sum.maxMs, sum.cpuAverageMs);
    ui.Text(line);
    std::vector<float> ms, cpu;
    for (const FrameProfiler::Frame& f : profiler.Recent(frames)) { ms.push_back(f.ms), cpu.push_back(f.cpuMs); }
    const float top = std::max(1.0f, ms.empty() ? 0.0f : *std::max_element(ms.begin(), ms.end()));
    ui.PlotLines("frame ms", ms, 0.0f, top, {300, 60});
    ui.PlotHistogram("cpu ms", cpu, 0.0f, top, {300, 40});
    static constexpr const char* kKinds[5] = {"cpu", "gpu", "wait", "value", "thread"};
    if (ui.BeginTable("profile", 4)) {
        const std::string_view heads[4] = {"name", "kind", "average", "max"};
        ui.TableHeaders(heads);
        for (const FrameProfiler::Row& r : sum.rows) {
            ui.TableNextColumn();
            if (r.overBudget) { ui.TextColored(Color{1.0f, 0.45f, 0.4f, 1}, r.name + " (over budget)"); } else { ui.Text(r.name); }
            ui.TableNextColumn();
            ui.Text(kKinds[std::min<std::size_t>(std::size_t(r.kind), 4)]);
            ui.TableNextColumn();
            std::snprintf(line, sizeof line, r.kind == FrameProfiler::Kind::Value ? "%.2f" : "%.3f ms", r.average);
            ui.Text(line);
            ui.TableNextColumn();
            std::snprintf(line, sizeof line, r.kind == FrameProfiler::Kind::Value ? "%.2f" : "%.3f ms", r.max);
            ui.Text(line);
        }
        ui.EndTable();
    }
}

Style HighContrastStyle() {
    Style s;
    const Color black{0, 0, 0, 1}, white{1, 1, 1, 1}, yellow{1.0f, 0.9f, 0.0f, 1}, grey{0.75f, 0.75f, 0.75f, 1};
    s.text = white, s.textDim = grey, s.window = black, s.title = Color{0.1f, 0.1f, 0.1f, 1}, s.titleActive = Color{0.25f, 0.25f, 0.0f, 1};
    s.frame = Color{0.12f, 0.12f, 0.12f, 1}, s.frameHot = Color{0.25f, 0.25f, 0.25f, 1}, s.frameActive = Color{0.35f, 0.35f, 0.0f, 1};
    s.button = Color{0.15f, 0.15f, 0.15f, 1}, s.buttonHot = Color{0.3f, 0.3f, 0.0f, 1}, s.buttonActive = Color{0.45f, 0.45f, 0.0f, 1};
    s.accent = yellow, s.separator = white, s.border = white;
    return s;
}

Style ScaledStyle(Style s, float scale) {
    scale = std::clamp(scale, 0.5f, 4.0f);
    s.fontSize *= scale, s.padding *= scale, s.spacing *= scale, s.spacingX *= scale, s.itemHeight *= scale, s.titleHeight *= scale, s.rounding *= scale;
    s.sliderWidth *= scale, s.indent *= scale, s.scrollbar *= scale;
    return s;
}

void Render(Context& ui, IRenderer2D& renderer, std::int16_t baseLayer) {
    const CanvasScaler& canvas = renderer.Canvas();
    const Vec2 window = canvas.WindowPixels();
    const float unit = canvas.Reference().height * canvas.Scale(); // canvas units -> pixels (vertical)
    const float unitX = canvas.Reference().width * canvas.Scale();
    if (unit <= 0 || unitX <= 0) { return; }
    ui.measure = [&renderer, unit, unitX](std::string_view t, float height) { return renderer.MeasureText(t, height / unit, DrawSpace::Canvas) * unitX; };
    auto toCanvas = [&](Vec2 p) { return canvas.ToNorm({p.x, window.y - p.y}); };
    auto rectCanvas = [&](Rect r) { const Vec2 a = toCanvas({r.min.x, r.max.y}), b = toCanvas({r.max.x, r.min.y}); return Rect{a, b}; };
    std::int16_t layer = baseLayer;
    for (const Draw& d : ui.Draws()) {
        layer = std::int16_t(std::min<int>(layer + 1, 32700)); // (strictly increasing: draw order = what the context produced)
        switch (d.kind) {
            case Draw::Kind::Rect: {
                const Rect c = rectCanvas(d.rect);
                if (d.size > 0.5f) {
                    renderer.DrawRoundedRect((c.min + c.max) * 0.5f, c.max - c.min, d.size / unit, d.color, 0.0f, layer, DrawSpace::Canvas);
                } else {
                    renderer.DrawRect((c.min + c.max) * 0.5f, c.max - c.min, 0.0f, d.color, layer, DrawSpace::Canvas);
                }
                break;
            }
            case Draw::Kind::Outline: {
                const Rect c = rectCanvas(d.rect);
                renderer.DrawRoundedRect((c.min + c.max) * 0.5f, c.max - c.min, d.size / unit, d.color, 1.0f / unit, layer, DrawSpace::Canvas);
                break;
            }
            case Draw::Kind::Text: renderer.DrawText(d.text, toCanvas(d.rect.min), d.size / unit, d.color, layer, DrawSpace::Canvas); break;
            case Draw::Kind::Line: renderer.DrawLine(toCanvas(d.rect.min), toCanvas(d.rect.max), d.size / unit, d.color, layer, DrawSpace::Canvas); break;
            case Draw::Kind::PushClip: renderer.PushClip(rectCanvas(d.rect), DrawSpace::Canvas); break;
            case Draw::Kind::PopClip: renderer.PopClip(); break;
            case Draw::Kind::Image: {
                const Rect c = rectCanvas(d.rect);
                SpriteDraw sprite;
                sprite.texture = d.texture, sprite.uv = d.uv, sprite.tint = d.color, sprite.layer = layer, sprite.space = DrawSpace::Canvas;
                sprite.transform.position = (c.min + c.max) * 0.5f, sprite.size = c.max - c.min;
                renderer.DrawSprite(sprite);
                break;
            }
        }
    }
}

} // namespace macro::imui
