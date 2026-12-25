#pragma once
// Immediate-mode UI (Dear ImGui-like) for tools, debug panels and editors: the code that draws a widget also asks
// whether it was clicked, every frame, with no widget objects to keep in sync.
//
//   imui::Context ui;
//   ui.BeginFrame(imui::InputFrom(input, typed, dt));
//   if (ui.Begin("Lights", {20, 20}, {260, 200})) {
//       ui.Text("Sun");
//       ui.SliderFloat("intensity", &sun, 0.0f, 10.0f);
//       if (ui.Button("Reset")) { sun = 3.0f; }
//       ui.Checkbox("shadows", &shadows);
//       ui.InputText("name", name);
//   }
//   ui.End();
//   ui.EndFrame();
//   imui::Render(ui, renderer2d);   // or walk ui.Draws() into any renderer
//
// Coordinates are window pixels, origin top-left, y down. Windows can be dragged by their title bar, resized from
// the bottom-right corner, collapsed (click the triangle) and are raised when clicked; content scrolls with the wheel.
// Ids come from labels ("Save##2" shows "Save" with id "Save##2") and the PushId stack. WantMouse() / WantKeyboard()
// say when the UI took the input (a game then ignores it).
//
// Docking: drag a window by its title onto one of the four targets that appear at the screen edges to dock it there;
// windows docked to the same edge become tabs. Drag a tab out to float it again; drag the inner edge of a docked area
// to resize it. FreeArea() is what the docked areas leave (a 3D view goes there); SaveLayout / LoadLayout keep it.
//   ui.DockWindow("Inspector", imui::DockSide::Right);   // a starting layout (before or after the window's Begin)
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/TextEdit.hpp"
#include "macro/core/render/RenderIds.hpp"

namespace macro {
class FrameProfiler;
class IInput;
class IRenderer2D;
class IClipboard;
} // namespace macro

namespace macro::imui {

enum class DockSide : std::uint8_t { None, Left, Right, Top, Bottom };

/// One frame of input, in window pixels (top-left origin).
struct Input {
    Vec2 viewport{1280, 720};
    Vec2 mouse{-1, -1};
    bool mouseDown[3] = {false, false, false}; ///< left, right, middle
    Vec2 wheel{};                              ///< +y = away from the user (scroll up)
    std::vector<char32_t> typed;               ///< text typed this frame (TextInputEvent)
    struct KeyPress { Key key; TextEdit::Modifiers mods; };
    std::vector<KeyPress> keys;                ///< editing / navigation keys pressed this frame
    float dt = 1.0f / 60.0f;
};
/// From the engine's input service (mouse, wheel, the keys a text field uses); `typed` from TextInputEvents.
Input InputFrom(const IInput& input, std::span<const char32_t> typed, float dt);

struct Style {
    float fontSize = 14.0f, padding = 8.0f, spacing = 5.0f, spacingX = 12.0f, itemHeight = 22.0f, titleHeight = 24.0f, rounding = 4.0f;
    float sliderWidth = 150.0f, indent = 16.0f, scrollbar = 6.0f;
    Color text{0.92f, 0.93f, 0.95f, 1}, textDim{0.6f, 0.62f, 0.66f, 1};
    Color window{0.11f, 0.12f, 0.14f, 0.94f}, title{0.17f, 0.24f, 0.36f, 1}, titleActive{0.22f, 0.35f, 0.55f, 1};
    Color frame{0.2f, 0.22f, 0.26f, 1}, frameHot{0.27f, 0.3f, 0.36f, 1}, frameActive{0.33f, 0.38f, 0.46f, 1};
    Color button{0.24f, 0.36f, 0.55f, 1}, buttonHot{0.3f, 0.45f, 0.68f, 1}, buttonActive{0.2f, 0.3f, 0.48f, 1};
    Color accent{0.4f, 0.62f, 0.95f, 1}, separator{0.3f, 0.32f, 0.36f, 1}, border{0.3f, 0.33f, 0.38f, 1};
};

/// Accessibility presets: maximum contrast (white on black, yellow accents: WCAG AAA text), and any style scaled for
/// bigger text and hit targets (scale 1.25 - 2 for players who need it).
Style HighContrastStyle();
Style ScaledStyle(Style base, float scale);

/// What to draw, in order (later on top), pixels top-left. Text: `rect.min` is the top-left of the line.
struct Draw {
    enum class Kind : std::uint8_t { Rect, Outline, Text, Line, PushClip, PopClip, Image };
    Kind kind = Kind::Rect;
    Rect rect{};
    Color color{};
    float size = 0;   ///< rounding (Rect / Outline), line thickness (Line), text height (Text)
    std::string text;
    TextureId texture{};          ///< Image: the texture (rect = where, color = tint)
    Rect uv{{0, 0}, {1, 1}};      ///< Image: the part of it (rows top-down)
};

class Context {
public:
    Style style;
    /// Width in pixels of `text` at `height` (Render sets it from the renderer); default: a monospace estimate.
    std::function<float(std::string_view text, float height)> measure;
    IClipboard* clipboard = nullptr; ///< copy / paste in InputText (optional)

    void BeginFrame(const Input& input);
    void EndFrame();
    std::span<const Draw> Draws() const { return m_out; }
    bool WantMouse() const { return m_wantMouse; }
    bool WantKeyboard() const { return m_focus != 0; }

    // ---- windows
    /// Returns false when collapsed or closed (skip its contents, still call End). `open`: shows a close button.
    bool Begin(std::string_view title, Vec2 position = {40, 40}, Vec2 size = {300, 240}, bool* open = nullptr);
    void End();
    /// Docks a window (by its title) to an edge; DockSide::None floats it.
    void DockWindow(std::string_view title, DockSide side);
    /// The display minus the docked areas (window pixels, top-left origin), as of this frame.
    Rect FreeArea() const { return m_free; }
    /// Window positions, sizes and docking as text, and back (unknown titles are kept for when they appear).
    std::string SaveLayout() const;
    void LoadLayout(std::string_view text);

    // ---- layout
    void SameLine(float spacing = -1.0f);
    void Spacing();
    void Separator();
    void Indent();
    void Unindent();
    void PushId(std::string_view id);
    void PushId(int id);
    void PopId();

    // ---- widgets (true = changed / clicked this frame)
    void Text(std::string_view text);
    void TextColored(Color colour, std::string_view text);
    bool Button(std::string_view label, Vec2 size = {});
    /// A picture (a texture or a part of it: uv rows top-down), size in pixels.
    void Image(TextureId texture, Vec2 size, Rect uv = {{0, 0}, {1, 1}}, Color tint = Color::White());
    /// A clickable picture (tile palettes, asset thumbnails); `selected` draws the accent frame around it.
    bool ImageButton(std::string_view id, TextureId texture, Vec2 size, Rect uv = {{0, 0}, {1, 1}}, bool selected = false);
    bool Checkbox(std::string_view label, bool* value);
    bool RadioButton(std::string_view label, int* value, int option);
    bool SliderFloat(std::string_view label, float* value, float min, float max, int decimals = 2);
    bool SliderInt(std::string_view label, int* value, int min, int max);
    bool InputText(std::string_view label, std::string& value, float width = 0);
    void ProgressBar(float fraction, std::string_view overlay = {});
    /// A heading that folds what follows (open state kept per id).
    bool CollapsingHeader(std::string_view label, bool openByDefault = true);
    /// Unbounded number: drag left / right (speed = change per pixel). `width` 0 = the slider width.
    bool DragFloat(std::string_view label, float* value, float speed = 0.01f, int decimals = 3, float width = 0);
    /// Three numbers on one line (x y z), each dragged like DragFloat.
    bool DragFloat3(std::string_view label, float* xyz, float speed = 0.01f, int decimals = 3);
    /// A full-width row that can be selected (lists); returns true when clicked.
    bool Selectable(std::string_view label, bool selected);
    /// A tree row: an arrow (unless `leaf`) toggles it open, clicking the label selects it. Returns whether it is
    /// open (call TreePop after its children); *clicked tells whether the label was clicked this frame.
    bool TreeNode(std::string_view label, bool selected, bool leaf, bool* clicked, bool openByDefault = false);
    void TreePop() { Unindent(); }
    /// Was the last item being dragged / held this frame (edit gestures: one undo step per drag)?
    bool ItemActive() const { return m_lastActive; }
    bool Combo(std::string_view label, int* current, std::span<const std::string_view> items);
    /// The last widget is hovered: a tooltip box at the mouse.
    void Tooltip(std::string_view text);

    // ---- menus: a bar of menus (or a lone menu button), sub-menus that open on hover. Moving the pointer diagonally
    // from an item to its open sub-menu across other items keeps the sub-menu open (the "safe triangle": the triangle
    // from where the pointer left the item to the sub-menu's near edge, plus the trapezoid bridging the gap, for a
    // short grace time). Items pick on release, so press-drag-release works like a desktop menu.
    bool BeginMenuBar();
    void EndMenuBar();
    bool BeginMenu(std::string_view label, bool enabled = true); ///< true while open: add items, then EndMenu
    void EndMenu();
    bool MenuItem(std::string_view label, std::string_view shortcut = {}, bool* checked = nullptr, bool enabled = true);
    void MenuSeparator();
    bool AnyMenuOpen() const { return !m_menuOpen.empty(); }
    bool ItemHovered() const { return m_lastHovered; }

    // Tables: `columns` equal columns across the window (or `width`); widgets go into the cell TableNextColumn moved
    // to, rows grow to their tallest cell.
    //   if (ui.BeginTable("stats", 3)) { ui.TableHeaders(names); for (...) { ui.TableNextColumn(); ui.Text(...); ... } ui.EndTable(); }
    bool BeginTable(std::string_view id, int columns, float width = 0);
    void TableHeaders(std::span<const std::string_view> labels);
    void TableNextColumn();
    void EndTable();
    // Plots: values left to right, scaled between min and max (min == max: the values' own range).
    void PlotLines(std::string_view label, std::span<const float> values, float min = 0, float max = 0, Vec2 size = {});
    void PlotHistogram(std::string_view label, std::span<const float> values, float min = 0, float max = 0, Vec2 size = {});
    // Colours (0..1 floats): a swatch with R G B (A) sliders; the picker adds a saturation / value square and a hue bar.
    bool ColorEdit(std::string_view label, float* rgba, bool alpha = true);
    bool ColorPicker(std::string_view label, float* rgb);
    /// Keyboard navigation: Tab / Shift+Tab move between widgets, Enter or Space presses the focused one, Left / Right
    /// move a focused slider, Escape leaves. The id with the keyboard focus (0: none).
    std::uint64_t NavFocus() const { return m_nav; }

private:
    using Id = std::uint64_t;
    struct Window {
        std::string title;
        Vec2 pos, size;
        float scroll = 0, contentHeight = 0;
        bool collapsed = false;
        int order = 0;                  ///< z: higher on top
        std::uint64_t lastFrame = 0;
        std::vector<Draw> draws;        ///< this frame's
        Id id = 0;
        DockSide dock = DockSide::None;
        Vec2 floatSize{};               ///< its size before docking (restored when it floats again)
        std::uint32_t dockSerial = 0;   ///< tab order within its edge
        bool hiddenTab = false;         ///< docked behind another tab this frame
    };
    static Id WindowId(std::string_view title);
    void Dock(Window& w, DockSide side);
    void DockLayout();                                      ///< the edges' rectangles from the live docked windows
    bool BeginDocked(Window& w, Id id);                     ///< tab bar + splitter; false for a hidden tab
    Id MakeId(std::string_view label) const;
    static std::string_view Shown(std::string_view label);
    Rect Place(Vec2 size);                                  ///< the next item's rectangle in the current window
    bool Behaviour(Id id, Rect r, bool* held = nullptr);    ///< hover / press / click
    void Add(Draw d);
    void AddRect(Rect r, Color c, float rounding = -1);
    void AddText(Vec2 topLeft, std::string_view t, Color c, float height = 0);
    float Measure(std::string_view t, float height = 0) const;
    Window* Current() { return m_current; }
    bool MouseIn(Rect r) const;
    bool Nav(Id id, Rect r);                                ///< joins the Tab order; true when Enter / Space pressed it
    int NavStep(Id id) const;                               ///< -1 / +1: Left / Right pressed on the focused widget

    Input m_in;
    std::uint64_t m_frame = 0;
    std::unordered_map<Id, Window> m_windows;
    Window* m_current = nullptr;
    std::vector<Id> m_idStack;
    Id m_hot = 0, m_active = 0, m_focus = 0, m_hoverWindow = 0;
    Vec2 m_cursor{}, m_lineStart{}, m_lastItem{};           ///< layout: next item position, current line's start, last item's right edge
    float m_lineHeight = 0, m_indent = 0;
    bool m_sameLine = false, m_lastHovered = false, m_lastActive = false, m_wantMouse = false, m_mouseWasDown = false;
    bool m_pressed = false, m_released = false;
    Vec2 m_dragOffset{};
    int m_topOrder = 0;
    std::unordered_map<Id, bool> m_open;                    ///< CollapsingHeader / Combo / TreeNode state
    std::unordered_map<Id, float> m_dragStart;              ///< DragFloat: the pointer x last frame
    std::unordered_map<Id, TextEdit> m_edits;
    Id m_comboOpen = 0;
    std::vector<Draw> m_overlay;                            ///< tooltips / combo lists: above every window
    float m_dockSize[5] = {0, 260, 300, 90, 200};           ///< per DockSide: width (left / right) or height (top / bottom)
    Rect m_dockRect[5]{};
    Id m_dockActive[5] = {};                                ///< the shown tab per edge
    Id m_dockDrag = 0;                                      ///< the floating window being dragged (targets shown)
    std::uint32_t m_dockSerial = 0;
    Rect m_free{};
    std::vector<Draw> m_out;
    Id m_nav = 0;                                           ///< keyboard focus
    std::vector<Id> m_navOrder, m_navLast;                  ///< this frame's / last frame's focusable widgets in order
    int m_navMove = 0;                                      ///< Tab this frame: +1, Shift+Tab: -1
    bool m_navPress = false;                                ///< Enter / Space this frame
    struct Table { int columns = 0, column = -1; float x0 = 0, width = 0, rowTop = 0, rowBottom = 0, savedIndent = 0; Vec2 savedCursor{}; } m_table;
    // menus
    struct MenuLevel { Id id = 0; Rect rect{}; Vec2 cursor{}; float width = 0, content = 0; std::size_t background = 0; };
    Rect MenuRow(float height);
    void MenuRowHovered(Id row, bool submenu);
    std::vector<Id> m_menuOpen;                             ///< the open path: top menu, then each open sub-menu
    std::vector<MenuLevel> m_menuLevels;                    ///< popups being built this frame
    std::unordered_map<Id, Rect> m_menuRects, m_menuRectsLast, m_menuRows, m_menuRowsLast; ///< popups / the rows that opened them
    std::vector<Rect> m_menuHeaders;                        ///< this frame's bar entries (clicks there do not close)
    Id m_menuHover = 0;                                     ///< the deepest open popup under the pointer (last frame's rectangles)
    Vec2 m_menuAnchor{};                                    ///< the pointer's last position on the open sub-menu's row
    float m_menuZoneTime = 0;                               ///< time spent in the safe zone over other rows
    Vec2 m_menuBarCursor{};
    bool m_inMenuBar = false;
};

/// The safe zone for travelling from `parentRow` to its open sub-menu: inside the sub-menu, the triangle from `anchor`
/// (where the pointer left the row) to the sub-menu's near edge, or the trapezoid between the row and that edge.
bool InMenuSafeZone(Vec2 pointer, Vec2 anchor, Rect parentRow, Rect submenu);

/// A profiler panel inside the current window: fps and percentiles, frame times as a line plot (CPU work as bars),
/// and a table of what the frames spent their time on (CPU scopes, GPU steps, waits; over-budget rows marked).
void ProfilerPanel(Context& ui, const FrameProfiler& profiler, std::size_t frames = 240);

/// Draws the frame's UI through the engine's 2D renderer (canvas space, on top of the game), and sets
/// `ui.measure` from the renderer's debug font so layout matches what is drawn.
void Render(Context& ui, IRenderer2D& renderer, std::int16_t baseLayer = 31000);

} // namespace macro::imui
