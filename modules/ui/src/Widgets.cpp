#include "macro/ui/Widgets.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_set>

namespace macro::ui {

namespace {
constexpr std::string_view kActionPrefix = "mw:";
std::string Format(float v, float step) {
    char buf[32];
    const int decimals = step >= 1.0f ? 0 : step >= 0.1f ? 1 : step >= 0.01f ? 2 : 3;
    std::snprintf(buf, sizeof buf, "%.*f", decimals, double(v));
    return buf;
}
} // namespace

// ---- Element ----------------------------------------------------------------------------------------------------

Node& Element::Get() const { return m_w->m_doc[m_id]; }

Element Element::Add(std::string tag, std::string text) const { return {m_w, m_w->m_doc.Add(m_id, std::move(tag), std::move(text))}; }

Element& Element::SetId(std::string id) { Get().id = std::move(id); m_w->m_doc.InvalidateStyles(); return *this; }

Element& Element::Class(std::string name) { return SetClass(name, true); }

Element& Element::SetClass(std::string_view name, bool on) {
    std::vector<std::string>& c = Get().classes;
    const auto it = std::find(c.begin(), c.end(), name);
    if (on && it == c.end()) { c.emplace_back(name); m_w->m_doc.InvalidateStyles(); }
    else if (!on && it != c.end()) { c.erase(it); m_w->m_doc.InvalidateStyles(); }
    return *this;
}

Element& Element::Style(std::string css) { Get().inlineStyle = std::move(css); m_w->m_doc.InvalidateStyles(); return *this; }

Element& Element::Attr(std::string name, std::string value) {
    auto& attrs = Get().attributes;
    for (auto& [k, v] : attrs) {
        if (k == name) { v = std::move(value); m_w->m_doc.InvalidateStyles(); return *this; }
    }
    attrs.emplace_back(std::move(name), std::move(value));
    m_w->m_doc.InvalidateStyles();
    return *this;
}

Element& Element::Text(std::string text) {
    Node& n = Get();
    if (n.text != text) { n.text = std::move(text); m_w->m_doc.InvalidateLayout(); }
    return *this;
}

Element& Element::OnClick(std::function<void()> fn) {
    Node& n = Get();
    n.action = m_w->Action(std::move(fn));
    n.focusable = true;
    return *this;
}

Element& Element::BindText(std::function<std::string()> getter) {
    Widgets::Binding b{Widgets::Binding::Text};
    b.node = m_id, b.text = std::move(getter);
    m_w->Refresh(m_w->Bind(std::move(b)));
    return *this;
}

Element& Element::BindClass(std::string name, std::function<bool()> when) {
    Widgets::Binding b{Widgets::Binding::Class};
    b.node = m_id, b.name = std::move(name), b.flag = std::move(when);
    m_w->Refresh(m_w->Bind(std::move(b)));
    return *this;
}

Element& Element::BindVisible(std::function<bool()> when) {
    Widgets::Binding b{Widgets::Binding::Visible};
    b.node = m_id, b.flag = std::move(when);
    m_w->Refresh(m_w->Bind(std::move(b)));
    return *this;
}

Element Element::Label(std::string text) const { Element e = Add("span", std::move(text)); e.Class("mw-label"); return e; }

Element Element::Label(std::function<std::string()> getter) const {
    Element e = Add("span");
    e.Class("mw-label").BindText(std::move(getter));
    return e;
}

Element Element::Button(std::string label, std::function<void()> onClick) const {
    Element e = Add("button", std::move(label));
    e.Class("mw-button").OnClick(std::move(onClick));
    return e;
}

Element Element::Row() const { Element e = Add("div"); e.Class("mw-row"); return e; }
Element Element::Column() const { Element e = Add("div"); e.Class("mw-column"); return e; }

Element Element::TextField(std::string* value, std::string placeholder, bool multiline) const {
    Element e = Add(multiline ? "textarea" : "input");
    e.Class("mw-field");
    Node& n = e.Get();
    n.placeholder = std::move(placeholder);
    if (n.edit && value) { n.edit->SetText(*value); }
    Widgets::Binding b{Widgets::Binding::Field};
    b.node = e.m_id, b.str = value, b.lastStr = value ? *value : std::string{};
    m_w->Bind(std::move(b));
    return e;
}

Element Element::Checkbox(std::string label, bool* value) const {
    Element e = Add("button");
    e.Class("mw-check").Attr("role", "checkbox");
    Widgets* w = m_w;
    Widgets::Binding& b = w->Bind(Widgets::Binding{Widgets::Binding::Check});
    b.node = e.m_id, b.boolean = value, b.name = std::move(label);
    Widgets::Binding* bp = &b;
    e.Get().action = w->Action([w, bp] {
        if (bp->boolean) { *bp->boolean = !*bp->boolean; }
        w->Refresh(*bp);
    });
    e.Get().focusable = true;
    w->Refresh(b);
    return e;
}

Element Element::Slider(std::string label, float* value, float min, float max, float step) const {
    Element row = Row();
    if (!label.empty()) { row.Label(std::move(label)); }
    Element track = row.Add("div");
    track.Class("mw-slider").Attr("role", "slider");
    track.Get().focusable = true;
    Element fill = track.Add("div");
    fill.Class("mw-slider-fill");
    Element shown = row.Add("span");
    shown.Class("mw-label");
    Widgets::Binding b{Widgets::Binding::Slider};
    b.node = track.m_id, b.number = value, b.min = min, b.max = std::max(max, min), b.step = step > 0 ? step : (max - min) / 100.0f;
    b.fill = fill.m_id;
    Widgets::Binding& ref = m_w->Bind(std::move(b));
    // the value text: a text binding on the span
    Widgets::Binding t{Widgets::Binding::Text};
    t.node = shown.m_id;
    Widgets::Binding* rp = &ref;
    t.text = [rp] { return rp->number ? Format(*rp->number, rp->step) : std::string{}; };
    m_w->Refresh(m_w->Bind(std::move(t)));
    m_w->Refresh(ref);
    return track;
}

Element Element::Select(std::vector<std::string> options, int* index) const {
    Element e = Add("button");
    e.Class("mw-select").Attr("role", "listbox");
    Widgets* w = m_w;
    Widgets::Binding& b = w->Bind(Widgets::Binding{Widgets::Binding::Select});
    b.node = e.m_id, b.index = index, b.options = std::move(options);
    Widgets::Binding* bp = &b;
    e.Get().action = w->Action([w, bp] {
        if (bp->index && !bp->options.empty()) { *bp->index = (*bp->index + 1) % int(bp->options.size()); }
        w->Refresh(*bp);
    });
    e.Get().focusable = true;
    w->Refresh(b);
    return e;
}

Element Element::List(const std::size_t* count, std::function<void(Element row, std::size_t index)> row) const {
    Element e = Add("div");
    e.Class("mw-list");
    Widgets::Binding b{Widgets::Binding::List};
    b.node = e.m_id, b.count = count, b.row = std::move(row);
    m_w->Refresh(m_w->Bind(std::move(b)));
    return e;
}

// ---- Widgets ----------------------------------------------------------------------------------------------------

Widgets::Widgets(Document& doc) : m_doc(doc) { m_doc.AddStyleSheet(".mw-hidden { display: none; }"); }

std::string Widgets::Action(std::function<void()> fn) {
    m_actions.push_back(std::move(fn));
    return std::string(kActionPrefix) + std::to_string(m_actions.size() - 1);
}

bool Widgets::Handle(std::string_view action) {
    if (action.substr(0, kActionPrefix.size()) != kActionPrefix) { return false; }
    const std::size_t i = std::size_t(std::strtoull(std::string(action.substr(kActionPrefix.size())).c_str(), nullptr, 10));
    if (i >= m_actions.size() || !m_actions[i]) { return false; }
    const std::function<void()> fn = m_actions[i]; // (a callback may rebuild lists, replacing m_actions entries)
    fn();
    return true;
}

bool Widgets::Step(int direction) {
    const NodeId f = m_doc.Focused();
    for (auto& bp : m_bindings) {
        Binding& b = *bp;
        if (b.node != f) { continue; }
        if (b.kind == Binding::Slider && b.number) {
            *b.number = std::clamp(*b.number + float(direction) * b.step, b.min, b.max);
            Refresh(b);
            return true;
        }
        if (b.kind == Binding::Select && b.index && !b.options.empty()) {
            const int n = int(b.options.size());
            *b.index = ((*b.index + direction) % n + n) % n;
            Refresh(b);
            return true;
        }
    }
    return false;
}

void Widgets::Refresh(Binding& b) {
    if (b.node >= m_doc.Size()) { return; }
    Element e{this, b.node};
    switch (b.kind) {
    case Binding::Text: e.Text(b.text ? b.text() : std::string{}); break;
    case Binding::Class: e.SetClass(b.name, b.flag && b.flag()); break;
    case Binding::Visible: e.SetClass("mw-hidden", !(b.flag && b.flag())); break;
    case Binding::Field: {
        Node& n = e.Get();
        if (!n.edit || !b.str) { break; }
        if (n.edit->Text() != b.lastStr) { *b.str = n.edit->Text(); }   // the player typed
        else if (*b.str != b.lastStr) { n.edit->SetText(*b.str); }      // the game changed it
        b.lastStr = *b.str;
        break;
    }
    case Binding::Check: {
        const bool on = b.boolean && *b.boolean;
        e.Text((on ? "[x] " : "[ ] ") + b.name);
        e.SetClass("checked", on);
        e.Attr("aria-checked", on ? "true" : "false");
        break;
    }
    case Binding::Slider: {
        if (!b.number) { break; }
        const float t = b.max > b.min ? (std::clamp(*b.number, b.min, b.max) - b.min) / (b.max - b.min) : 0.0f;
        char css[48];
        std::snprintf(css, sizeof css, "width: %.2f%%", double(t * 100.0f));
        Element fill{this, b.fill};
        if (fill.Get().inlineStyle != css) { fill.Style(css); }
        break;
    }
    case Binding::Select:
        if (b.index && !b.options.empty()) {
            *b.index = std::clamp(*b.index, 0, int(b.options.size()) - 1);
            e.Text(b.options[std::size_t(*b.index)]);
        }
        break;
    case Binding::List: {
        const std::size_t n = b.count ? *b.count : 0;
        if (n == b.built) { break; }
        // forget bindings and callbacks inside the old rows, then rebuild
        std::unordered_set<NodeId> gone;
        std::vector<NodeId> stack(e.Get().children.begin(), e.Get().children.end());
        while (!stack.empty()) {
            const NodeId id = stack.back();
            stack.pop_back();
            gone.insert(id);
            const Node& node = m_doc[id];
            if (node.action.rfind(kActionPrefix, 0) == 0) {
                const std::size_t a = std::size_t(std::strtoull(node.action.c_str() + kActionPrefix.size(), nullptr, 10));
                if (a < m_actions.size()) { m_actions[a] = nullptr; }
            }
            for (NodeId k : node.children) { stack.push_back(k); }
        }
        Binding* self = &b;
        m_bindings.erase(std::remove_if(m_bindings.begin(), m_bindings.end(), [&](const std::unique_ptr<Binding>& x) {
                             return x.get() != self && (gone.count(x->node) != 0 || gone.count(x->fill) != 0);
                         }), m_bindings.end());
        m_doc.ClearChildren(b.node);
        b.built = n;
        const std::function<void(Element, std::size_t)> row = b.row; // (adding bindings may move the vector)
        const NodeId list = b.node;
        for (std::size_t i = 0; i < n; ++i) {
            Element r{this, m_doc.Add(list, "div")};
            r.Class("mw-list-row");
            if (row) { row(r, i); }
        }
        break;
    }
    }
}

void Widgets::Sync() {
    // slider drags: a pressed slider follows the pointer
    const NodeId focused = m_doc.Focused();
    for (std::size_t i = 0; i < m_bindings.size(); ++i) {
        Binding& b = *m_bindings[i];
        if (b.kind == Binding::Slider && b.number && b.node == focused && b.node < m_doc.Size() && m_doc[b.node].pressed) {
            const Rect box = m_doc[b.node].box;
            const float w = box.max.x - box.min.x;
            if (w > 0) {
                float t = std::clamp((m_doc.PointerPosition().x - box.min.x) / w, 0.0f, 1.0f);
                float v = b.min + t * (b.max - b.min);
                if (b.step > 0) { v = b.min + std::round((v - b.min) / b.step) * b.step; }
                *b.number = std::clamp(v, b.min, b.max);
            }
        }
        Refresh(b); // (may rebuild a list, which can erase bindings after this one: re-read the size each time)
    }
}

} // namespace macro::ui
