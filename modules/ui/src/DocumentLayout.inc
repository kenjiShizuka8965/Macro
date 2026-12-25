// Document: layout and normal flow (included by Document.cpp).
// Not a header: it shares Document.cpp's includes and anonymous namespace helpers.
// ------------------------------------------------------------------------------------------------- layout

namespace {

bool BlankText(const Node& n) {
    if (n.tag != "#text") { return false; }
    if (n.style.whiteSpace == WhiteSpace::Pre || n.style.whiteSpace == WhiteSpace::PreWrap) { return n.text.empty(); }
    for (char c : n.text) { if (c != ' ' && c != '\n' && c != '\t' && c != '\r') { return false; } }
    return true;
}
constexpr float kAscent = 0.8f, kDescent = 0.2f; ///< of the font size: the em box around the baseline (TextMeasure has no metrics)

std::size_t NextCodepoint(std::string_view s, std::size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) { ++i; }
    return i;
}

std::string Transformed(std::string_view text, TextTransform t) {
    std::string out(text);
    bool wordStart = true;
    for (char& c : out) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (t == TextTransform::Upper || (t == TextTransform::Capitalize && wordStart && letter)) { if (c >= 'a' && c <= 'z') { c = char(c - 32); } }
        else if (t == TextTransform::Lower) { if (c >= 'A' && c <= 'Z') { c = char(c + 32); } }
        wordStart = c == ' ' || c == '\n' || c == '-';
    }
    return out;
}

/// Lines of `text` at most maxWidth wide (< 0: no limit). Newlines always break. Collapsing modes squeeze runs of
/// spaces to one; pre modes keep them; breakWords splits a word wider than the line; indent shortens the first line.
/// A word (text between spaces) cut where UAX #14 allows a line to break inside it: after hyphens, between CJK
/// characters (not before 。or after「), around dashes... Plain ASCII words without '-' or '/' stay whole (fast path).
std::vector<std::string_view> BreakPieces(std::string_view word) {
    bool simple = true;
    for (char c : word) { if (static_cast<unsigned char>(c) >= 0x80 || c == '-' || c == '/' || c == '?' || c == '!') { simple = false; break; } }
    if (simple || word.size() < 2) { return {word}; }
    std::vector<text::LineBreak> breaks;
    text::FindLineBreaks(word, breaks);
    std::vector<std::string_view> pieces;
    std::size_t from = 0;
    for (const text::LineBreak& b : breaks) {
        if (b.offset <= from || b.offset >= word.size()) { continue; }
        pieces.push_back(word.substr(from, b.offset - from));
        from = b.offset;
    }
    pieces.push_back(word.substr(from));
    return pieces;
}

std::vector<std::string> Wrap(std::string_view text, float maxWidth, const std::function<float(std::string_view)>& width, WhiteSpace ws, bool breakWords, float indent) {
    const bool collapse = ws == WhiteSpace::Normal || ws == WhiteSpace::NoWrap || ws == WhiteSpace::PreLine;
    if (ws == WhiteSpace::NoWrap || ws == WhiteSpace::Pre) { maxWidth = -1; }
    std::vector<std::string> lines;
    std::size_t start = 0;
    auto avail = [&] { return maxWidth - (lines.empty() ? indent : 0.0f); };
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::string_view para = text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        std::string line;
        std::size_t i = 0;
        while (i < para.size()) {
            std::size_t j = i;
            while (j < para.size() && para[j] == ' ') { ++j; }
            const std::string_view spaces = para.substr(i, j - i);
            std::size_t k = j;
            while (k < para.size() && para[k] != ' ') { ++k; }
            const std::string_view word = para.substr(j, k - j);
            if (word.empty() && collapse) { break; } // trailing spaces
            const std::vector<std::string_view> pieces = maxWidth > 0 ? BreakPieces(word) : std::vector<std::string_view>{word};
            for (std::size_t q = 0; q < pieces.size(); ++q) {
                const std::string sep = q > 0 ? std::string() : collapse ? (line.empty() || spaces.empty() ? std::string() : std::string(" ")) : std::string(spaces);
                std::string candidate = line + sep + std::string(pieces[q]);
                if (!line.empty() && maxWidth > 0 && width(candidate) > avail() + 0.01f) {
                    lines.push_back(std::move(line));
                    line = std::string(pieces[q]);
                } else {
                    line = std::move(candidate);
                }
            }
            while (breakWords && maxWidth > 0 && width(line) > avail() + 0.01f) { // a word longer than the line: split it
                std::size_t cut = NextCodepoint(line, 0);
                for (std::size_t c = cut; c < line.size(); c = NextCodepoint(line, c)) {
                    if (width(std::string_view(line).substr(0, NextCodepoint(line, c))) > avail() + 0.01f) { break; }
                    cut = NextCodepoint(line, c);
                }
                if (cut >= line.size()) { break; }
                lines.push_back(line.substr(0, cut));
                line.erase(0, cut);
            }
            i = k;
        }
        lines.push_back(std::move(line));
        if (nl == std::string_view::npos) { break; }
        start = nl + 1;
    }
    return lines;
}

float Clamp(float v, const Length& mn, const Length& mx, float parent, const CssEnv& env) {
    if (!mx.IsAuto()) { v = std::min(v, mx.Resolve(parent, v, env)); }
    if (!mn.IsAuto()) { v = std::max(v, mn.Resolve(parent, v, env)); }
    return std::max(v, 0.0f);
}

/// The fixed (px-like) size of a length: px, em, rem, vw / vh / vmin / vmax and calc() without a percent; -1 when
/// the length depends on the container (auto / percent / calc with %).
float Fixed(const Length& l, const CssEnv& env) {
    if (l.IsAuto() || l.unit == Length::Unit::Percent) { return -1; }
    if (l.unit == Length::Unit::Expr && l.expr) {
        for (const CalcToken& t : *l.expr) { if (t.kind == CalcToken::Kind::Percent) { return -1; } }
    }
    return l.Resolve(-1, -1, env);
}

} // namespace

float Document::TextWidth(const Style& st, std::string_view text, const TextMeasure& measure) const {
    const Font* font = NodeFont(st);
    float w = 0;
    if (st.smallCaps) { SmallCapsRuns(text, [&](std::string_view run, bool small) { w += measure.Width(run, st.fontSize * (small ? kSmallCaps : 1.0f), font); }); }
    else { w = measure.Width(text, st.fontSize, font); }
    if (st.letterSpacing != 0 || st.wordSpacing != 0) {
        for (std::size_t i = 0; i < text.size(); i = NextCodepoint(text, i)) { w += st.letterSpacing + (text[i] == ' ' ? st.wordSpacing : 0.0f); }
    }
    if (st.fontWeight >= 600 && !font && !text.empty()) { w += std::max(1.0f, st.fontSize / 24); } // faux bold
    return w;
}

std::vector<std::string> Document::WrapText(const Style& st, std::string_view text, float maxWidth, const TextMeasure& measure) const {
    const std::string t = st.textTransform == TextTransform::None ? std::string(text) : Transformed(text, st.textTransform);
    return Wrap(t, maxWidth, [&](std::string_view s) { return TextWidth(st, s, measure); }, st.whiteSpace, st.breakWords, st.textIndent);
}

Document::GridSolution Document::SolveGrid(NodeId id, const std::vector<NodeId>& kids, float width, float height, const TextMeasure& measure) {
    const Style& st = m_nodes[id].style;
    GridSolution out;
    // grid-template-areas: each named area is the bounding box of its cells
    const int areaRows = int(st.gridAreas.size());
    int areaCols = 0;
    std::vector<std::vector<std::string_view>> areaCells;
    for (const std::string& row : st.gridAreas) { areaCells.push_back(SplitSpaces(row)); areaCols = std::max(areaCols, int(areaCells.back().size())); }
    auto areaOf = [&](const std::string& name, int& col, int& colSpan, int& row, int& rowSpan) {
        int c0 = 1 << 20, c1 = -1, r0 = 1 << 20, r1 = -1;
        for (int r = 0; r < areaRows; ++r) {
            for (int c = 0; c < int(areaCells[std::size_t(r)].size()); ++c) {
                if (areaCells[std::size_t(r)][std::size_t(c)] == name) { c0 = std::min(c0, c), c1 = std::max(c1, c), r0 = std::min(r0, r), r1 = std::max(r1, r); }
            }
        }
        if (c1 < 0) { return false; }
        col = c0, colSpan = c1 - c0 + 1, row = r0, rowSpan = r1 - r0 + 1;
        return true;
    };
    int nCols = std::max({1, int(st.gridColumns.size()), areaCols});
    for (NodeId k : kids) { // explicit positions beyond the template add (auto) columns
        const Style& cs = m_nodes[k].style;
        if (cs.gridColumnStart > 0 && cs.gridColumnSpan > 0) { nCols = std::max(nCols, std::min(cs.gridColumnStart - 1 + cs.gridColumnSpan, 64)); }
    }
    // grid-auto-flow: column fills the explicit rows column by column: placed on the transposed grid ("lanes" across)
    const bool columnFlow = st.gridColumnFlow;
    const int nRowsFixed = std::max({1, int(st.gridRows.size()), areaRows});
    const int nLanes = columnFlow ? nRowsFixed : nCols;
    // placement: items with both lines first, then the rest line by line (CSS "sparse" auto-placement; dense restarts)
    std::vector<std::vector<char>> used;
    auto taken = [&](int r, int c) { return r < int(used.size()) && used[std::size_t(r)][std::size_t(c)]; };
    auto fits = [&](int r, int c, int rs, int cs) {
        if (c < 0 || c + cs > nLanes) { return false; }
        for (int y = r; y < r + rs; ++y) { for (int x = c; x < c + cs; ++x) { if (taken(y, x)) { return false; } } }
        return true;
    };
    auto mark = [&](const GridSolution::Place& p) {
        while (int(used.size()) < p.row + p.rowSpan) { used.emplace_back(std::size_t(nLanes), char(0)); }
        for (int y = p.row; y < p.row + p.rowSpan; ++y) { for (int x = p.col; x < std::min(nLanes, p.col + p.colSpan); ++x) { used[std::size_t(y)][std::size_t(x)] = 1; } }
    };
    out.places.resize(kids.size());
    std::vector<bool> placed(kids.size(), false);
    auto spans = [&](const Style& cs, int& col, int& colSpan, int& row, int& rowSpan) { // (in lanes / lines)
        int c, cSpan, r, rSpan;
        if (!cs.gridArea.empty() && areaOf(cs.gridArea, c, cSpan, r, rSpan)) {}
        else {
            c = cs.gridColumnStart > 0 ? cs.gridColumnStart - 1 : cs.gridColumnStart < 0 ? std::max(0, nCols + cs.gridColumnStart) : -1;
            cSpan = cs.gridColumnSpan > 0 ? cs.gridColumnSpan : std::max(1, nCols + 2 + cs.gridColumnSpan - (c + 1)); // "a / -1": to the last line
            cSpan = std::clamp(cSpan, 1, nCols);
            if (c >= 0) { c = std::min(c, nCols - cSpan); }
            r = cs.gridRowStart > 0 ? cs.gridRowStart - 1 : -1;
            rSpan = std::clamp(cs.gridRowSpan > 0 ? cs.gridRowSpan : 1, 1, 64);
        }
        if (columnFlow) { col = r, colSpan = std::min(rSpan, nLanes), row = c, rowSpan = cSpan; }
        else { col = c, colSpan = cSpan, row = r, rowSpan = rSpan; }
    };
    for (std::size_t i = 0; i < kids.size(); ++i) {
        int col, colSpan, row, rowSpan;
        spans(m_nodes[kids[i]].style, col, colSpan, row, rowSpan);
        if (col >= 0 && row >= 0) { out.places[i] = {col, row, colSpan, rowSpan}, mark(out.places[i]), placed[i] = true; }
    }
    int curRow = 0, curCol = 0;
    for (std::size_t i = 0; i < kids.size(); ++i) {
        if (placed[i]) { continue; }
        int col, colSpan, row, rowSpan;
        spans(m_nodes[kids[i]].style, col, colSpan, row, rowSpan);
        GridSolution::Place p{0, 0, colSpan, rowSpan};
        if (col >= 0) { p.col = col; for (p.row = 0; !fits(p.row, col, rowSpan, colSpan); ++p.row) {} }
        else if (row >= 0) {
            p.row = row;
            for (p.col = 0; p.col + colSpan <= nLanes && !fits(row, p.col, rowSpan, colSpan); ++p.col) {}
            if (p.col + colSpan > nLanes) { p.col = 0; } // (no room: overlap)
        } else {
            if (st.gridDense) { curRow = 0, curCol = 0; } // dense: the first hole that fits
            while (!fits(curRow, curCol, rowSpan, colSpan)) {
                if (++curCol + colSpan > nLanes) { curCol = 0, ++curRow; }
            }
            p.row = curRow, p.col = curCol;
            curCol += colSpan;
        }
        out.places[i] = p, mark(p);
    }
    int nRows = std::max<int>(int(used.size()), std::max(int(st.gridRows.size()), areaRows));
    if (columnFlow) { // back from lanes / lines to columns / rows
        nCols = std::max({1, int(st.gridColumns.size()), int(used.size()), areaCols});
        for (GridSolution::Place& p : out.places) { std::swap(p.col, p.row), std::swap(p.colSpan, p.rowSpan); }
        nRows = nRowsFixed;
    }
    // track sizes: px, % of the box, auto = the largest single-span item, fr = shares of what is left
    auto sizeTracks = [&](const std::vector<Track>& explicitTracks, const std::vector<Track>& implicitTracks, int n, float avail, float gap, auto&& content) {
        std::vector<Track> tracks = explicitTracks; // implicit tracks: grid-auto-rows / -columns, repeated
        for (int i = int(tracks.size()); i < n && !implicitTracks.empty(); ++i) { tracks.push_back(implicitTracks[std::size_t(i - int(explicitTracks.size())) % implicitTracks.size()]); }
        std::vector<float> size(std::size_t(n), 0.0f);
        float fixed = gap * float(std::max(0, n - 1)), fr = 0;
        for (int i = 0; i < n; ++i) {
            const Track t = i < int(tracks.size()) ? tracks[std::size_t(i)] : Track{};
            float& s = size[std::size_t(i)];
            if (t.kind == Track::Kind::Px) { s = t.value; }
            else if (t.kind == Track::Kind::Percent && avail >= 0) { s = avail * t.value / 100; }
            else if (t.kind == Track::Kind::Fr && avail >= 0) { fr += t.value; continue; }
            else { s = content(i); }
            fixed += s;
        }
        if (fr > 0) {
            const float unit = std::max(0.0f, avail - fixed) / std::max(fr, 1.0f);
            for (int i = 0; i < n; ++i) {
                const Track t = i < int(tracks.size()) ? tracks[std::size_t(i)] : Track{};
                if (t.kind == Track::Kind::Fr) { size[std::size_t(i)] = unit * t.value; }
            }
        }
        return size;
    };
    out.cols = sizeTracks(st.gridColumns, st.gridAutoColumns, nCols, width, st.columnGap, [&](int c) {
        float w = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            if (out.places[i].col != c || out.places[i].colSpan != 1) { continue; }
            const Style& cs = m_nodes[kids[i]].style;
            const float fixed = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
            w = std::max(w, (fixed >= 0 ? fixed : ContentSize(kids[i], -1.0f, measure).x) + cs.margin.Horizontal());
        }
        return w;
    });
    out.rows = sizeTracks(st.gridRows, st.gridAutoRows, nRows, height, st.rowGap, [&](int r) {
        float h = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            const auto& p = out.places[i];
            if (p.row != r || p.rowSpan != 1) { continue; }
            const Style& cs = m_nodes[kids[i]].style;
            float cw = st.columnGap * float(p.colSpan - 1);
            for (int c = p.col; c < p.col + p.colSpan; ++c) { cw += out.cols[std::size_t(c)]; }
            h = std::max(h, (cs.height.unit == Length::Unit::Px ? cs.height.value : ContentSize(kids[i], std::max(0.0f, cw - cs.margin.Horizontal()), measure).y) + cs.margin.Vertical());
        }
        return h;
    });
    return out;
}

void Document::LayoutGrid(NodeId id, const std::vector<NodeId>& kids, Rect content, float height, const TextMeasure& measure) {
    const Style& st = m_nodes[id].style;
    const GridSolution g = SolveGrid(id, kids, content.max.x - content.min.x, height, measure);
    std::vector<float> xs{content.min.x}, ys{content.min.y};
    for (float c : g.cols) { xs.push_back(xs.back() + c + st.columnGap); }
    for (float r : g.rows) { ys.push_back(ys.back() + r + st.rowGap); }
    for (std::size_t i = 0; i < kids.size(); ++i) {
        Node& k = m_nodes[kids[i]];
        const Style& cs = k.style;
        const auto& p = g.places[i];
        const Rect cell{{xs[std::size_t(p.col)], ys[std::size_t(p.row)]}, {xs[std::size_t(p.col + p.colSpan)] - st.columnGap, ys[std::size_t(p.row + p.rowSpan)] - st.rowGap}};
        const float cw = cell.max.x - cell.min.x, ch = cell.max.y - cell.min.y;
        const float aw = std::max(0.0f, cw - cs.margin.Horizontal()), ah = std::max(0.0f, ch - cs.margin.Vertical());
        const Align justify = cs.justifySelf == Align::Auto ? st.justifyItems : cs.justifySelf;
        const Align align = cs.alignSelf == Align::Auto ? (st.alignItems == Align::Auto ? Align::Stretch : st.alignItems) : cs.alignSelf;
        const CssEnv env{cs.fontSize, m_rootFontSize, m_viewport};
        float w = !cs.width.IsAuto() ? cs.width.Resolve(cw, aw, env) : justify == Align::Stretch ? aw : std::min(aw, ContentSize(kids[i], aw, measure).x);
        w = Clamp(w, cs.minWidth, cs.maxWidth, cw, env);
        float h = !cs.height.IsAuto() ? cs.height.Resolve(ch, ah, env) : (cs.aspectRatio > 0 && align != Align::Stretch) ? w / cs.aspectRatio
                  : align == Align::Stretch ? ah : ContentSize(kids[i], w, measure).y;
        h = Clamp(h, cs.minHeight, cs.maxHeight, ch, env);
        const float x = cell.min.x + cs.margin.left + (justify == Align::Center ? (aw - w) * 0.5f : justify == Align::End ? aw - w : 0.0f);
        const float y = cell.min.y + cs.margin.top + (align == Align::Center ? (ah - h) * 0.5f : align == Align::End ? ah - h : 0.0f);
        k.box = Rect::FromPosSize({x, y}, {w, h});
        LayoutNode(kids[i], measure);
    }
}

float Document::InlineRunWidth(const std::vector<NodeId>& run, bool maxContent, const TextMeasure& measure) {
    float line = 0, best = 0;
    bool lastSpace = true;
    std::function<void(NodeId)> walk = [&](NodeId k) {
        const Node& node = m_nodes[k];
        if (!InFlow(k)) { return; }
        const Style& s = node.style;
        if (node.tag == "#text") {
            const bool collapse = s.whiteSpace == WhiteSpace::Normal || s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::PreLine;
            const bool newlines = !collapse || s.whiteSpace == WhiteSpace::PreLine;
            const bool nowrap = s.whiteSpace == WhiteSpace::NoWrap || s.whiteSpace == WhiteSpace::Pre;
            std::string word;
            auto endWord = [&] {
                if (word.empty()) { return; }
                const float w = TextWidth(s, word, measure);
                line += w;
                if (!maxContent && !nowrap) { best = std::max(best, w), line = 0; }
                word.clear(), lastSpace = false;
            };
            for (char c : node.text) {
                if (c == '\n' && newlines) { endWord(), best = std::max(best, line), line = 0, lastSpace = true; continue; }
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    endWord();
                    if (!collapse || !lastSpace) { if (maxContent || nowrap) { line += TextWidth(s, " ", measure); } }
                    lastSpace = true;
                    continue;
                }
                word += c;
            }
            endWord();
            return;
        }
        if (node.tag == "br") { best = std::max(best, line), line = 0, lastSpace = true; return; }
        if (s.display == Display::Inline) {
            line += s.margin.left + s.border.left + s.padding.left;
            for (NodeId c : node.children) { walk(c); }
            line += s.margin.right + s.border.right + s.padding.right;
            return;
        }
        const float fixed = Fixed(s.width, CssEnv{s.fontSize, m_rootFontSize, m_viewport});
        const float w = (fixed >= 0 ? fixed : FlowContainer(k) ? FlowIntrinsicWidth(k, maxContent, measure) : ContentSize(k, maxContent ? -1.0f : 0.0f, measure).x) + s.margin.Horizontal();
        if (maxContent) { line += w; } else { best = std::max(best, w); }
        lastSpace = false;
    };
    for (NodeId k : run) { walk(k); }
    return std::max(best, line);
}

/// min-content (the widest unbreakable piece) or max-content (nothing wraps) width of a block container, border box.
float Document::FlowIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure) {
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal();
    const float fixed = Fixed(st.width, CssEnv{st.fontSize, m_rootFontSize, m_viewport});
    if (fixed >= 0) { return fixed; }
    float best = 0;
    std::vector<NodeId> run;
    auto flush = [&] { if (!run.empty()) { best = std::max(best, InlineRunWidth(run, maxContent, measure)), run.clear(); } };
    for (NodeId c : n.children) {
        if (!InFlow(c)) { continue; }
        if (!BlockLevel(c)) { run.push_back(c); continue; }
        flush();
        const Style& cs = m_nodes[c].style;
        const float cf = Fixed(cs.width, CssEnv{cs.fontSize, m_rootFontSize, m_viewport});
        const float cw = cf >= 0 ? cf : FlowContainer(c) ? FlowIntrinsicWidth(c, maxContent, measure) : ContentSize(c, maxContent ? -1.0f : 0.0f, measure).x;
        best = std::max(best, cw + cs.margin.Horizontal());
    }
    flush();
    return best + frame;
}

Vec2 Document::ContentSize(NodeId id, float availableWidth, const TextMeasure& measure) {
    if (Orthogonal(id)) { // the sideways box: its inline size is the physical height (when given), its content's height our width
        const NodeId saved = m_orthoBusy;
        m_orthoBusy = id;
        SwapAxes(id);
        const Style& s = m_nodes[id].style;
        const float inlineSize = s.width.unit == Length::Unit::Px ? s.width.value : -1.0f;
        const Vec2 z = ContentSize(id, inlineSize, measure);
        m_orthoBusy = saved;
        SwapAxes(id);
        return {z.y, z.x};
    }
    if (m_standards && m_nodes[id].style.display == Display::Table) { // shrink-to-fit between its min- and max-content widths
        const Style& ts = m_nodes[id].style;
        float w = Fixed(ts.width, CssEnv{ts.fontSize, m_rootFontSize, m_viewport});
        if (w < 0) {
            const float maxc = TableIntrinsicWidth(id, true, measure);
            w = availableWidth < 0 ? maxc : std::min(std::max(TableIntrinsicWidth(id, false, measure), availableWidth), maxc);
        }
        const Rect saved = m_nodes[id].box;
        m_nodes[id].box = Rect::FromPosSize(saved.min, {w, 0});
        const float h = LayoutTable(id, w, measure);
        m_nodes[id].box = saved;
        return {w, h};
    }
    if (FlowContainer(id)) { // standards mode: shrink-to-fit width (or the given one), then the height of the flow at it
        Node& f = m_nodes[id];
        const Style& fs = f.style;
        const float fixed = Fixed(fs.width, CssEnv{fs.fontSize, m_rootFontSize, m_viewport});
        float w = fixed;
        if (w < 0) {
            const float maxc = FlowIntrinsicWidth(id, true, measure);
            w = availableWidth < 0 ? maxc : std::min(std::max(FlowIntrinsicWidth(id, false, measure), availableWidth), maxc);
        }
        const Rect saved = f.box;
        f.box = Rect::FromPosSize(saved.min, {w, 0});
        float ch = 0;
        (void)LayoutFlow(id, false, ch, measure, true, true);
        const Vec2 size{w, m_nodes[id].box.max.y - m_nodes[id].box.min.y};
        m_nodes[id].box = saved;
        return size;
    }
    const Node& n = m_nodes[id];
    const Style& st = n.style;
    const float frame = st.padding.Horizontal() + st.border.Horizontal(), frameV = st.padding.Vertical() + st.border.Vertical();
    float inner = availableWidth < 0 ? -1.0f : std::max(0.0f, availableWidth - frame);
    const CssEnv env{st.fontSize, m_rootFontSize, m_viewport};
    const float fixedW = Fixed(st.width, env), fixedH = Fixed(st.height, env);
    if (fixedW >= 0) { inner = std::max(0.0f, fixedW - frame); }
    float w = 0, h = 0;
    if (n.edit) { // fields: about 20 characters wide, `rows` lines tall
        w = inner > 0 && st.width.IsAuto() ? std::min(inner, st.fontSize * 11.0f) : st.fontSize * 11.0f;
        h = float(n.rows) * LineHeight(st);
    } else if (!n.src.empty() || n.image.IsValid() || (n.media && n.media->embedTried)) { // images: natural size, aspect kept when one side is set
        w = n.imageSize.x, h = n.imageSize.y;
        if (fixedW >= 0 && w > 0) {
            h *= inner / w, w = inner;
        } else if (fixedH >= 0 && h > 0) {
            const float ih = std::max(0.0f, fixedH - frameV);
            w *= ih / h, h = ih;
        }
    } else if (!n.text.empty() && !TextInChild(n)) {
        const auto lines = WrapText(st, n.text, inner, measure);
        for (std::size_t i = 0; i < lines.size(); ++i) { w = std::max(w, TextWidth(st, lines[i], measure) + (i == 0 ? st.textIndent : 0.0f)); }
        h = float(lines.size()) * LineHeight(st);
    }
    if (st.aspectRatio > 0) { // one side given: the other follows
        if (fixedW >= 0 && st.height.IsAuto()) { h = std::max(h, fixedW / st.aspectRatio - frameV); }
        else if (fixedH >= 0 && st.width.IsAuto()) { w = std::max(w, fixedH * st.aspectRatio - frame); }
    }
    if (st.display == Display::Grid) {
        std::vector<NodeId> kids;
        for (NodeId c : n.children) {
            const Style& cs = m_nodes[c].style;
            if (cs.display != Display::None && cs.position != Position::Absolute) { kids.push_back(c); }
        }
        std::stable_sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) { return m_nodes[a].style.order < m_nodes[b].style.order; });
        if (!kids.empty()) {
            const GridSolution g = SolveGrid(id, kids, inner, -1.0f, measure);
            float gw = st.columnGap * float(g.cols.size() - 1), gh = st.rowGap * float(g.rows.size() - 1);
            for (float c : g.cols) { gw += c; }
            for (float r : g.rows) { gh += r; }
            w = std::max(w, gw), h += gh;
        }
        return {w + frame, h + frameV};
    }
    int visible = 0;
    const bool wrapRows = st.direction == Direction::Row && st.wrap && inner > 0;
    float lineW = 0, lineH = 0, wrappedH = 0, widest = 0; // flex-wrap rows: lines break where the next item would overflow
    int lines = 0, onLine = 0;
    for (NodeId c : n.children) {
        const Style& cs = m_nodes[c].style;
        if (cs.display == Display::None || cs.position == Position::Absolute || BlankText(m_nodes[c])) { continue; } // out of the flow
        ++visible;
        Vec2 cz = ContentSize(c, st.direction == Direction::Column ? inner : -1.0f, measure);
        const CssEnv cenv{cs.fontSize, m_rootFontSize, m_viewport};
        const float cw = Fixed(cs.width, cenv), chh = Fixed(cs.height, cenv);
        cz.x = cw >= 0 ? cw : cz.x;
        cz.y = chh >= 0 ? chh : cz.y;
        if (wrapRows && !cs.flexBasis.IsAuto()) { // (lines break on the flex basis, as the layout does)
            const float b = cs.flexBasis.Resolve(inner, -1, cenv);
            if (b >= 0) { cz.x = b; }
        }
        cz.x += cs.margin.Horizontal(), cz.y += cs.margin.Vertical();
        if (st.direction == Direction::Row) { w += cz.x, h = std::max(h, cz.y); }
        else { w = std::max(w, cz.x), h += cz.y; }
        if (wrapRows) {
            if (onLine > 0 && lineW + st.columnGap + cz.x > inner + 0.01f) { wrappedH += lineH + st.rowGap, widest = std::max(widest, lineW), lineW = 0, lineH = 0, onLine = 0, ++lines; }
            lineW += (onLine > 0 ? st.columnGap : 0.0f) + cz.x, lineH = std::max(lineH, cz.y), ++onLine;
        }
    }
    if (visible > 1) { (st.direction == Direction::Row ? w : h) += (st.direction == Direction::Row ? st.columnGap : st.rowGap) * float(visible - 1); }
    if (wrapRows && lines > 0) { w = std::max(widest, lineW), h = wrappedH + lineH; } // (more than one line: their heights stack)
    return {w + frame, h + frameV};
}


// ------------------------------------------------------------------------------------------------- normal flow
// Standards-mode documents (<!DOCTYPE html>): block containers stack their block-level children (CSS 2 block
// formatting: margins collapse between siblings, through empty blocks and with a first / last child), and lay out
// runs of inline-level children in line boxes (inline formatting: text from several elements shares lines, baselines
// align, vertical-align shifts, white-space decides collapsing and wrapping, text-align places each line).


bool Document::InFlow(NodeId c) const {
    const Style& s = m_nodes[c].style;
    return s.display != Display::None && s.position != Position::Absolute;
}
bool Document::BlockLevel(NodeId c) const {
    const Node& n = m_nodes[c];
    return n.tag != "#text" && n.tag != "br" && !n.style.inlineLevel && n.style.display != Display::Inline;
}
/// writing-mode: an element whose writing mode differs from its parent's. It is laid out horizontally in a sideways box
/// (its own axes swapped: width <-> height, edges turned with it) and drawn turned 90 degrees about its centre; to its
/// parent it is an atomic box (like a flex container) with the swapped size.
bool Document::Orthogonal(NodeId id) const {
    const Node& n = m_nodes[id];
    return id != m_orthoBusy && n.style.writing != 0 && n.parent != kNoNode && m_nodes[n.parent].style.writing != n.style.writing && n.tag != "#text";
}

void Document::SwapAxes(NodeId id) { // physical <-> sideways: turning 90 degrees clockwise puts the virtual top on the physical right
    Style& s = m_nodes[id].style;
    std::swap(s.width, s.height), std::swap(s.minWidth, s.minHeight), std::swap(s.maxWidth, s.maxHeight);
    auto turn = [](Edges& e, bool forward) { e = forward ? Edges{e.right, e.bottom, e.left, e.top} : Edges{e.left, e.top, e.right, e.bottom}; };
    const bool forward = m_orthoBusy == id; // (forward when entering the sideways box)
    turn(s.padding, forward), turn(s.border, forward);
}

/// (standards mode) The element's own text lives in its text child (see Layout): it is laid out and drawn there.
bool Document::TextInChild(const Node& n) const {
    if (!m_standards || n.tag == "#text" || n.edit || n.pseudo != 0) { return false; }
    for (NodeId k : n.children) { if (m_nodes[k].tag == "#text" && !m_nodes[k].text.empty()) { return true; } }
    return false;
}

bool Document::FlowContainer(NodeId c) const {
    if (!m_standards || m_nodes[c].tag == "#text" || Orthogonal(c)) { return false; }
    if (!m_nodes[c].src.empty() || m_nodes[c].image.IsValid() || (m_nodes[c].media && m_nodes[c].media->embedTried)) { return false; } // (replaced elements: sized by their content)
    if (m_nodes[c].edit) { return false; } // (fields: `rows` lines of their own text, not a flow of children - in a flex row they collapsed to their padding)
    const Display d = m_nodes[c].style.display;
    return d == Display::Block || d == Display::ListItem || d == Display::FlowRoot || d == Display::InlineBlock || d == Display::TableCell;
}

