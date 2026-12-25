// Document: CSS 2 automatic table layout (included by Document.cpp: one translation unit).
// Not a header: it shares Document.cpp's includes and anonymous namespace helpers.
// ------------------------------------------------------------------------------------------------- tables
// CSS 2 17.5 automatic table layout, separated borders: columns get their cells' min-content / max-content widths
// (spanning cells spread the rest evenly), the table is shrink-to-fit (or its width), extra space goes to the columns
// in proportion to their max-content widths; rows are as tall as their tallest cell, cells are stretched to the row
// and their content placed by vertical-align. Row groups: thead first, tfoot last. Captions above the rows.

struct Document::TableGrid {
    struct Cell { NodeId node; int row, col, span; };
    std::vector<NodeId> rows, captions;
    std::vector<Cell> cells;
    int cols = 0;
};

void Document::BuildTable(NodeId id, TableGrid& g) const {
    std::vector<NodeId> head, body, foot;
    for (NodeId c : m_nodes[id].children) {
        const Node& k = m_nodes[c];
        if (k.style.display == Display::None || k.tag == "#text") { continue; }
        if (k.tag == "caption") { g.captions.push_back(c); continue; }
        if (k.style.display == Display::TableRowGroup) {
            auto& into = k.tag == "thead" ? head : k.tag == "tfoot" ? foot : body;
            for (NodeId r : k.children) { if (m_nodes[r].style.display == Display::TableRow) { into.push_back(r); } }
        } else if (k.style.display == Display::TableRow) {
            body.push_back(c);
        }
    }
    for (auto* part : {&head, &body, &foot}) { g.rows.insert(g.rows.end(), part->begin(), part->end()); }
    for (std::size_t r = 0; r < g.rows.size(); ++r) {
        int col = 0;
        for (NodeId c : m_nodes[g.rows[r]].children) {
            const Node& cell = m_nodes[c];
            if (cell.style.display == Display::None || cell.tag == "#text") { continue; }
            int span = 1;
            for (const auto& [name, value] : cell.attributes) { if (name == "colspan") { span = std::clamp(std::atoi(value.c_str()), 1, 64); } }
            g.cells.push_back({c, int(r), col, span});
            col += span;
        }
        g.cols = std::max(g.cols, col);
    }
}

std::vector<float> Document::TableColumns(NodeId id, const TableGrid& g, float available, bool fixedWidth, float& tableWidth, const TextMeasure& measure) {
    const Style& st = m_nodes[id].style;
    const float sx = st.borderSpacingX, frame = st.padding.Horizontal() + st.border.Horizontal();
    const int n = std::max(g.cols, 1);
    std::vector<float> mn(std::size_t(n), 0.0f), mx(std::size_t(n), 0.0f);
    auto cellWidths = [&](NodeId c, float& lo, float& hi) {
        const Style& cs = m_nodes[c].style;
        lo = FlowIntrinsicWidth(c, false, measure), hi = std::max(lo, FlowIntrinsicWidth(c, true, measure));
        const float fixed = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
        if (fixed >= 0) { lo = std::max(lo, fixed), hi = std::max(lo, fixed); }
    };
    for (const auto& cell : g.cells) {
        if (cell.span != 1) { continue; }
        float lo, hi;
        cellWidths(cell.node, lo, hi);
        mn[std::size_t(cell.col)] = std::max(mn[std::size_t(cell.col)], lo), mx[std::size_t(cell.col)] = std::max(mx[std::size_t(cell.col)], hi);
    }
    for (const auto& cell : g.cells) { // spanning cells: what their columns lack, shared evenly
        if (cell.span == 1) { continue; }
        float lo, hi, haveLo = sx * float(cell.span - 1), haveHi = haveLo;
        cellWidths(cell.node, lo, hi);
        const int end = std::min(cell.col + cell.span, n);
        for (int k = cell.col; k < end; ++k) { haveLo += mn[std::size_t(k)], haveHi += mx[std::size_t(k)]; }
        for (int k = cell.col; k < end; ++k) {
            if (lo > haveLo) { mn[std::size_t(k)] += (lo - haveLo) / float(end - cell.col); }
            if (hi > haveHi) { mx[std::size_t(k)] += (hi - haveHi) / float(end - cell.col); }
            mx[std::size_t(k)] = std::max(mx[std::size_t(k)], mn[std::size_t(k)]);
        }
    }
    float sumMin = sx * float(n + 1), sumMax = sumMin;
    for (int k = 0; k < n; ++k) { sumMin += mn[std::size_t(k)], sumMax += mx[std::size_t(k)]; }
    for (NodeId cap : g.captions) { sumMin = std::max(sumMin, FlowIntrinsicWidth(cap, false, measure)); }
    const float content = fixedWidth ? std::max(available, sumMin) : std::max(sumMin, std::min(sumMax, available < 0 ? sumMax : available));
    tableWidth = content + frame;
    const float space = content - sx * float(n + 1), minCols = sumMin - sx * float(n + 1), maxCols = sumMax - sx * float(n + 1);
    std::vector<float> w(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k) {
        const std::size_t i = std::size_t(k);
        if (space >= maxCols) { w[i] = mx[i] + (space - maxCols) * (maxCols > 0 ? mx[i] / maxCols : 1.0f / float(n)); }
        else if (maxCols > minCols) { w[i] = mn[i] + (mx[i] - mn[i]) * std::max(0.0f, (space - minCols) / (maxCols - minCols)); }
        else { w[i] = mn[i]; }
    }
    return w;
}

float Document::TableIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure) {
    TableGrid g;
    BuildTable(id, g);
    float width = 0;
    (void)TableColumns(id, g, maxContent ? -1.0f : 0.0f, false, width, measure);
    return width;
}

float Document::LayoutTable(NodeId id, float width, const TextMeasure& measure) {
    TableGrid g;
    BuildTable(id, g);
    Node& t = m_nodes[id];
    t.lines.clear(), t.fragments.clear();
    const Style& st = t.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal();
    float tableWidth = 0;
    const std::vector<float> cols = TableColumns(id, g, std::max(0.0f, width - frame), true, tableWidth, measure);
    const float x0 = t.box.min.x + st.border.left + st.padding.left, y0 = t.box.min.y + st.border.top + st.padding.top;
    const float contentW = std::max(0.0f, width - frame), sx = st.borderSpacingX, sy = st.borderSpacingY;
    float y = y0;
    for (NodeId cap : g.captions) {
        m_nodes[cap].box = Rect::FromPosSize({x0, y}, {contentW, 0});
        float ch = 0;
        (void)LayoutFlow(cap, false, ch, measure, true, true);
        y = m_nodes[cap].box.max.y;
    }
    y += sy;
    std::vector<float> colX(cols.size() + 1, x0 + sx);
    for (std::size_t k = 0; k < cols.size(); ++k) { colX[k + 1] = colX[k] + cols[k] + sx; }
    for (std::size_t r = 0; r < g.rows.size(); ++r) {
        const Style& rs = m_nodes[g.rows[r]].style;
        float rowH = Fixed(rs.height, CssEnv{rs.fontSize, m_rootFontSize, m_viewport});
        rowH = std::max(rowH, 0.0f);
        std::vector<std::pair<NodeId, float>> placed; // cell, its content height
        for (const auto& cell : g.cells) {
            if (cell.row != int(r)) { continue; }
            const std::size_t c0 = std::size_t(std::min(cell.col, int(cols.size()))), c1 = std::size_t(std::min(cell.col + cell.span, int(cols.size())));
            const float cw = std::max(0.0f, colX[c1] - colX[c0] - sx);
            m_nodes[cell.node].box = Rect::FromPosSize({colX[c0], y}, {cw, 0});
            float ch = 0;
            (void)LayoutFlow(cell.node, false, ch, measure, true, true);
            const float h = m_nodes[cell.node].box.max.y - m_nodes[cell.node].box.min.y;
            rowH = std::max(rowH, h);
            placed.push_back({cell.node, h});
        }
        for (const auto& [c, h] : placed) { // stretched to the row; the content placed by vertical-align
            Node& cell = m_nodes[c];
            cell.box.max.y = y + rowH;
            const VerticalAlign va = cell.style.verticalAlign;
            const float off = va == VerticalAlign::Middle ? (rowH - h) * 0.5f : va == VerticalAlign::Bottom ? rowH - h : 0.0f;
            if (off > 0.01f) { for (NodeId k : cell.children) { Translate(k, {0, off}); } }
        }
        m_nodes[g.rows[r]].box = Rect::FromPosSize({x0 + sx, y}, {std::max(0.0f, contentW - 2 * sx), rowH});
        y += rowH + sy;
    }
    for (NodeId c : t.children) { // row groups: the union of their rows
        Node& k = m_nodes[c];
        if (k.style.display != Display::TableRowGroup) { continue; }
        Rect u{{1e9f, 1e9f}, {-1e9f, -1e9f}};
        for (NodeId r : k.children) { const Rect& b = m_nodes[r].box; u.min.x = std::min(u.min.x, b.min.x), u.min.y = std::min(u.min.y, b.min.y), u.max.x = std::max(u.max.x, b.max.x), u.max.y = std::max(u.max.y, b.max.y); }
        k.box = u.max.x >= u.min.x ? u : Rect::FromPosSize({x0, y0}, {0, 0});
    }
    const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
    float h = y - y0 + st.padding.Vertical() + st.border.Vertical();
    if (!st.height.IsAuto()) { h = std::max(h, st.height.Resolve(0, 0, env)); }
    return h;
}
bool Document::CollapsesTop(NodeId c) const { // its top margin can merge with its first child's
    const Style& s = m_nodes[c].style;
    return c != 0 && (s.display == Display::Block || s.display == Display::ListItem) && !s.inlineLevel && s.overflow == Overflow::Visible &&
           s.border.top == 0 && s.padding.top == 0;
}
bool Document::CollapsesBottom(NodeId c) const {
    const Style& s = m_nodes[c].style;
    return c != 0 && (s.display == Display::Block || s.display == Display::ListItem) && !s.inlineLevel && s.overflow == Overflow::Visible &&
           s.border.bottom == 0 && s.padding.bottom == 0 && s.height.IsAuto() && s.minHeight.IsAuto();
}
Document::Strut Document::TopStrut(NodeId c) const {
    Strut s;
    s.Add(m_nodes[c].style.margin.top);
    if (FlowContainer(c) && CollapsesTop(c)) {
        for (NodeId k : m_nodes[c].children) {
            if (!InFlow(k) || BlankText(m_nodes[k])) { continue; }
            if (BlockLevel(k)) {
                const Strut inner = TopStrut(k);
                s.pos = std::max(s.pos, inner.pos), s.neg = std::min(s.neg, inner.neg);
            }
            break; // (the first in-flow child decides: inline content stops the collapsing)
        }
    }
    return s;
}

/// Lays out a block container's children inside its box (min, width set). `topAbsorbed`: its first block child's top
/// margin already merged into this box's (the parent applied it). `contentHeight` out. With sizeSelf the box's height
/// is set (auto: the content); returns the margin left below the last child when it collapses through the bottom.
std::pair<float, float> Document::FloatBand(float top, float bottom, float x0, float x1) const {
    float l = x0, r = x1;
    if (m_floats) {
        for (const FloatBox& f : *m_floats) {
            if (f.rect.min.y >= bottom || f.rect.max.y <= top) { continue; }
            if (f.left) { l = std::max(l, f.rect.max.x); } else { r = std::min(r, f.rect.min.x); }
        }
    }
    return {l, r};
}

/// The height percentages of node id's height resolve against (normal flow): the parent's content height when it is
/// definite (a length, a percentage of a definite height, the root / viewport), else -1 (the percentage acts as auto).
