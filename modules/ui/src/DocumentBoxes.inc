// Document: heights, inline formatting, positioned boxes, flex / grid, and the layout entry points (included by
// Document.cpp). Not a header: it shares Document.cpp's includes and anonymous namespace helpers.
float Document::HeightBase(NodeId id) const {
    const NodeId p = m_nodes[id].parent;
    if (p == kNoNode) { return m_viewport.y; }
    const Node& pn = m_nodes[p];
    const Style& ps = pn.style;
    const float frame = ps.padding.Vertical() + ps.border.Vertical();
    if (p == 0) { return std::max(0.0f, pn.box.max.y - pn.box.min.y - frame); }
    const CssEnv env{ps.fontSize, m_rootFontSize, m_viewport};
    if (ps.height.unit == Length::Unit::Percent) {
        const float b = HeightBase(p);
        return b < 0 ? -1.0f : std::max(0.0f, ps.height.Resolve(b, 0, env) - frame);
    }
    if (ps.height.IsAuto() || ps.height.unit == Length::Unit::Expr) { return -1.0f; }
    return std::max(0.0f, ps.height.Resolve(0, 0, env) - frame);
}

bool Document::HeightAuto(NodeId id) const {
    const Length& h = m_nodes[id].style.height;
    return h.IsAuto() || (h.unit == Length::Unit::Percent && HeightBase(id) < 0);
}

/// Multi-column layout (columns / column-count / column-width): the content is laid out at the column width, then its
/// block children and line boxes are dealt into the columns in order, the column height balanced (the smallest that
/// fits them into the column count). Inline boxes spanning a moved line keep their box (their text moves).
Document::Strut Document::LayoutColumns(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf, bool newContext) {
    Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frameX = st.border.Horizontal() + st.padding.Horizontal();
    const float W = std::max(0.0f, n.box.max.x - n.box.min.x - frameX);
    const float gap = st.columnGap > 0 ? st.columnGap : st.fontSize;
    int count = st.columnCount > 0 ? st.columnCount : 1 << 20;
    if (st.columnWidth > 0) { count = std::min(count, std::max(1, int((W + gap) / (st.columnWidth + gap)))); }
    count = std::max(1, std::min(count, 32));
    const float colW = std::max(0.0f, (W - gap * float(count - 1)) / float(count));
    const Rect full = n.box;
    n.box.max.x = n.box.min.x + colW + frameX;
    m_multicolBusy = id;
    float h = 0;
    const Strut strut = LayoutFlow(id, topAbsorbed, h, measure, sizeSelf, newContext);
    m_multicolBusy = kNoNode;
    m_nodes[id].box.min.x = full.min.x, m_nodes[id].box.max.x = full.max.x;
    contentHeight = h;
    if (count == 1) { return strut; }
    // units in order: block children (moved with their subtree) and line boxes (their text fragments)
    struct Unit { float top, bottom; NodeId block; };
    std::vector<Unit> units;
    std::vector<std::pair<NodeId, std::size_t>> frags; // (#text node, fragment index) by line top
    std::vector<float> fragTop;
    const float top = m_nodes[id].box.min.y + st.border.top + st.padding.top;
    std::vector<NodeId> stack(m_nodes[id].children.rbegin(), m_nodes[id].children.rend());
    while (!stack.empty()) {
        const NodeId k = stack.back();
        stack.pop_back();
        const Node& kn = m_nodes[k];
        if (kn.style.display == Display::None || kn.style.position == Position::Absolute) { continue; }
        if (kn.tag == "#text") {
            for (std::size_t f = 0; f < kn.fragments.size(); ++f) {
                const Rect r = kn.fragments[f].rect;
                frags.push_back({k, f}), fragTop.push_back(r.min.y);
                units.push_back({r.min.y, r.max.y + std::max(0.0f, (LineHeight(kn.style) - kn.style.fontSize) * 0.5f), kNoNode}); // (to the line box's bottom)
            }
            continue;
        }
        if (!kn.style.inlineLevel || kn.style.display == Display::InlineBlock) { units.push_back({kn.box.min.y, kn.box.max.y, k}); continue; } // (blocks, atomic inlines)
        for (auto it = kn.children.rbegin(); it != kn.children.rend(); ++it) { stack.push_back(*it); }
    }
    std::stable_sort(units.begin(), units.end(), [](const Unit& a, const Unit& b) { return a.top < b.top; });
    if (units.empty()) { return strut; }
    auto deal = [&](float limit, std::vector<int>* colOf, std::vector<float>* colTops) { // greedy: a new column when the unit would pass the limit
        int col = 0;
        float colTop = top, tallest = 0;
        bool empty = true; // (a column takes at least one unit)
        if (colTops) { colTops->assign(1, top); }
        for (std::size_t u = 0; u < units.size(); ++u) {
            if (!empty && units[u].bottom - colTop > limit + 0.5f && units[u].top > colTop + 0.5f && col < count - 1) {
                ++col, colTop = units[u].top - (units[0].top - top); // (the same leading above the first line of every column)
                if (colTops) { colTops->push_back(colTop); }
            }
            empty = false;
            tallest = std::max(tallest, units[u].bottom - colTop);
            if (colOf) { colOf->push_back(col); }
        }
        return tallest;
    };
    float lo = h / float(count), hi = h;
    for (int it = 0; it < 16; ++it) { const float mid = (lo + hi) * 0.5f; if (deal(mid, nullptr, nullptr) <= mid + 0.5f) { hi = mid; } else { lo = mid; } }
    std::vector<int> colOf;
    std::vector<float> colTops;
    const float tallest = deal(hi, &colOf, &colTops);
    for (std::size_t u = 0; u < units.size(); ++u) {
        const int col = colOf[u];
        if (col == 0) { continue; }
        const Vec2 d{float(col) * (colW + gap), top - colTops[std::size_t(col)]};
        if (units[u].block != kNoNode) { Translate(units[u].block, d); continue; }
        for (std::size_t f = 0; f < frags.size(); ++f) { // (the fragments of this line)
            if (std::fabs(fragTop[f] - units[u].top) < 0.01f) {
                Rect& r = m_nodes[frags[f].first].fragments[frags[f].second].rect;
                if (std::fabs(r.min.y - units[u].top) < 0.01f) { r.min += d, r.max += d; }
            }
        }
    }
    contentHeight = tallest;
    if (sizeSelf && id != 0 && HeightAuto(id)) { m_nodes[id].box.max.y = m_nodes[id].box.min.y + tallest + st.padding.Vertical() + st.border.Vertical(); }
    return strut;
}

Document::Strut Document::LayoutFlow(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf, bool newContext) {
    if (m_multicolBusy != id && m_standards && (m_nodes[id].style.columnCount > 1 || m_nodes[id].style.columnWidth > 0)) { return LayoutColumns(id, topAbsorbed, contentHeight, measure, sizeSelf, newContext); }
    Node& n0 = m_nodes[id];
    n0.lines.clear(), n0.fragments.clear(), n0.flowBaseline = -1;
    const Style& st = n0.style;
    // A new block formatting context (the root, flow-root, inline-block, overflow other than visible, a float, a flex /
    // grid item, anything measured on its own) keeps its floats inside and grows to contain them.
    const bool bfcRoot = newContext || !sizeSelf || id == 0 || st.display == Display::FlowRoot || st.display == Display::InlineBlock ||
                         st.overflow != Overflow::Visible || st.floatSide != 0;
    std::vector<FloatBox> ownFloats;
    std::vector<FloatBox>* const outerFloats = m_floats;
    if (bfcRoot || !m_floats) { m_floats = &ownFloats; }
    const float x = n0.box.min.x + st.border.left + st.padding.left, top = n0.box.min.y + st.border.top + st.padding.top;
    const float width = std::max(0.0f, n0.box.max.x - n0.box.min.x - st.border.Horizontal() - st.padding.Horizontal());
    const CssEnv penv{st.fontSize, m_rootFontSize, m_viewport};
    float y = top;
    Strut strut;
    bool first = true;
    std::vector<NodeId> run;
    auto flushRun = [&] {
        bool content = false;
        for (NodeId c : run) { content = content || !BlankText(m_nodes[c]); }
        if (content) {
            y += strut.Value(), strut = {};
            float used = width;
            if (st.textBalance && width > 0) { // text-wrap: balance - the narrowest width that keeps the line count
                const float h0 = LayoutInline(id, run, x, y, width, measure);
                if (h0 > LineHeight(st) * 1.5f) {
                    float lo = width * 0.3f, hi = width;
                    for (int it = 0; it < 10; ++it) {
                        const float mid = (lo + hi) * 0.5f;
                        if (LayoutInline(id, run, x, y, mid, measure) <= h0 + 0.5f) { hi = mid; } else { lo = mid; }
                    }
                    used = std::ceil(hi);
                }
            }
            y += LayoutInline(id, run, x, y, used, measure);
            first = false;
        } else {
            for (NodeId c : run) { m_nodes[c].fragments.clear(), m_nodes[c].box = Rect::FromPosSize({x, y}, {0, 0}); }
        }
        run.clear();
    };
    const std::vector<NodeId> children = m_nodes[id].children; // (copied: m_nodes is stable, but children reads stay simple)
    for (NodeId c : children) {
        if (!InFlow(c)) { // (an absolute box with auto offsets goes where it would have been: its static position)
            if (m_nodes[c].style.position == Position::Absolute) { m_nodes[c].staticPos = {x, y + (run.empty() ? strut.Value() : 0.0f)}; }
            continue;
        }
        if (!BlockLevel(c)) { run.push_back(c); continue; }
        const bool inRun = m_nodes[c].style.floatSide != 0 && std::any_of(run.begin(), run.end(), [&](NodeId k) { return !BlankText(m_nodes[k]); });
        if (!inRun) { flushRun(); } // (a float among the text: placed at the line it is on - the text around it keeps flowing)
        const Style cs = m_nodes[c].style;
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        if (cs.floatSide != 0) { // a float: shrink-to-fit, at the current line, as far left / right as the other floats allow
            float w = cs.width.IsAuto() ? ContentSize(c, std::max(0.0f, width - cs.margin.Horizontal()), measure).x : cs.width.Resolve(width, width, env);
            w = std::max(0.0f, Clamp(w, cs.minWidth, cs.maxWidth, width, env));
            float h = 0;
            if (FlowContainer(c)) {
                m_nodes[c].box = Rect::FromPosSize({x, y}, {w, 0});
                float ch = 0;
                (void)LayoutFlow(c, false, ch, measure, true, true);
                h = m_nodes[c].box.max.y - m_nodes[c].box.min.y;
            } else {
                h = HeightAuto(c) ? ContentSize(c, w, measure).y : cs.height.Resolve(HeightBase(c), 0, env);
                h = std::max(0.0f, Clamp(h, cs.minHeight, cs.maxHeight, 0, env));
            }
            const float mw = w + cs.margin.Horizontal(), mh = h + cs.margin.Vertical();
            float fy = y + strut.Value();
            for (const FloatBox& f : *m_floats) { fy = std::max(fy, f.rect.min.y); } // (not above an earlier float)
            if (cs.clearSide) { for (const FloatBox& f : *m_floats) { if ((f.left && (cs.clearSide & 1)) || (!f.left && (cs.clearSide & 2))) { fy = std::max(fy, f.rect.max.y); } } }
            float fx = x;
            for (int guard = 0; guard < 64; ++guard) {
                const auto [l, r] = FloatBand(fy, fy + mh, x, x + width);
                fx = cs.floatSide == 1 ? l : r - mw;
                if (r - l + 0.01f >= mw || (l <= x && r >= x + width)) { break; }
                float below = 1e30f;
                for (const FloatBox& f : *m_floats) { if (f.rect.max.y > fy + 0.01f && f.rect.min.y < fy + mh) { below = std::min(below, f.rect.max.y); } }
                if (below >= 1e29f) { break; }
                fy = below;
            }
            const Rect border = Rect::FromPosSize({fx + cs.margin.left, fy + cs.margin.top}, {w, h});
            m_nodes[c].box = border;
            if (FlowContainer(c)) { float ch = 0; (void)LayoutFlow(c, false, ch, measure, false, true); } else { LayoutNode(c, measure); }
            m_floats->push_back({Rect::FromPosSize({fx, fy}, {mw, mh}), cs.floatSide == 1});
            continue;
        }
        Strut topStrut = TopStrut(c);
        if (first && topAbsorbed) { topStrut = {}; } // (merged into this box's own top margin by our parent)
        strut.pos = std::max(strut.pos, topStrut.pos), strut.neg = std::min(strut.neg, topStrut.neg);
        // width: auto fills the containing block minus the margins; lengths resolve against it
        float w = cs.width.IsAuto() ? width - cs.margin.Horizontal() : cs.width.Resolve(width, width, env);
        if ((cs.display == Display::Table || Orthogonal(c)) && cs.width.IsAuto()) { w = ContentSize(c, std::max(0.0f, width - cs.margin.Horizontal()), measure).x; } // (tables: shrink-to-fit)
        w = std::max(0.0f, Clamp(w, cs.minWidth, cs.maxWidth, width, env));
        float left = st.rtl && !cs.width.IsAuto() ? x + width - cs.margin.right - w : x + cs.margin.left;
        if (!cs.width.IsAuto() && (cs.marginAuto & 10)) { // margin: auto centres (both) or pushes (one side)
            const float free = width - w - ((cs.marginAuto & 8) ? 0.0f : cs.margin.left) - ((cs.marginAuto & 2) ? 0.0f : cs.margin.right);
            if ((cs.marginAuto & 10) == 10) { left = x + std::max(0.0f, free) * 0.5f; }
            else if (cs.marginAuto & 8) { left = x + width - cs.margin.right - w; }
        }
        const bool empty = FlowContainer(c) && cs.height.IsAuto() && cs.minHeight.IsAuto() && cs.border.Vertical() == 0 && cs.padding.Vertical() == 0 &&
                           std::none_of(m_nodes[c].children.begin(), m_nodes[c].children.end(), [&](NodeId k) { return InFlow(k) && !BlankText(m_nodes[k]); });
        if (empty) { // its margins collapse through it (CSS 2 8.3.1)
            strut.Add(cs.margin.bottom);
            m_nodes[c].box = Rect::FromPosSize({left, y + strut.Value()}, {w, 0});
            float ch = 0;
            (void)LayoutFlow(c, false, ch, measure);
            m_nodes[c].box = Rect::FromPosSize({left, y + strut.Value()}, {w, 0});
            continue;
        }
        float borderTop = y + strut.Value();
        if (cs.clearSide) { // clear: below the floats on that side
            for (const FloatBox& f : *m_floats) { if ((f.left && (cs.clearSide & 1)) || (!f.left && (cs.clearSide & 2))) { borderTop = std::max(borderTop, f.rect.max.y + cs.margin.top * 0.0f); } }
        }
        m_nodes[c].box = Rect::FromPosSize({left, borderTop}, {w, 0});
        if (FlowContainer(c)) {
            float ch = 0;
            const Strut inner = LayoutFlow(c, CollapsesTop(c), ch, measure); // (sets c's height)
            strut = {};
            if (CollapsesBottom(c)) { strut = inner; }
            strut.Add(cs.margin.bottom);
        } else { // flex / grid / replaced: the height from its own algorithm
            float h = HeightAuto(c) ? ContentSize(c, w, measure).y : cs.height.Resolve(HeightBase(c), 0, env);
            h = std::max(0.0f, Clamp(h, cs.minHeight, cs.maxHeight, std::max(0.0f, HeightBase(c)), env));
            m_nodes[c].box = Rect::FromPosSize({left, borderTop}, {w, h});
            LayoutNode(c, measure);
            strut = {};
            strut.Add(cs.margin.bottom);
        }
        if (m_nodes[c].flowBaseline >= 0) { m_nodes[id].flowBaseline = m_nodes[c].box.min.y + m_nodes[c].flowBaseline - m_nodes[id].box.min.y; }
        y = m_nodes[c].box.max.y;
        first = false;
    }
    flushRun();
    Strut trailing;
    if (CollapsesBottom(id) && !bfcRoot) { trailing = strut; } else { y += strut.Value(); }
    contentHeight = y - top;
    if (st.lineClamp > 0) { // line-clamp: the lines after the n-th go, the n-th ends in an ellipsis
        std::vector<NodeId> texts;
        std::vector<NodeId> stack(m_nodes[id].children.rbegin(), m_nodes[id].children.rend());
        while (!stack.empty()) {
            const NodeId k = stack.back();
            stack.pop_back();
            if (m_nodes[k].tag == "#text") { texts.push_back(k); continue; }
            for (auto it = m_nodes[k].children.rbegin(); it != m_nodes[k].children.rend(); ++it) { stack.push_back(*it); }
        }
        std::vector<float> tops;
        for (NodeId k : texts) { for (const Node::Fragment& f : m_nodes[k].fragments) { tops.push_back(std::round(f.rect.min.y * 2) * 0.5f); } }
        std::sort(tops.begin(), tops.end());
        tops.erase(std::unique(tops.begin(), tops.end(), [](float a, float b) { return std::fabs(a - b) < 1.0f; }), tops.end());
        if (tops.size() > st.lineClamp) {
            const float cut = tops[st.lineClamp] - 0.5f, lastTop = tops[st.lineClamp - 1];
            Node::Fragment* lastFrag = nullptr;
            NodeId lastNode = kNoNode;
            for (NodeId k : texts) {
                auto& fr = m_nodes[k].fragments;
                fr.erase(std::remove_if(fr.begin(), fr.end(), [&](const Node::Fragment& f) { return f.rect.min.y >= cut; }), fr.end());
                for (Node::Fragment& f : fr) { if (std::fabs(f.rect.min.y - lastTop) < 1.0f && (!lastFrag || f.rect.max.x >= lastFrag->rect.max.x)) { lastFrag = &f, lastNode = k; } }
            }
            if (lastFrag) {
                const Style& ts = m_nodes[lastNode].style;
                const float limit = x + width;
                std::string t = lastFrag->text;
                while (!t.empty() && lastFrag->rect.min.x + TextWidth(ts, t + "\xE2\x80\xA6", measure) > limit + 0.01f) {
                    std::size_t lastCp = 0;
                    for (std::size_t c = 0; c < t.size(); c = NextCodepoint(t, c)) { lastCp = c; }
                    t.erase(lastCp);
                }
                while (!t.empty() && t.back() == ' ') { t.pop_back(); }
                lastFrag->text = t + "\xE2\x80\xA6";
                lastFrag->rect.max.x = lastFrag->rect.min.x + TextWidth(ts, lastFrag->text, measure);
            }
            contentHeight = std::max(0.0f, tops[st.lineClamp] - tops[0]); // (the first n line boxes: line tops differ by the leading only)
        }
    }
    if (bfcRoot) { for (const FloatBox& f : ownFloats) { contentHeight = std::max(contentHeight, f.rect.max.y - top); } } // (contains its floats)
    m_floats = outerFloats;
    Node& n = m_nodes[id];
    if (sizeSelf && id != 0) { // (a size given by a flex / grid parent, or the viewport for the root, stays)
        float h = HeightAuto(id) ? contentHeight + st.padding.Vertical() + st.border.Vertical() : st.height.Resolve(HeightBase(id), 0, penv);
        h = std::max(0.0f, Clamp(h, st.minHeight, st.maxHeight, std::max(0.0f, HeightBase(id)), penv));
        n.box.max.y = n.box.min.y + h;
    }
    LayoutAbsolute(id, measure);
    if (st.overflow == Overflow::Scroll) {
        const float bottom = top + contentHeight;
        const float innerBottom = n.box.max.y - st.border.bottom - st.padding.bottom;
        n.scrollMax = std::max(0.0f, bottom - innerBottom);
        n.scrollY = std::clamp(n.scrollY, 0.0f, n.scrollMax);
        if (n.scrollY > 0) { for (NodeId c : children) { Translate(c, {0, -n.scrollY}); } }
    }
    return trailing;
}

namespace {
struct InlineItem {
    enum class Kind : std::uint8_t { Word, Space, Atomic, Open, Close, Break } kind;
    NodeId node;
    std::string text;
    float width = 0;
    bool wrap = true; ///< a line may break before this item (white-space allows it)
};
} // namespace

/// One run of inline-level children in line boxes: returns the height of the lines.
float Document::LayoutInline(NodeId container, const std::vector<NodeId>& run, float x, float y, float width, const TextMeasure& measure) {
    const Style& cst = m_nodes[container].style;
    std::vector<InlineItem> items;
    bool lastSpace = true; // (collapsible spaces at the start of the run go)
    std::vector<NodeId> inlines; // inline elements of the run (their fragments)
    std::function<void(NodeId)> walk = [&](NodeId k) {
        Node& node = m_nodes[k];
        node.fragments.clear(), node.lines.clear();
        if (!InFlow(k)) { return; }
        const Style& s = node.style;
        if (node.tag == "#text") {
            const bool collapse = s.whiteSpace == WhiteSpace::Normal || s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::PreLine;
            const bool newlines = s.whiteSpace != WhiteSpace::Normal && s.whiteSpace != WhiteSpace::NoWrap;
            const bool wrap = s.whiteSpace != WhiteSpace::NoWrap && s.whiteSpace != WhiteSpace::Pre;
            const std::string text = s.textTransform == TextTransform::None ? node.text : Transformed(node.text, s.textTransform);
            std::size_t i = 0;
            while (i < text.size()) {
                const char c = text[i];
                if (c == '\n' && newlines) { items.push_back({InlineItem::Kind::Break, k, {}, 0, true}), lastSpace = collapse, ++i; continue; }
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    std::size_t j = i;
                    while (j < text.size() && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || (text[j] == '\n' && !newlines))) { ++j; }
                    if (collapse) {
                        if (!lastSpace) { items.push_back({InlineItem::Kind::Space, k, " ", TextWidth(s, " ", measure), wrap}); }
                    } else {
                        std::string spaces;
                        for (std::size_t q = i; q < j; ++q) { if (text[q] == '\t') { spaces.append(s.tabSize, ' '); } else { spaces += ' '; } }
                        items.push_back({InlineItem::Kind::Space, k, spaces, TextWidth(s, spaces, measure), wrap});
                    }
                    lastSpace = true, i = j;
                    continue;
                }
                std::size_t j = i;
                while (j < text.size() && text[j] != ' ' && text[j] != '\t' && text[j] != '\n' && text[j] != '\r') { ++j; }
                const std::string_view word = std::string_view(text).substr(i, j - i);
                for (std::string_view piece : wrap ? BreakPieces(word) : std::vector<std::string_view>{word}) { // (break opportunities inside it)
                    items.push_back({InlineItem::Kind::Word, k, std::string(piece), TextWidth(s, piece, measure), wrap});
                }
                lastSpace = false, i = j;
            }
            return;
        }
        if (node.tag == "br") { items.push_back({InlineItem::Kind::Break, k, {}, 0, true}), lastSpace = true; return; }
        if (s.display == Display::Inline) { // an inline box: its left side, its contents, its right side
            inlines.push_back(k);
            items.push_back({InlineItem::Kind::Open, k, {}, s.margin.left + s.border.left + s.padding.left, true});
            for (NodeId c : node.children) { walk(c); }
            items.push_back({InlineItem::Kind::Close, k, {}, s.margin.right + s.border.right + s.padding.right, false});
            return;
        }
        // atomic inline (inline-block, inline-flex / grid, replaced): sized like a shrink-to-fit block
        const CssEnv env{s.fontSize, m_rootFontSize, m_viewport};
        const float avail = std::max(0.0f, width - s.margin.Horizontal());
        float w = s.width.IsAuto() ? ContentSize(k, avail, measure).x : s.width.Resolve(width, width, env);
        w = std::max(0.0f, Clamp(w, s.minWidth, s.maxWidth, width, env));
        node.box = Rect::FromPosSize({0, 0}, {w, 0});
        items.push_back({InlineItem::Kind::Atomic, k, {}, w + s.margin.Horizontal(), cst.whiteSpace != WhiteSpace::NoWrap && cst.whiteSpace != WhiteSpace::Pre});
        lastSpace = false;
    };
    for (NodeId k : run) { walk(k); }
    // atomic heights (their width is known now)
    for (const InlineItem& it : items) {
        if (it.kind != InlineItem::Kind::Atomic) { continue; }
        Node& node = m_nodes[it.node];
        const Style& s = node.style;
        const CssEnv env{s.fontSize, m_rootFontSize, m_viewport};
        const float w = node.box.max.x - node.box.min.x;
        float h = 0;
        if (!s.height.IsAuto()) { h = s.height.Resolve(0, 0, env); }
        else if (FlowContainer(it.node)) { node.box = Rect::FromPosSize({0, 0}, {w, 0}); float ch = 0; (void)LayoutFlow(it.node, false, ch, measure); h = node.box.max.y - node.box.min.y; }
        else { h = ContentSize(it.node, w, measure).y; }
        h = std::max(0.0f, Clamp(h, s.minHeight, s.maxHeight, 0, env));
        node.box = Rect::FromPosSize({0, 0}, {w, h});
    }
    // lines: greedy, breaking before a word / atomic that would overflow (where white-space allows)
    auto breakLine = [&](std::size_t begin, float avail) {
        float used = 0;
        bool hasContent = false;
        for (std::size_t i = begin; i < items.size(); ++i) {
            const InlineItem& it = items[i];
            if (it.kind == InlineItem::Kind::Break) { return i + 1; }
            const bool solid = it.kind == InlineItem::Kind::Word || it.kind == InlineItem::Kind::Atomic;
            if (it.kind == InlineItem::Kind::Word && it.wrap && used + it.width > avail + 0.01f && m_nodes[it.node].style.breakWords && it.text.size() > 1) {
                // overflow-wrap: anywhere / break-word: a word wider than the space left splits where it stops fitting
                const Style& ws = m_nodes[it.node].style;
                std::size_t cut = 0, c = 0;
                while (c < it.text.size()) {
                    const std::size_t nextC = NextCodepoint(it.text, c);
                    if (used + TextWidth(ws, std::string_view(it.text).substr(0, nextC), measure) > avail + 0.01f) { break; }
                    cut = nextC, c = nextC;
                }
                if (cut == 0 && !hasContent) { cut = NextCodepoint(it.text, 0); } // (at least one character per line)
                if (cut > 0 && cut < it.text.size()) {
                    InlineItem rest = it;
                    rest.text = it.text.substr(cut), rest.width = TextWidth(ws, rest.text, measure);
                    items[i].text = it.text.substr(0, cut), items[i].width = TextWidth(ws, items[i].text, measure);
                    items.insert(items.begin() + std::ptrdiff_t(i) + 1, rest);
                    return i + 1;
                }
            }
            if (solid && hasContent && it.wrap && used + it.width > avail + 0.01f) {
                std::size_t cut = i; // (open boxes just before the word move with it)
                while (cut > begin && items[cut - 1].kind == InlineItem::Kind::Open) { --cut; }
                return cut;
            }
            used += it.width;
            hasContent = hasContent || solid;
        }
        return items.size();
    };
    // place each line: widths without the spaces at its ends, the baseline from the tallest parts, then the fragments
    auto shiftOf = [&](NodeId k) { // baseline shift from vertical-align on the inline ancestors up to the container (down = +)
        float shift = 0;
        for (NodeId a = m_nodes[k].parent; a != kNoNode && a != container; a = m_nodes[a].parent) {
            const Style& as = m_nodes[a].style;
            const float pfs = m_nodes[a].parent != kNoNode ? m_nodes[m_nodes[a].parent].style.fontSize : as.fontSize;
            if (as.verticalAlign == VerticalAlign::Sub) { shift += pfs * 0.2f; }
            else if (as.verticalAlign == VerticalAlign::Super) { shift -= pfs * 0.35f; }
            else if (as.verticalAlign == VerticalAlign::Length) { shift -= as.verticalAlignPx; }
        }
        return shift;
    };
    std::vector<std::pair<NodeId, float>> openAt; // inline boxes open at the pen: where their piece on this line starts
    float lineTop = y;
    const float strutHeight = LineHeight(cst);
    for (std::size_t next = 0; next < items.size() || lineTop == y;) {
        // the space beside the floats at this line (moved below them when even the first word does not fit)
        float lineX = x, lineW = width;
        if (m_floats && !m_floats->empty()) {
            float need = 0;
            for (std::size_t i = next; i < items.size(); ++i) {
                if (items[i].kind == InlineItem::Kind::Word || items[i].kind == InlineItem::Kind::Atomic) { need = items[i].width; break; }
            }
            for (int guard = 0; guard < 64; ++guard) {
                const auto [l, r] = FloatBand(lineTop, lineTop + strutHeight, x, x + width);
                lineX = l, lineW = std::max(0.0f, r - l);
                if (lineW + 0.01f >= need || (l <= x && r >= x + width)) { break; }
                float below = 1e30f;
                for (const FloatBox& f : *m_floats) { if (f.rect.max.y > lineTop + 0.01f && f.rect.min.y < lineTop + strutHeight) { below = std::min(below, f.rect.max.y); } }
                if (below >= 1e29f) { break; }
                lineTop = below;
            }
        }
        const std::size_t lb = next, le = breakLine(next, lineW);
        next = le;
        auto collapsibleSpace = [&](std::size_t i) { return items[i].kind == InlineItem::Kind::Space && m_nodes[items[i].node].style.whiteSpace != WhiteSpace::Pre &&
                                                         m_nodes[items[i].node].style.whiteSpace != WhiteSpace::PreWrap; };
        std::vector<bool> skip(items.size(), false);
        for (std::size_t i = lb; i < le && (collapsibleSpace(i) || items[i].kind == InlineItem::Kind::Open); ++i) { if (collapsibleSpace(i)) { skip[i] = true; } }
        for (std::size_t i = le; i > lb; --i) {
            const std::size_t q = i - 1;
            if (items[q].kind == InlineItem::Kind::Close || items[q].kind == InlineItem::Kind::Break) { continue; }
            if (collapsibleSpace(q)) { skip[q] = true; continue; }
            break;
        }
        float lineWidth = 0;
        for (std::size_t i = lb; i < le; ++i) { if (!skip[i]) { lineWidth += items[i].width; } }
        // vertical metrics: the container's strut, then every part (text: em box + half-leading; atomic: margin box)
        const float sfs = cst.fontSize, slh = LineHeight(cst);
        float above = sfs * kAscent + (slh - sfs) * 0.5f, below = sfs * kDescent + (slh - sfs) * 0.5f;
        for (std::size_t i = lb; i < le; ++i) {
            const InlineItem& it = items[i];
            if (skip[i] || it.kind == InlineItem::Kind::Break || it.kind == InlineItem::Kind::Close) { continue; }
            const Node& node = m_nodes[it.node];
            const float shift = shiftOf(it.node);
            if (it.kind == InlineItem::Kind::Atomic) {
                const Style& s = node.style;
                const float h = node.box.max.y - node.box.min.y + s.margin.Vertical();
                if (s.verticalAlign == VerticalAlign::Top || s.verticalAlign == VerticalAlign::Bottom) { below = std::max(below, h - above); continue; }
                // baseline: an inline-block's last line box (overflow visible), else the bottom margin edge
                const bool lineBaseline = node.flowBaseline >= 0 && s.overflow == Overflow::Visible && s.verticalAlign == VerticalAlign::Baseline;
                const float up = s.verticalAlign == VerticalAlign::Middle ? h * 0.5f + cst.fontSize * 0.25f : lineBaseline ? s.margin.top + node.flowBaseline : h;
                above = std::max(above, up - shift), below = std::max(below, h - up + shift);
            } else {
                const Style& s = node.style;
                const float lh = LineHeight(s), fs = s.fontSize;
                above = std::max(above, fs * kAscent + (lh - fs) * 0.5f - shift), below = std::max(below, fs * kDescent + (lh - fs) * 0.5f + shift);
            }
        }
        const float baseline = lineTop + above, lineHeight = above + below;
        m_nodes[container].flowBaseline = baseline - m_nodes[container].box.min.y; // (the last line's wins)
        // text-align: justify - every line but the last (and those ended by <br>) stretches at its spaces
        float perSpace = 0;
        const bool lastLine = le >= items.size() || (le > lb && items[le - 1].kind == InlineItem::Kind::Break);
        if ((lastLine ? cst.textAlignLast == 4 : cst.textJustify) && !(le > lb && items[le - 1].kind == InlineItem::Kind::Break && cst.textAlignLast != 4)) {
            int spaces = 0;
            for (std::size_t i = lb; i < le; ++i) { spaces += !skip[i] && items[i].kind == InlineItem::Kind::Space; }
            if (spaces > 0 && lineW > lineWidth) { perSpace = (lineW - lineWidth) / float(spaces), lineWidth = lineW; }
        }
        TextAlign align = cst.textAlign;
        if (lastLine && cst.textAlignLast >= 1 && cst.textAlignLast <= 3) { align = cst.textAlignLast == 1 ? TextAlign::Start : cst.textAlignLast == 2 ? TextAlign::Center : TextAlign::End; }
        if (cst.rtl) { align = align == TextAlign::Start ? TextAlign::End : align == TextAlign::End ? TextAlign::Start : align; }
        float pen = lineX + (align == TextAlign::Center ? (lineW - lineWidth) * 0.5f : align == TextAlign::End ? lineW - lineWidth : 0.0f);
        for (auto& o : openAt) { o.second = pen; } // (boxes continued from the line above start at this line's edge)
        for (std::size_t i = lb; i < le; ++i) {
            const InlineItem& it = items[i];
            if (it.kind == InlineItem::Kind::Open) {
                const Style& s = m_nodes[it.node].style;
                openAt.push_back({it.node, pen + s.margin.left});
                pen += it.width;
                continue;
            }
            if (it.kind == InlineItem::Kind::Close) {
                const Style& s = m_nodes[it.node].style;
                pen += it.width - s.margin.right;
                for (std::size_t q = openAt.size(); q > 0; --q) {
                    if (openAt[q - 1].first != it.node) { continue; }
                    const float fs = s.fontSize, sh = shiftOf(it.node) + 0.0f;
                    const Rect r{{openAt[q - 1].second, baseline + sh - fs * kAscent - s.padding.top - s.border.top}, {pen, baseline + sh + fs * kDescent + s.padding.bottom + s.border.bottom}};
                    m_nodes[it.node].fragments.push_back({{}, r});
                    openAt.erase(openAt.begin() + std::ptrdiff_t(q - 1));
                    break;
                }
                pen += s.margin.right;
                continue;
            }
            if (skip[i] || it.kind == InlineItem::Kind::Break) { continue; }
            Node& node = m_nodes[it.node];
            const float shift = shiftOf(it.node);
            if (it.kind == InlineItem::Kind::Atomic) {
                const Style& s = node.style;
                const float w = node.box.max.x - node.box.min.x, h = node.box.max.y - node.box.min.y;
                const bool lineBaseline = node.flowBaseline >= 0 && s.overflow == Overflow::Visible && s.verticalAlign == VerticalAlign::Baseline;
                float boxTop = lineBaseline ? baseline + shift - node.flowBaseline : baseline + shift - h - s.margin.bottom; // (baseline: its last line, or the bottom margin edge)
                if (s.verticalAlign == VerticalAlign::Top) { boxTop = lineTop + s.margin.top; }
                else if (s.verticalAlign == VerticalAlign::Bottom) { boxTop = lineTop + lineHeight - s.margin.bottom - h; }
                else if (s.verticalAlign == VerticalAlign::Middle) { boxTop = baseline - cst.fontSize * 0.25f - (h + s.margin.Vertical()) * 0.5f + s.margin.top; }
                node.box = Rect::FromPosSize({pen + s.margin.left, boxTop}, {w, h});
                if (FlowContainer(it.node)) { float ch = 0; (void)LayoutFlow(it.node, false, ch, measure); } else { LayoutNode(it.node, measure); }
                pen += it.width;
                continue;
            }
            // text: join with the previous fragment of the same node on this line
            const Style& s = node.style;
            const float top = baseline + shift - s.fontSize * kAscent;
            if (perSpace > 0 && it.kind == InlineItem::Kind::Space) { pen += it.width + perSpace; continue; } // (justified: words drawn apart)
            if (!node.fragments.empty() && std::fabs(node.fragments.back().rect.min.y - top) < 0.01f && std::fabs(node.fragments.back().rect.max.x - pen) < 0.01f) {
                node.fragments.back().text += it.text, node.fragments.back().rect.max.x += it.width;
            } else {
                node.fragments.push_back({it.text, Rect::FromPosSize({pen, top}, {it.width, s.fontSize})});
            }
            pen += it.width;
        }
        for (const auto& [k, startX] : openAt) { // boxes continuing on the next line: this line's piece
            const Style& s = m_nodes[k].style;
            const float sh = shiftOf(k);
            m_nodes[k].fragments.push_back({{}, Rect{{startX, baseline + sh - s.fontSize * kAscent - s.padding.top - s.border.top}, {pen, baseline + sh + s.fontSize * kDescent + s.padding.bottom + s.border.bottom}}});
        }
        lineTop += lineHeight;
        if (le >= items.size()) { break; }
    }
    // text nodes and inline elements: their box = the union of their fragments (hit tests, scrolling)
    std::function<void(NodeId)> unite = [&](NodeId k) {
        Node& node = m_nodes[k];
        if (node.tag == "#text" || (node.style.display == Display::Inline && node.style.inlineLevel)) {
            Rect u{{1e9f, 1e9f}, {-1e9f, -1e9f}};
            for (const auto& f : node.fragments) { u.min.x = std::min(u.min.x, f.rect.min.x), u.min.y = std::min(u.min.y, f.rect.min.y), u.max.x = std::max(u.max.x, f.rect.max.x), u.max.y = std::max(u.max.y, f.rect.max.y); }
            for (NodeId c : node.children) {
                unite(c);
                const Rect& cb = m_nodes[c].box;
                if (cb.max.x > cb.min.x) { u.min.x = std::min(u.min.x, cb.min.x), u.min.y = std::min(u.min.y, cb.min.y), u.max.x = std::max(u.max.x, cb.max.x), u.max.y = std::max(u.max.y, cb.max.y); }
            }
            node.box = u.max.x >= u.min.x ? u : Rect::FromPosSize({x, y}, {0, 0});
        }
    };
    for (NodeId k : run) { unite(k); }
    return lineTop - y;
}

void Document::LayoutAbsolute(NodeId id, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    std::vector<NodeId> absolute;
    if (!m_standards) { // (no doctype: the parent is the containing block, as before)
        for (NodeId c : n.children) {
            const Style& cs = m_nodes[c].style;
            if (cs.display != Display::None && cs.position == Position::Absolute) { absolute.push_back(c); }
        }
    } else if (id == 0 || st.position != Position::Static) { // standards mode: the nearest positioned ancestor (or the root) places them
        std::vector<NodeId> stack(n.children.rbegin(), n.children.rend());
        while (!stack.empty()) {
            const NodeId c = stack.back();
            stack.pop_back();
            const Style& cs = m_nodes[c].style;
            if (cs.display == Display::None) { continue; }
            if (cs.position == Position::Absolute) { absolute.push_back(c); continue; }
            if (cs.position == Position::Relative) { continue; } // (its own containing block)
            for (auto it = m_nodes[c].children.rbegin(); it != m_nodes[c].children.rend(); ++it) { stack.push_back(*it); }
        }
    }
    // Absolutely positioned children: relative to this node's padding box; left+right (or top+bottom) stretch,
    // otherwise width/height or the content size.
    const Rect pad{{n.box.min.x + st.border.left, n.box.min.y + st.border.top}, {n.box.max.x - st.border.right, n.box.max.y - st.border.bottom}};
    const Vec2 padSize{std::max(0.0f, pad.max.x - pad.min.x), std::max(0.0f, pad.max.y - pad.min.y)};
    for (NodeId a : absolute) {
        Node& c = m_nodes[a];
        const Style& cs = c.style;
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        const Vec2 content = ContentSize(a, cs.width.IsAuto() ? padSize.x : cs.width.Resolve(padSize.x, padSize.x, env), measure);
        auto axis = [](const Length& lo, const Length& hi, const Length& size, float avail, float contentSize, float marginLo, float marginHi,
                       const CssEnv& env, float staticStart, float& start, float& extent) {
            const bool hasLo = !lo.IsAuto(), hasHi = !hi.IsAuto();
            extent = !size.IsAuto() ? size.Resolve(avail, contentSize, env)
                     : hasLo && hasHi ? avail - lo.Resolve(avail, 0, env) - hi.Resolve(avail, 0, env) - marginLo - marginHi
                                      : contentSize;
            extent = std::max(extent, 0.0f);
            start = hasLo ? lo.Resolve(avail, 0, env) + marginLo : hasHi ? avail - hi.Resolve(avail, 0, env) - marginHi - extent
                    : (staticStart > -1e8f ? staticStart : 0.0f) + marginLo;
        };
        float x = 0, y = 0, w = 0, h = 0;
        const bool hasStatic = m_standards && c.staticPos.x > -1e8f;
        axis(cs.left, cs.right, cs.width, padSize.x, content.x, cs.margin.left, cs.margin.right, env, hasStatic ? c.staticPos.x - pad.min.x : -1e9f, x, w);
        axis(cs.top, cs.bottom, cs.height, padSize.y, content.y, cs.margin.top, cs.margin.bottom, env, hasStatic ? c.staticPos.y - pad.min.y : -1e9f, y, h);
        if (cs.aspectRatio > 0 && cs.height.IsAuto() && (cs.top.IsAuto() || cs.bottom.IsAuto())) { h = w / cs.aspectRatio; }
        w = Clamp(w, cs.minWidth, cs.maxWidth, padSize.x, env), h = Clamp(h, cs.minHeight, cs.maxHeight, padSize.y, env);
        c.box = Rect::FromPosSize({pad.min.x + x, pad.min.y + y}, {w, h});
        LayoutNode(a, measure);
    }
}

void Document::LayoutNode(NodeId id, const TextMeasure& measure) {
    if (Orthogonal(id)) { // lay out in the sideways box (same centre, axes swapped), keep the physical box
        Node& n = m_nodes[id];
        const Rect physical = n.box;
        const Vec2 ctr{(physical.min.x + physical.max.x) * 0.5f, (physical.min.y + physical.max.y) * 0.5f};
        const Vec2 half{(physical.max.y - physical.min.y) * 0.5f, (physical.max.x - physical.min.x) * 0.5f};
        const NodeId saved = m_orthoBusy;
        m_orthoBusy = id;
        SwapAxes(id);
        n.box = {{ctr.x - half.x, ctr.y - half.y}, {ctr.x + half.x, ctr.y + half.y}};
        LayoutNode(id, measure);
        m_orthoBusy = saved;
        SwapAxes(id);
        m_nodes[id].box = physical, m_nodes[id].vertical = true;
        return;
    }
    m_nodes[id].vertical = false;
    if (FlowContainer(id)) { float ch = 0; (void)LayoutFlow(id, false, ch, measure, false); return; } // (standards mode: normal flow)
    if (m_standards && m_nodes[id].style.display == Display::Table) { // (the box is given: columns fill its width)
        (void)LayoutTable(id, m_nodes[id].box.max.x - m_nodes[id].box.min.x, measure);
        LayoutAbsolute(id, measure);
        return;
    }
    Node& n = m_nodes[id];
    const Style& st = n.style;
    const Rect content{{n.box.min.x + st.border.left + st.padding.left, n.box.min.y + st.border.top + st.padding.top},
                       {n.box.max.x - st.border.right - st.padding.right, n.box.max.y - st.border.bottom - st.padding.bottom}};
    const Vec2 inner{std::max(0.0f, content.max.x - content.min.x), std::max(0.0f, content.max.y - content.min.y)};
    n.lines = n.text.empty() || TextInChild(n) ? std::vector<std::string>{} : WrapText(st, n.text, inner.x, measure);
    if (st.ellipsis && st.overflow != Overflow::Visible) { // cut lines that do not fit with "..."
        for (std::string& line : n.lines) {
            if (TextWidth(st, line, measure) <= inner.x + 0.01f) { continue; }
            while (!line.empty() && TextWidth(st, line + "...", measure) > inner.x + 0.01f) {
                std::size_t last = 0;
                for (std::size_t c = 0; c < line.size(); c = NextCodepoint(line, c)) { last = c; }
                line.erase(last);
            }
            line += "...";
        }
    }
    const float textHeight = float(n.lines.size()) * LineHeight(st);

    std::vector<NodeId> kids;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None || cs.position == Position::Absolute || BlankText(m_nodes[c])) { continue; } // (whitespace-only text: no flex item)
        kids.push_back(c);
    }
    LayoutAbsolute(id, measure);
    if (kids.empty()) { return; }
    const bool row = st.direction == Direction::Row;
    std::stable_sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.order < m_nodes[b].style.order; });
    Justify justify = st.justify;
    if (st.reverse != (row && st.rtl)) { // *-reverse (and rtl rows): items run from the end
        std::reverse(kids.begin(), kids.end());
        justify = justify == Justify::Start ? Justify::End : justify == Justify::End ? Justify::Start : justify;
    }
    const float mainGap = row ? st.columnGap : st.rowGap, crossGap = row ? st.rowGap : st.columnGap;
    const float mainSize = row ? inner.x : std::max(0.0f, inner.y - textHeight);
    const float crossTotal = row ? inner.y - textHeight : inner.x;
    // One flex line: sizes along the main axis, then cross sizes and positions inside [crossOffset, + crossSize).
    auto layoutLine = [&](const std::vector<NodeId>& kids, float crossOffset, float crossSize) {
        struct Item {
            float base, size, cross, marginMain, marginCross0, marginCross1, marginMain0;
        };
        std::vector<Item> items(kids.size());
        float used = mainGap * float(kids.size() - 1);
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Style& cs = m_nodes[kids[k]].style;
            Item& it = items[k];
            it.marginMain0 = row ? cs.margin.left : cs.margin.top;
            it.marginMain = row ? cs.margin.Horizontal() : cs.margin.Vertical();
            it.marginCross0 = row ? cs.margin.top : cs.margin.left;
            it.marginCross1 = row ? cs.margin.bottom : cs.margin.right;
            const Length& mainLen = row ? cs.width : cs.height;
            const float crossAvail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            // flex basis: flex-basis, else width/height, else the content (in a column the width is known: wrap to it)
            float base = -1;
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            if (!cs.flexBasis.IsAuto()) { base = cs.flexBasis.Resolve(mainSize, -1, env); }
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1, env); }
            if (base < 0 && cs.aspectRatio > 0) { // the cross side is known: the main side follows
                const Length& crossLen = row ? cs.height : cs.width;
                const float cross = !crossLen.IsAuto() ? crossLen.Resolve(crossSize, crossAvail, env) : row ? -1.0f : crossAvail;
                if (cross >= 0) { base = row ? cross * cs.aspectRatio : cross / cs.aspectRatio; }
            }
            if (base < 0) {
                const Vec2 c = ContentSize(kids[k], row ? -1.0f : (cs.width.IsAuto() ? crossAvail : cs.width.Resolve(inner.x, crossAvail, env)), measure);
                base = row ? c.x : c.y;
            }
            it.base = base;
            used += base + it.marginMain;
        }
        // Resolve flexible lengths (CSS Flexbox 9.7, simplified): distribute the free space by grow (or shrink * base),
        // freeze items that hit their min/max, and redistribute what is left among the others.
        {
            std::vector<bool> frozen(kids.size(), false);
            for (std::size_t k = 0; k < kids.size(); ++k) { items[k].size = items[k].base; }
            const bool growing = mainSize - used > 0; // used = bases + margins + gaps
            for (int pass = 0; pass < int(kids.size()) + 1; ++pass) {
                float occupied = mainGap * float(kids.size() - 1), weight = 0;
                for (std::size_t k = 0; k < kids.size(); ++k) {
                    const Style& cs = m_nodes[kids[k]].style;
                    occupied += items[k].marginMain + (frozen[k] ? items[k].size : items[k].base);
                    if (!frozen[k]) { weight += growing ? cs.grow : cs.shrink * items[k].base; }
                }
                const float space = mainSize - occupied;
                bool clamped = false;
                for (std::size_t k = 0; k < kids.size(); ++k) {
                    if (frozen[k]) { continue; }
                    const Style& cs = m_nodes[kids[k]].style;
                    const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
                    const float share = weight > 0 ? (growing ? cs.grow : cs.shrink * items[k].base) / weight : 0.0f;
                    const float target = items[k].base + ((growing ? space > 0 : space < 0) ? space * share : 0.0f);
                    float limited = Clamp(target, row ? cs.minWidth : cs.minHeight, row ? cs.maxWidth : cs.maxHeight, mainSize, env);
                    if (!growing && (row ? cs.minWidth : cs.minHeight).IsAuto() && cs.overflow == Overflow::Visible) {
                        // CSS automatic minimum size: a flex item does not shrink below its content (or its specified
                        // size, if smaller) - lists overflow (and scroll) instead of squashing their rows.
                        const Vec2 content = ContentSize(kids[k], row ? -1.0f : crossSize, measure);
                        const Length& specified = row ? cs.width : cs.height;
                        float autoMin = row ? content.x : content.y;
                        if (!specified.IsAuto()) { autoMin = std::min(autoMin, specified.Resolve(mainSize, autoMin, env)); }
                        if (limited < autoMin) { limited = autoMin; }
                    }
                    items[k].size = limited;
                    if (std::fabs(limited - target) > 0.001f) { frozen[k] = true, clamped = true; }
                }
                if (!clamped) { break; }
            }
        }
        // cross sizes
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Style& cs = m_nodes[kids[k]].style;
            Item& it = items[k];
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            const Length& crossLen = row ? cs.height : cs.width;
            Align align = cs.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : cs.alignSelf;
            if (cs.marginAuto & (row ? 5 : 10)) { align = Align::Center; } // (a cross-axis auto margin: no stretching)
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            if (!crossLen.IsAuto()) { it.cross = crossLen.Resolve(crossSize, avail, env); }
            else if (cs.aspectRatio > 0 && row) { it.cross = it.size / cs.aspectRatio; } // (a column item's width is known first)
            else if (align == Align::Stretch) { it.cross = avail; }
            else {
                const Vec2 c = ContentSize(kids[k], row ? it.size : avail, measure);
                it.cross = std::min(row ? c.y : c.x, row ? 1e9f : avail);
            }
            it.cross = Clamp(it.cross, row ? cs.minHeight : cs.minWidth, row ? cs.maxHeight : cs.maxWidth, crossSize, env);
        }
        // main-axis placement
        float total = mainGap * float(kids.size() - 1);
        for (const Item& it : items) { total += it.size + it.marginMain; }
        const float leftover = mainSize - total;
        float pos = 0, between = mainGap;
        const float count = float(kids.size());
        // auto margins on the main axis take the free space first (CSS Flexbox 8.1); then justify-content has none left
        const std::uint8_t startBit = row ? 8 : 1, endBit = row ? 2 : 4;
        int autos = 0;
        for (NodeId k : kids) { const std::uint8_t a = m_nodes[k].style.marginAuto; autos += (a & startBit) ? 1 : 0, autos += (a & endBit) ? 1 : 0; }
        const float perAuto = autos > 0 && leftover > 0 ? leftover / float(autos) : 0.0f;
        if (perAuto > 0) {} else switch (justify) {
            case Justify::Start: break;
            case Justify::Center: pos = leftover * 0.5f; break;
            case Justify::End: pos = leftover; break;
            case Justify::SpaceBetween: if (kids.size() > 1 && leftover > 0) { between += leftover / (count - 1); } else if (leftover > 0) { pos = 0; } break;
            case Justify::SpaceAround: if (leftover > 0) { pos = leftover / count * 0.5f, between += leftover / count; } break;
            case Justify::SpaceEvenly: if (leftover > 0) { pos = leftover / (count + 1), between += leftover / (count + 1); } break;
        }
        const Vec2 origin{content.min.x + (row ? 0.0f : crossOffset), content.min.y + textHeight + (row ? crossOffset : 0.0f)};
        for (std::size_t k = 0; k < kids.size(); ++k) {
            Node& c = m_nodes[kids[k]];
            const Item& it = items[k];
            Align align = c.style.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : c.style.alignSelf;
            const std::uint8_t crossStart = row ? 1 : 8, crossEnd = row ? 4 : 2, ma = c.style.marginAuto;
            if ((ma & crossStart) && (ma & crossEnd)) { align = Align::Center; } else if (ma & crossStart) { align = Align::End; } else if (ma & crossEnd) { align = Align::Start; } // (auto margins win over align-self)
            const float avail = std::max(0.0f, crossSize - it.marginCross0 - it.marginCross1);
            float crossPos = it.marginCross0;
            if (align == Align::Center) { crossPos += (avail - it.cross) * 0.5f; }
            else if (align == Align::End) { crossPos += avail - it.cross; }
            if (ma & startBit) { pos += perAuto; }
            const float mainPos = pos + it.marginMain0;
            if (row) { c.box = Rect::FromPosSize({origin.x + mainPos, origin.y + crossPos}, {it.size, it.cross}); }
            else { c.box = Rect::FromPosSize({origin.x + crossPos, origin.y + mainPos}, {it.cross, it.size}); }
            pos += it.size + it.marginMain + between + ((ma & endBit) ? perAuto : 0.0f);
            LayoutNode(kids[k], measure);
        }
    };
    if (st.display == Display::Grid) {
        LayoutGrid(id, kids, {{content.min.x, content.min.y + textHeight}, content.max}, std::max(0.0f, inner.y - textHeight), measure);
    } else if (!st.wrap) {
        layoutLine(kids, 0.0f, crossTotal);
    } else {
        // flex-wrap: break before the item that would overflow the main size; each line is as tall (row) or wide
        // (column) as its largest item; lines are gap apart.
        std::vector<std::vector<NodeId>> lines(1);
        float used = 0;
        for (NodeId k : kids) {
            const Style& cs = m_nodes[k].style;
            const Length& mainLen = row ? cs.width : cs.height;
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            float base = !cs.flexBasis.IsAuto() ? cs.flexBasis.Resolve(mainSize, -1, env) : -1;
            if (base < 0 && !mainLen.IsAuto()) { base = mainLen.Resolve(mainSize, -1, env); }
            if (base < 0) {
                const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure);
                base = row ? c.x : c.y;
            }
            base += row ? cs.margin.Horizontal() : cs.margin.Vertical();
            const float need = lines.back().empty() ? base : used + mainGap + base;
            if (!lines.back().empty() && need > mainSize + 0.01f) {
                lines.emplace_back();
                used = base;
            } else {
                used = need;
            }
            lines.back().push_back(k);
        }
        std::vector<float> crosses;
        auto baseOf = [&](NodeId k) { // (as the line breaking above, margins excluded)
            const Style& cs = m_nodes[k].style;
            const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
            float b = !cs.flexBasis.IsAuto() ? cs.flexBasis.Resolve(mainSize, -1, env) : -1;
            if (b < 0 && !(row ? cs.width : cs.height).IsAuto()) { b = (row ? cs.width : cs.height).Resolve(mainSize, -1, env); }
            if (b < 0) { const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure); b = row ? c.x : c.y; }
            return b;
        };
        for (const auto& line : lines) {
            float lineCross = 0;
            float lineUsed = mainGap * float(line.size() - 1), lineGrow = 0;
            for (NodeId k : line) { lineUsed += baseOf(k) + (row ? m_nodes[k].style.margin.Horizontal() : m_nodes[k].style.margin.Vertical()), lineGrow += m_nodes[k].style.grow; }
            for (NodeId k : line) {
                const Style& cs = m_nodes[k].style;
                const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
                const Length& crossLen = row ? cs.height : cs.width;
                float size = !crossLen.IsAuto() ? crossLen.Resolve(crossTotal, 0, env) : -1;
                if (size < 0 && row && cs.aspectRatio > 0) { // aspect-ratio: the height follows the width it grows to on this line
                    float main = baseOf(k);
                    if (lineGrow > 0 && mainSize > lineUsed) { main += (mainSize - lineUsed) * cs.grow / lineGrow; }
                    main = Clamp(main, cs.minWidth, cs.maxWidth, mainSize, env);
                    size = main / cs.aspectRatio;
                }
                if (size < 0) {
                    const Vec2 c = ContentSize(k, row ? -1.0f : crossTotal, measure);
                    size = row ? c.y : c.x;
                }
                lineCross = std::max(lineCross, size + (row ? cs.margin.Vertical() : cs.margin.Horizontal()));
            }
            crosses.push_back(lineCross);
        }
        // align-content: the cross space left over (stretch: shared among the lines)
        float crossUsed = crossGap * float(lines.size() - 1);
        for (float c : crosses) { crossUsed += c; }
        const float spare = crossTotal - crossUsed, count = float(lines.size());
        float offset = 0, between = crossGap;
        if (spare > 0) {
            if (st.alignContentStretch) { for (float& c : crosses) { c += spare / count; } }
            else switch (st.alignContent) {
                case Justify::Start: break;
                case Justify::Center: offset = spare * 0.5f; break;
                case Justify::End: offset = spare; break;
                case Justify::SpaceBetween: if (lines.size() > 1) { between += spare / (count - 1); } break;
                case Justify::SpaceAround: offset = spare / count * 0.5f, between += spare / count; break;
                case Justify::SpaceEvenly: offset = spare / (count + 1), between += spare / (count + 1); break;
            }
        }
        for (std::size_t l = 0; l < lines.size(); ++l) {
            layoutLine(lines[l], offset, crosses[l]);
            offset += crosses[l] + between;
        }
    }
    // Scrolling: the content may be taller than the box; clamp the offset and move the children up by it.
    if (st.overflow == Overflow::Scroll) {
        float bottom = content.min.y;
        for (std::size_t k = 0; k < kids.size(); ++k) {
            const Node& c = m_nodes[kids[k]];
            bottom = std::max(bottom, c.box.max.y + c.style.margin.bottom);
        }
        Node& self = m_nodes[id];
        self.scrollMax = std::max(0.0f, bottom - content.max.y);
        self.scrollY = std::clamp(self.scrollY, 0.0f, self.scrollMax);
        if (self.scrollY > 0) {
            for (NodeId c : kids) { Translate(c, {0, -self.scrollY}); }
        }
    }
}

void Document::Translate(NodeId id, Vec2 by) {
    Node& n = m_nodes[id];
    n.box.min = n.box.min + by, n.box.max = n.box.max + by;
    for (Node::Fragment& f : n.fragments) { f.rect.min = f.rect.min + by, f.rect.max = f.rect.max + by; }
    for (NodeId c : n.children) { Translate(c, by); }
}

void Document::Layout(Vec2 viewport, const TextMeasure& measure) {
    m_viewport = viewport;
    if (m_standards) { // an element's own text set by the game replaces its text children (textContent): the markup's
                       // "<span id=status>not connected</span>" plus status.text = "..." drew both
        // The text goes into one text child (made once if there is none), so an inline element's text flows with
        // the line like markup text does (a <span> the game filled in a block of text was laid out empty).
        std::vector<NodeId> needText;
        for (std::size_t i = 0; i < m_nodes.size(); ++i) {
            Node& n = m_nodes[i];
            if (n.text.empty() || n.tag == "#text" || n.edit || n.pseudo != 0) { continue; }
            bool placed = false;
            for (NodeId k : n.children) {
                Node& c = m_nodes[k];
                if (c.tag != "#text") { continue; }
                if (!placed) { if (c.text != n.text) { c.text = n.text; } placed = true; }
                else if (!c.text.empty()) { c.text.clear(); }
            }
            if (!placed) { needText.push_back(NodeId(i)); }
        }
        for (NodeId id : needText) { const std::string text = m_nodes[id].text; Add(id, "#text", text); }
        if (!needText.empty()) { InvalidateStyles(); }
    }
    ComputeStyles();
    m_canvasBackground = Color{0, 0, 0, 0};
    if (m_standards && m_nodes[0].tag != "html") { // the canvas takes the html (else body) background (CSS 2 14.2): a body
                                                   // shorter than the window no longer leaves a band of the clear colour
        auto childTag = [&](NodeId parent, std::string_view tag) -> int {
            for (NodeId k : m_nodes[parent].children) { if (m_nodes[k].tag == tag) { return int(k); } }
            return -1;
        };
        const int html = childTag(0, "html");
        const int body = html >= 0 ? childTag(NodeId(html), "body") : -1;
        if (html >= 0 && m_nodes[0].style.background.a <= 0.0f) {
            const Color& hb = m_nodes[std::size_t(html)].style.background;
            const Color canvas = hb.a > 0.0f ? hb : body >= 0 ? m_nodes[std::size_t(body)].style.background : Color{0, 0, 0, 0};
            if (canvas.a > 0.0f) { m_canvasBackground = canvas; }
        }
    }
    m_measure = measure;
    // A static page keeps last frame's boxes (a restyle always lays out again: no need to hash then)
    if (m_layoutValid && m_layoutGeneration == m_styleGeneration && LayoutInputs(viewport, measure) == m_layoutInputs) { return; }
    LayoutAll(viewport, measure);
    m_layoutInputs = LayoutInputs(viewport, measure), m_layoutValid = true, m_layoutGeneration = m_styleGeneration; // (after: layout's own clamping counts)
}

void Document::LayoutAll(Vec2 viewport, const TextMeasure& measure) {
    Node& root = m_nodes[0];
    root.box = Rect::FromPosSize({0, 0}, viewport);
    if (root.style.display != Display::None) { LayoutNode(0, measure); }
    if (!m_containerSizes.empty()) { // @container queries read last layout's sizes: once more if one changed
        bool moved = false;
        for (const auto& [c, size] : m_containerSizes) {
            const Node& cn = m_nodes[c];
            const float w = std::max(0.0f, cn.box.max.x - cn.box.min.x - cn.style.padding.Horizontal() - cn.style.border.Horizontal());
            const float h = cn.style.containerType == 2 ? std::max(0.0f, cn.box.max.y - cn.box.min.y - cn.style.padding.Vertical() - cn.style.border.Vertical()) : 0.0f;
            moved = moved || std::fabs(w - size.x) > 0.01f || std::fabs(h - size.y) > 0.01f;
        }
        if (moved) {
            InvalidateStyles();
            ComputeStyles();
            m_nodes[0].box = Rect::FromPosSize({0, 0}, viewport);
            if (m_nodes[0].style.display != Display::None) { LayoutNode(0, measure); }
        }
    }
    // position: relative: laid out where it would be, then moved with its subtree (left over right, top over bottom)
    for (std::size_t i = 1; i < m_nodes.size(); ++i) {
        const Node& n = m_nodes[i];
        if (n.style.position != Position::Relative || n.parent == kNoNode) { continue; }
        const Style& st = n.style;
        const Node& pn = m_nodes[n.parent];
        const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
        const float cbw = std::max(0.0f, pn.box.max.x - pn.box.min.x - pn.style.padding.Horizontal() - pn.style.border.Horizontal()), cbh = HeightBase(NodeId(i));
        const float dx = !st.left.IsAuto() ? st.left.Resolve(cbw, 0, env) : !st.right.IsAuto() ? -st.right.Resolve(cbw, 0, env) : 0.0f;
        const float dy = !st.top.IsAuto() ? st.top.Resolve(cbh, 0, env) : !st.bottom.IsAuto() ? -st.bottom.Resolve(cbh, 0, env) : 0.0f;
        if (dx != 0 || dy != 0) { Translate(NodeId(i), {dx, dy}); }
    }
    // Fields scroll sideways to keep the caret in view.
    for (Node& n : m_nodes) {
        if (!n.edit || n.edit->multiline) { continue; }
        const Style& st = n.style;
        const float inner = n.box.max.x - n.box.min.x - st.padding.Horizontal() - st.border.Horizontal();
        const std::string& t = n.edit->Text();
        const std::size_t caret = n.edit->Caret();
        float caretX = n.edit->password ? measure.Width(std::string(t.substr(0, caret).size() == 0 ? 0 : [&] {
            std::size_t c = 0;
            for (std::size_t i = 0; i < caret; ++i) { c += (static_cast<unsigned char>(t[i]) & 0xC0) != 0x80; }
            return c;
        }(), '*'), st.fontSize) : measure.Width(std::string_view(t).substr(0, caret), st.fontSize);
        if (caretX - n.scrollX > inner - 2) { n.scrollX = caretX - inner + 2; }
        if (caretX - n.scrollX < 0) { n.scrollX = caretX; }
        const float total = n.edit->password ? caretX : measure.Width(t, st.fontSize);
        n.scrollX = std::clamp(n.scrollX, 0.0f, std::max(0.0f, total - inner + 2));
    }
}

