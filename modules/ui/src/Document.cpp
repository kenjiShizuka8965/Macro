// The retained UI document: node tree, CSS cascade and layout. One translation unit in six files, read in this order:
//   DocumentCss.inc      CSS values (lengths, colours, shorthands, calc())
//   Document.cpp         the node tree (here), fields and input (below)
//   DocumentCascade.inc  the cascade, rule index, transitions and animations
//   DocumentLayout.inc   layout and normal flow (block formatting, margin collapsing)
//   DocumentTables.inc   CSS 2 automatic table layout
//   DocumentBoxes.inc    heights, inline formatting, positioned boxes, flex / grid, Layout()
#include <unordered_map>
#include <functional>
#include <cstring>
#include <optional>
#include <string>
#include <set>
#include <span>
#include <vector>
#include "macro/core/SpinLock.hpp"
#include "macro/core/Strings.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include "macro/ui/Ui.hpp"
#include "macro/core/text/LineBreak.hpp"
#include "macro/ui/CssSyntax.hpp"

namespace macro::ui {

#include "DocumentCss.inc"
// ------------------------------------------------------------------------------------------------- tree

Document::Document() {
    Node root;
    root.tag = "root";
    m_nodes.push_back(std::move(root));
}

void Document::ClearChildren(NodeId id) {
    if (id >= m_nodes.size()) { return; }
    std::vector<NodeId> stack = std::move(m_nodes[id].children);
    m_nodes[id].children.clear();
    while (!stack.empty()) {
        const NodeId c = stack.back();
        stack.pop_back();
        Node& n = m_nodes[c];
        for (NodeId k : n.children) { stack.push_back(k); }
        if (m_focused == c) { m_focused = kNoNode; }
        if (m_pressed == c) { m_pressed = kNoNode; }
        if (m_clicked == c) { m_clicked = kNoNode; }
        n = Node{};
        n.tag = "#removed";
        n.style.display = Display::None;
        m_freeNodes.push_back(c);
    }
    m_styleInputsValid = false, m_layoutValid = false;
}

NodeId Document::Add(NodeId parent, std::string tag, std::string text) {
    Node n;
    n.tag = std::move(tag);
    n.text = std::move(text);
    n.parent = parent;
    n.focusable = n.tag == "button" || n.tag == "input" || n.tag == "textarea";
    if (n.tag == "input" || n.tag == "textarea") {
        n.edit = std::make_shared<TextEdit>();
        n.edit->multiline = n.tag == "textarea";
        if (n.edit->multiline) { n.rows = 3; }
    }
    NodeId id;
    if (!m_freeNodes.empty()) { id = m_freeNodes.back(); m_freeNodes.pop_back(); m_nodes[id] = std::move(n); }
    else { id = static_cast<NodeId>(m_nodes.size()); m_nodes.push_back(std::move(n)); }
    m_nodes[parent].children.push_back(id);
    m_styleInputsValid = false, m_layoutValid = false;
    return id;
}

NodeId Document::FindById(std::string_view id) const {
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        if (m_nodes[i].id == id) { return static_cast<NodeId>(i); }
    }
    return kNoNode;
}

#include "DocumentCascade.inc"
#include "DocumentLayout.inc"
#include "DocumentTables.inc"
#include "DocumentBoxes.inc"
// ------------------------------------------------------------------------------------------------- fields

NodeId Document::AddField(NodeId parent, std::string value, bool multiline) {
    const NodeId id = Add(parent, multiline ? "textarea" : "input");
    m_nodes[id].edit->SetText(std::move(value));
    return id;
}

TextEdit* Document::FocusedEdit() noexcept { return m_focused != kNoNode ? m_nodes[m_focused].edit.get() : nullptr; }

std::string Document::Value(std::string_view id) const {
    const NodeId n = FindById(id);
    return n != kNoNode && m_nodes[n].edit ? m_nodes[n].edit->Text() : std::string{};
}

void Document::SetValue(std::string_view id, std::string value) {
    const NodeId n = FindById(id);
    if (n != kNoNode && m_nodes[n].edit) { m_nodes[n].edit->SetText(std::move(value)); }
}

/// Text shown by a field: its value, or one '*' per code point for passwords. `offsets[i]` maps the i-th code point
/// boundary of the shown text to a byte offset in the value.
static std::string FieldDisplay(const TextEdit& e, std::vector<std::pair<std::size_t, std::size_t>>* map) {
    const std::string& t = e.Text();
    std::string shown;
    for (std::size_t i = 0; i <= t.size();) {
        if (map) { map->push_back({i, shown.size()}); }
        if (i == t.size()) { break; }
        const std::size_t next = e.NextChar(i);
        if (e.password) { shown += '*'; }
        else { shown.append(t, i, next - i); }
        i = next;
    }
    return shown;
}

std::size_t Document::FieldIndexAt(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (!n.edit) { return 0; }
    const Style& st = n.style;
    std::vector<std::pair<std::size_t, std::size_t>> map;
    const std::string shown = FieldDisplay(*n.edit, &map);
    const float left = n.box.min.x + st.border.left + st.padding.left - n.scrollX;
    const float top = n.box.min.y + st.border.top + st.padding.top - (n.edit->multiline ? n.scrollY : 0.0f);
    const float lineHeight = LineHeight(st);
    // Line under the pointer, then the boundary nearest to the pointer within it.
    const int line = std::max(0, int((p.y - top) / lineHeight));
    std::size_t lineStart = 0;
    for (int l = 0; l < line; ++l) {
        const std::size_t nl = shown.find('\n', lineStart);
        if (nl == std::string::npos) { break; }
        lineStart = nl + 1;
    }
    std::size_t best = 0;
    float bestDistance = 1e30f;
    for (const auto& [valueByte, shownByte] : map) {
        if (shownByte < lineStart) { continue; }
        if (shownByte > lineStart && shown[shownByte - 1] == '\n') { break; }
        const float x = left + m_measure.Width(std::string_view(shown).substr(lineStart, shownByte - lineStart), st.fontSize);
        const float d = std::fabs(x - p.x);
        if (d < bestDistance) { bestDistance = d, best = valueByte; }
    }
    return best;
}

NodeId Document::ResizeGripAt(Vec2 p) const {
    for (NodeId id = HitTest(p); id != kNoNode; id = m_nodes[id].parent) {
        const Node& n = m_nodes[id];
        if (n.style.resize == 0 || (n.style.overflow == Overflow::Visible && !n.edit)) { continue; }
        if (p.x >= n.box.max.x - 14 && p.y >= n.box.max.y - 14 && p.x < n.box.max.x && p.y < n.box.max.y) { return id; }
    }
    return kNoNode;
}

void Document::PointerDrag(Vec2 p) {
    m_pointerPos = p;
    if (m_mediaPressed != kNoNode && m_mediaPressed < m_nodes.size()) { MediaPointer(m_mediaPressed, p, true, false, false, 0); }
    if (m_resizing != kNoNode) { // resize: the border box follows the pointer (min 16 px); width / height overridden
        Node& n = m_nodes[m_resizing];
        const Style& st = n.style;
        const float extraX = st.contentBox ? st.padding.Horizontal() + st.border.Horizontal() : 0.0f;
        const float extraY = st.contentBox ? st.padding.Vertical() + st.border.Vertical() : 0.0f;
        const Vec2 size{std::max(16.0f, m_resizeSize.x + p.x - m_resizeFrom.x), std::max(16.0f, m_resizeSize.y + p.y - m_resizeFrom.y)};
        if (st.resize != 3) { n.userSize.x = size.x - extraX; }
        if (st.resize != 2) { n.userSize.y = size.y - extraY; }
        return;
    }
    if (m_pressed == kNoNode || !m_nodes[m_pressed].edit || !m_nodes[m_pressed].style.userSelect) { return; }
    m_nodes[m_pressed].edit->SetCaret(FieldIndexAt(m_pressed, p), true);
    CaretMoved();
}

void Document::PointerDoubleClick(Vec2 p) {
    NodeId id = HitTest(p);
    while (id != kNoNode && !m_nodes[id].edit) { id = m_nodes[id].parent; }
    if (id == kNoNode || !m_nodes[id].style.userSelect) { return; }
    m_nodes[id].edit->SelectWordAt(FieldIndexAt(id, p));
    CaretMoved();
}

// ------------------------------------------------------------------------------------------------- input

NodeId Document::HitNode(NodeId id, Vec2 p) const {
    const Node& n = m_nodes[id];
    if (n.style.display == Display::None) { return kNoNode; }
    const Style& ts = n.style;
    if (ts.translate.x != 0 || ts.translate.y != 0 || ts.scale.x != 1 || ts.scale.y != 1) { // into the untransformed layout
        const CssEnv env{ts.fontSize, m_rootFontSize, m_viewport};
    const Vec2 o{n.box.min.x + ts.originX.Resolve(n.box.max.x - n.box.min.x, 0, env), n.box.min.y + ts.originY.Resolve(n.box.max.y - n.box.min.y, 0, env)};
        if (ts.scale.x == 0 || ts.scale.y == 0) { return kNoNode; }
        p = {o.x + (p.x - o.x - ts.translate.x) / ts.scale.x, o.y + (p.y - o.y - ts.translate.y) / ts.scale.y};
    }
    if (n.vertical) { // into the sideways box the children were laid out in (drawn turned 90 degrees clockwise)
        const Vec2 ctr{(n.box.min.x + n.box.max.x) * 0.5f, (n.box.min.y + n.box.max.y) * 0.5f};
        const bool in = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
        if (!in) { return kNoNode; }
        p = {ctr.x + (p.y - ctr.y), ctr.y - (p.x - ctr.x)};
        std::vector<NodeId> order(n.children.rbegin(), n.children.rend());
        for (NodeId c : order) {
            if (m_nodes[c].tag == "#text") { continue; }
            if (const NodeId hit = HitNode(c, p); hit != kNoNode) { return hit; }
        }
        return n.style.visible && n.style.pointerEvents ? id : kNoNode;
    }
    if (ts.clipShape != 0 && !InsideClipShape(id, p)) { return kNoNode; } // (clip-path: children outside the shape too)
    if (ts.hasClip && !(p.x >= n.box.min.x + ts.clipInset.left && p.x < n.box.max.x - ts.clipInset.right &&
                        p.y >= n.box.min.y + ts.clipInset.top && p.y < n.box.max.y - ts.clipInset.bottom)) { return kNoNode; }
    const bool inside = p.x >= n.box.min.x && p.x < n.box.max.x && p.y >= n.box.min.y && p.y < n.box.max.y;
    if (!inside && n.style.overflow != Overflow::Visible) { return kNoNode; } // clipped children are not there either
    // Children on top first: higher z-index, then later siblings.
    std::vector<NodeId> order(n.children.rbegin(), n.children.rend());
    std::stable_sort(order.begin(), order.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.zIndex > m_nodes[b].style.zIndex; });
    for (NodeId c : order) {
        if (m_nodes[c].tag == "#text") { continue; } // (text belongs to its element: hits go there)
        if (const NodeId hit = HitNode(c, p); hit != kNoNode) { return hit; }
    }
    return inside && n.style.visible && n.style.pointerEvents ? id : kNoNode; // (hidden / pointer-events: none: see through)
}

NodeId Document::HitTest(Vec2 p) const { return HitNode(0, p); }

std::string Document::DumpLayout() const {
    std::string out;
    auto num = [](float v) { char b[32]; std::snprintf(b, sizeof b, "%.1f", double(v)); std::string t = b; if (t.ends_with(".0")) { t.resize(t.size() - 2); } return t == "-0" ? std::string("0") : t; };
    auto rect = [&](Rect r) { return num(r.min.x) + "," + num(r.min.y) + " " + num(r.max.x - r.min.x) + "x" + num(r.max.y - r.min.y); };
    std::function<void(NodeId, int)> walk = [&](NodeId id, int depth) {
        const Node& n = m_nodes[id];
        if (n.style.display == Display::None || BlankText(n)) { return; }
        out.append(std::size_t(depth) * 2, ' ');
        if (n.tag == "#text") {
            out += "#text";
            for (const Node::Fragment& f : n.fragments) { out += " [" + rect(f.rect) + " \"" + f.text + "\"]"; }
        } else {
            out += n.tag + (n.id.empty() ? "" : "#" + n.id) + " " + rect(n.box);
            if (n.vertical) { out += " vertical"; }
        }
        out += '\n';
        for (NodeId c : n.children) { walk(c, depth + 1); }
    };
    if (!m_nodes.empty()) { walk(0, 0); }
    return out;
}

std::string_view Document::CursorAt(Vec2 p) const {
    const NodeId id = HitTest(p);
    if (id == kNoNode) { return {}; }
    const Node& n = m_nodes[id];
    if (!n.style.cursor.empty() && n.style.cursor != "auto") { return n.style.cursor; }
    return n.edit ? std::string_view("text") : std::string_view();
}

bool Document::Scroll(Vec2 p, float dy) {
    for (NodeId id = HitTest(p); id != kNoNode; id = m_nodes[id].parent) {
        Node& n = m_nodes[id];
        if (n.style.overflow == Overflow::Scroll && n.scrollMax > 0) {
            const float before = n.scrollY;
            n.scrollY = std::clamp(n.scrollY + dy, 0.0f, n.scrollMax);
            if (n.scrollY != before) { return true; }
        }
    }
    return false;
}

void Document::ScrollIntoView(NodeId id) {
    if (id == kNoNode) { return; }
    Rect target = m_nodes[id].box;
    for (NodeId p = m_nodes[id].parent; p != kNoNode; p = m_nodes[p].parent) {
        Node& s = m_nodes[p];
        if (s.style.overflow != Overflow::Scroll) { continue; }
        const float top = s.box.min.y + s.style.border.top + s.style.padding.top + s.style.scrollPaddingTop, bottom = s.box.max.y - s.style.border.bottom - s.style.padding.bottom;
        float delta = 0;
        if (target.min.y - m_nodes[id].style.scrollMarginTop < top) { delta = target.min.y - m_nodes[id].style.scrollMarginTop - top; } // (scroll-margin / scroll-padding: room above)
        else if (target.max.y > bottom) { delta = std::min(target.max.y - bottom, target.min.y - top); }
        if (delta != 0) {
            s.scrollY = std::clamp(s.scrollY + delta, 0.0f, s.scrollMax);
            target.min.y -= delta, target.max.y -= delta;
        }
    }
}

std::string Document::PointerMove(Vec2 p) {
    m_pointerPos = p;
    const NodeId hit = HitTest(p);
    for (Node& n : m_nodes) { n.hovered = false; }
    for (NodeId id = hit; id != kNoNode; id = m_nodes[id].parent) { m_nodes[id].hovered = true; }
    return {};
}

std::string Document::PointerDown(Vec2 p) {
    PointerMove(p);
    if (const NodeId grip = ResizeGripAt(p); grip != kNoNode) {
        m_resizing = grip, m_resizeFrom = p;
        m_resizeSize = {m_nodes[grip].box.max.x - m_nodes[grip].box.min.x, m_nodes[grip].box.max.y - m_nodes[grip].box.min.y};
        return {};
    }
    NodeId id = HitTest(p);
    if (id != kNoNode) { MediaPointer(id, p, true, true, false, 0); m_mediaPressed = id; }
    while (id != kNoNode && !m_nodes[id].focusable) { id = m_nodes[id].parent; }
    if (m_pressed != kNoNode) { m_nodes[m_pressed].pressed = false; }
    m_pressed = id;
    if (id != kNoNode) {
        m_nodes[id].pressed = true;
        SetFocus(id);
        if (m_nodes[id].edit) { // place the caret (Shift+click extends the selection: UiModule handles that via drag)
            m_nodes[id].edit->SetCaret(FieldIndexAt(id, p));
            CaretMoved();
        }
    }
    return {};
}

std::string Document::PointerUp(Vec2 p) {
    m_pointerPos = p;
    if (m_resizing != kNoNode) { m_resizing = kNoNode; return {}; }
    if (m_mediaPressed != kNoNode && m_mediaPressed < m_nodes.size()) { MediaPointer(m_mediaPressed, p, false, false, true, 0); } // (released over the element it was pressed on: the drag stays with it)
    m_mediaPressed = kNoNode;
    const NodeId pressed = m_pressed;
    m_pressed = kNoNode;
    if (pressed == kNoNode) { return {}; }
    m_nodes[pressed].pressed = false;
    const Rect& b = m_nodes[pressed].box;
    const bool inside = p.x >= b.min.x && p.x < b.max.x && p.y >= b.min.y && p.y < b.max.y;
    if (inside) { m_clicked = pressed; }
    // A text field's action is its submit (Enter): clicking into it only focuses it (it fired 'play' on every click).
    return inside && !m_nodes[pressed].edit ? m_nodes[pressed].action : std::string{};
}

void Document::SetFocus(NodeId id) {
    if (m_focused != kNoNode) { m_nodes[m_focused].focused = false; }
    m_focused = id;
    if (id != kNoNode) {
        m_nodes[id].focused = true;
        ScrollIntoView(id);
        if (m_nodes[id].edit) { CaretMoved(); } // the caret shows right away, not in an off blink phase
    }
}

namespace {
bool Visible(const std::vector<Node>& nodes, NodeId id) {
    for (; id != kNoNode; id = nodes[id].parent) {
        if (nodes[id].style.display == Display::None || !nodes[id].style.visible) { return false; }
    }
    return true;
}
} // namespace

void Document::FocusNext(bool backwards) {
    std::vector<NodeId> order; // tree order (Add appends, but children can be added later: walk the tree)
    std::vector<NodeId> stack{0};
    while (!stack.empty()) {
        const NodeId id = stack.back();
        stack.pop_back();
        if (m_nodes[id].focusable && Visible(m_nodes, id)) { order.push_back(id); }
        for (auto it = m_nodes[id].children.rbegin(); it != m_nodes[id].children.rend(); ++it) { stack.push_back(*it); }
    }
    if (order.empty()) { return; }
    const auto at = std::find(order.begin(), order.end(), m_focused);
    if (at == order.end()) { SetFocus(backwards ? order.back() : order.front()); return; }
    const std::size_t i = std::size_t(at - order.begin());
    SetFocus(order[(i + (backwards ? order.size() - 1 : 1)) % order.size()]);
}

void Document::FocusDirection(Vec2 dir) {
    if (m_focused == kNoNode) { FocusNext(); return; }
    const Rect& from = m_nodes[m_focused].box;
    const Vec2 a{(from.min.x + from.max.x) * 0.5f, (from.min.y + from.max.y) * 0.5f};
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (len <= 0) { return; }
    dir = {dir.x / len, dir.y / len};
    NodeId best = kNoNode;
    float bestScore = 1e30f;
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        const Node& n = m_nodes[i];
        if (!n.focusable || NodeId(i) == m_focused || !Visible(m_nodes, NodeId(i))) { continue; }
        const Vec2 b{(n.box.min.x + n.box.max.x) * 0.5f, (n.box.min.y + n.box.max.y) * 0.5f};
        const Vec2 d{b.x - a.x, b.y - a.y};
        const float along = d.x * dir.x + d.y * dir.y;
        if (along <= 0.5f) { continue; }
        const float across = std::fabs(d.x * dir.y - d.y * dir.x);
        const float score = along + 2.0f * across; // prefer straight ahead
        if (score < bestScore) { bestScore = score, best = NodeId(i); }
    }
    if (best != kNoNode) { SetFocus(best); }
}

std::string Document::ActivateFocused() { return m_focused == kNoNode ? std::string{} : m_nodes[m_focused].action; }

std::vector<std::string> TakeUnsupportedCss() {
    macro::LockGuard lock(g_unsupportedMutex);
    std::vector<std::string> out(g_unsupported.begin(), g_unsupported.end());
    g_reported.insert(g_unsupported.begin(), g_unsupported.end());
    g_unsupported.clear();
    return out;
}

} // namespace macro::ui
