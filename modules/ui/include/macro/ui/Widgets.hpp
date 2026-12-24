#pragma once
// Widgets: build and drive an HTML/CSS Document from C++ - no HTML file needed, and the result is styled by the same
// CSS as any page (themes, :hover, transitions, gamepad focus all work).
//
//   ui::Widgets w(doc);
//   auto panel = w.Root().Add("div").Class("panel");
//   panel.Label([&] { return "Score: " + std::to_string(score); });     // text bound to a getter
//   panel.Button("Start", [&] { StartGame(); });
//   panel.Checkbox("Subtitles", &subtitles);
//   panel.Slider("Volume", &volume, 0.0f, 1.0f, 0.05f);
//   panel.TextField(&playerName, "Your name");
//   panel.Select({"Easy", "Normal", "Hard"}, &difficulty);
//   panel.List(&inventory.size, [&](ui::Element row, std::size_t i) { row.Label(inventory[i].name); });
//   // each frame, after the document has had its input:
//   w.Handle(action);   // the action string from UiActionEvent (or Document::PointerUp / ActivateFocused)
//   w.Sync();           // pulls bound values into the page and edited fields back into your variables
//
// Generated markup uses classes starting "mw-" (mw-button, mw-check, mw-check.checked, mw-slider, mw-slider-fill,
// mw-select, mw-field, mw-label, mw-row, mw-column); Widgets::kDefaultCss gives them a plain look to start from.
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "macro/ui/Ui.hpp"

namespace macro::ui {

class Widgets;

/// A handle to one node of the document (cheap to copy). Setters return *this for chaining.
class Element {
public:
    Element() = default;
    Element(Widgets* w, NodeId id) : m_w(w), m_id(id) {}
    NodeId Id() const noexcept { return m_id; }
    bool Valid() const noexcept { return m_w != nullptr && m_id != kNoNode; }
    Node& Get() const;

    Element Add(std::string tag, std::string text = {}) const;
    Element& SetId(std::string id);
    Element& Class(std::string name);
    Element& SetClass(std::string_view name, bool on);
    Element& Style(std::string css);          ///< inline declarations ("width: 40px; color: red")
    Element& Attr(std::string name, std::string value = {});
    Element& Text(std::string text);
    Element& OnClick(std::function<void()> fn);
    Element& BindText(std::function<std::string()> getter);
    Element& BindClass(std::string name, std::function<bool()> when);
    Element& BindVisible(std::function<bool()> when);

    // ready-made widgets (children of this element)
    Element Label(std::string text) const;
    Element Label(std::function<std::string()> getter) const;
    Element Button(std::string label, std::function<void()> onClick) const;
    Element Row() const;
    Element Column() const;
    Element TextField(std::string* value, std::string placeholder = {}, bool multiline = false) const;
    Element Checkbox(std::string label, bool* value) const;
    /// Keyboard / gamepad: left / right step it; pointer: press and drag along it.
    Element Slider(std::string label, float* value, float min, float max, float step) const;
    /// Activating cycles through the options (left / right too).
    Element Select(std::vector<std::string> options, int* index) const;
    /// Rebuilds its rows whenever *count changes: `row(element, index)` fills each one.
    Element List(const std::size_t* count, std::function<void(Element row, std::size_t index)> row) const;

private:
    Widgets* m_w = nullptr;
    NodeId m_id = kNoNode;
};

class Widgets {
public:
    explicit Widgets(Document& doc);
    Document& Doc() noexcept { return m_doc; }
    Element Root() { return {this, m_doc.Root()}; }
    Element Wrap(NodeId id) { return {this, id}; }

    /// Runs the callback for an action produced by the document; false if it is not one of ours.
    bool Handle(std::string_view action);
    /// Steps the focused slider / select (left / right input). True if one was focused.
    bool Step(int direction);
    /// Bound values -> page, edited fields -> variables, slider drags. Call once a frame after input.
    void Sync();

    static constexpr const char* kDefaultCss = R"css(
.mw-row { display: flex; flex-direction: row; gap: 8px; align-items: center; }
.mw-column { display: flex; flex-direction: column; gap: 8px; }
.mw-button, .mw-check, .mw-select { padding: 6px 12px; border-radius: 6px; background: #2b3340; color: #eef; border: 1px solid #4a5568; }
.mw-button:hover, .mw-check:hover, .mw-select:hover, .mw-slider:hover { border-color: #8ab4f8; }
.mw-button:focus, .mw-check:focus, .mw-select:focus, .mw-slider:focus { border-color: #fbbc04; }
.mw-check.checked { background: #3c6e47; }
.mw-slider { position: relative; width: 200px; height: 18px; border-radius: 9px; background: #2b3340; border: 1px solid #4a5568; }
.mw-slider-fill { position: absolute; left: 0; top: 0; bottom: 0; border-radius: 9px; background: #8ab4f8; }
.mw-field { padding: 4px 8px; background: #11151c; color: #eef; border: 1px solid #4a5568; border-radius: 4px; min-width: 160px; }
.mw-label { color: #cdd; }
)css";

private:
    friend class Element;
    struct Binding {
        enum Kind : std::uint8_t { Text, Class, Visible, Field, Check, Slider, Select, List } kind;
        NodeId node = kNoNode;
        std::string name;                          ///< Class: the class
        std::function<std::string()> text;
        std::function<bool()> flag;
        std::string* str = nullptr;
        std::string lastStr;
        bool* boolean = nullptr;
        float* number = nullptr;
        float min = 0, max = 1, step = 0.1f;
        NodeId fill = kNoNode;
        int* index = nullptr;
        std::vector<std::string> options;
        const std::size_t* count = nullptr;
        std::size_t built = ~std::size_t(0);
        std::function<void(Element, std::size_t)> row;
    };
    std::string Action(std::function<void()> fn);
    Binding& Bind(Binding b) { m_bindings.push_back(std::make_unique<Binding>(std::move(b))); return *m_bindings.back(); }
    void Refresh(Binding& b);

    Document& m_doc;
    std::vector<std::function<void()>> m_actions;
    std::vector<std::unique_ptr<Binding>> m_bindings;
};

} // namespace macro::ui
