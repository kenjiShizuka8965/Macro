#include "macro/core/ui/Imui.hpp"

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
std::string Utf8(char32_t c) {
    std::string s;
    if (c < 0x80) { s += char(c); }
    else if (c < 0x800) { s += char(0xC0 | (c >> 6)), s += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += char(0xE0 | (c >> 12)), s += char(0x80 | ((c >> 6) & 0x3F)), s += char(0x80 | (c & 0x3F)); }
    else { s += char(0xF0 | (c >> 18)), s += char(0x80 | ((c >> 12) & 0x3F)), s += char(0x80 | ((c >> 6) & 0x3F)), s += char(0x80 | (c & 0x3F)); }
    return s;
}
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
    for (const Key k : {Key::Left, Key::Right, Key::Home, Key::End, Key::Backspace, Key::Delete, Key::Enter, Key::Escape, Key::Tab, Key::A, Key::C, Key::V, Key::X, Key::Z, Key::Y}) {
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
    m_wantMouse = m_hoverWindow != 0 || m_active != 0;
    if (m_pressed && m_hoverWindow && m_windows[m_hoverWindow].dock == DockSide::None) { m_windows[m_hoverWindow].order = ++m_topOrder; } // raise
    if (m_pressed && !m_hoverWindow) { m_focus = 0; }                                  // click outside: no text focus
}

void Context::EndFrame() {
    if (!m_in.mouseDown[0]) { m_active = 0; }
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
    const bool clicked = Behaviour(id, r, &held);
    AddRect(r, held ? style.buttonActive : m_hot == id ? style.buttonHot : style.button);
    AddText({r.min.x + (s.x - Measure(shown)) * 0.5f, r.min.y + (s.y - style.fontSize) * 0.5f}, shown, style.text);
    return clicked;
}

bool Context::Checkbox(std::string_view label, bool* value) {
    if (!m_current || !value) { return false; }
    const std::string_view shown = Shown(label);
    const float box = style.itemHeight - 4;
    const Rect r = Place({box + style.spacing + Measure(shown), style.itemHeight});
    const Id id = MakeId(label);
    const bool clicked = Behaviour(id, r);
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
    const bool clicked = Behaviour(id, r);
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
    const float before = *value;
    if (held) { *value = min + std::clamp((m_in.mouse.x - track.min.x) / style.sliderWidth, 0.0f, 1.0f) * (max - min); }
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
    const bool clicked = Behaviour(id, r);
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
    if (Behaviour(id, r)) { it->second = !it->second; }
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
    AddRect(box, m_hot == id || m_comboOpen == id ? style.frameHot : style.frame);
    const float ty = r.min.y + (style.itemHeight - style.fontSize) * 0.5f;
    if (*current >= 0 && std::size_t(*current) < items.size()) { AddText({box.min.x + 6, ty}, items[std::size_t(*current)], style.text); }
    AddText({box.max.x - style.fontSize, ty}, "v", style.textDim);
    AddText({box.max.x + style.spacing, ty}, shown, style.text);
    bool changed = false;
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

void Context::Tooltip(std::string_view text) {
    if (!m_lastHovered || text.empty()) { return; }
    const Vec2 at = m_in.mouse + Vec2{14, 18};
    const Rect r{at, at + Vec2{Measure(text) + style.padding * 2, style.itemHeight}};
    m_overlay.push_back({Draw::Kind::Rect, r, style.window, style.rounding, {}});
    m_overlay.push_back({Draw::Kind::Outline, r, style.border, style.rounding, {}});
    m_overlay.push_back({Draw::Kind::Text, {{r.min.x + style.padding, r.min.y + (style.itemHeight - style.fontSize) * 0.5f}, r.max}, style.text, style.fontSize, std::string(text)});
}

// ---- rendering through IRenderer2D ------------------------------------------------------------------------------------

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
        }
    }
}

} // namespace macro::imui
