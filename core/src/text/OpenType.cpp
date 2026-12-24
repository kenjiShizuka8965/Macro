// OpenType parsing: table directory, metrics, cmap, names, TrueType glyf outlines, CFF (Type 2) outlines, kern.
#include "OpenTypeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace macro::text {

FontFace::FontFace() : m_impl(std::make_unique<Impl>()) {}
FontFace::~FontFace() = default;

int FontFace::FaceCount(std::span<const std::uint8_t> bytes) {
    Reader r{bytes.data(), bytes.size()};
    if (r.U32(0) == Tag("ttcf")) { return int(std::min<std::uint32_t>(r.U32(8), 4096)); }
    return bytes.size() >= 12 ? 1 : 0;
}

bool FontFace::HasTable(std::uint32_t tag) const { return m_impl->Table(tag).size > 0; }

std::unique_ptr<FontFace> FontFace::Load(std::span<const std::uint8_t> bytes, int index, std::string* error) {
    auto fail = [&](const char* why) -> std::unique_ptr<FontFace> { if (error) { *error = why; } return nullptr; };
    std::unique_ptr<FontFace> face(new FontFace());
    Impl& f = *face->m_impl;
    f.bytes.assign(bytes.begin(), bytes.end());
    const Reader r = f.R();
    std::uint32_t dir = 0;
    if (r.U32(0) == Tag("ttcf")) {
        if (index < 0 || std::uint32_t(index) >= r.U32(8)) { return fail("no such face in the collection"); }
        dir = r.U32(12 + 4 * std::uint32_t(index));
    }
    const std::uint32_t version = r.U32(dir);
    if (version != 0x00010000u && version != Tag("OTTO") && version != Tag("true")) { return fail("not an OpenType font"); }
    const std::uint16_t numTables = r.U16(dir + 4);
    for (std::uint32_t i = 0; i < numTables; ++i) {
        const std::uint32_t rec = dir + 12 + 16 * i;
        const std::uint32_t off = r.U32(rec + 8), len = r.U32(rec + 12);
        if (std::uint64_t(off) + len > f.bytes.size()) { continue; } // a broken record: ignore that table
        f.tables.push_back({r.U32(rec), off, len});
    }
    const Span head = f.Table(Tag("head")), hhea = f.Table(Tag("hhea")), maxp = f.Table(Tag("maxp"));
    if (!head.size || !hhea.size || !maxp.size) { return fail("missing head / hhea / maxp"); }
    face->unitsPerEm = r.U16(head.offset + 18);
    if (face->unitsPerEm < 16 || face->unitsPerEm > 16384) { face->unitsPerEm = 1000; }
    f.longLoca = r.S16(head.offset + 50) != 0;
    face->numGlyphs = f.numGlyphs = r.U16(maxp.offset + 4);
    face->ascender = r.S16(hhea.offset + 4), face->descender = r.S16(hhea.offset + 6), face->lineGap = r.S16(hhea.offset + 8);
    f.numHMetrics = r.U16(hhea.offset + 34);
    if (const Span os2 = f.Table(Tag("OS/2")); os2.size >= 78 && (r.U16(os2.offset + 62) & 0x80)) { // USE_TYPO_METRICS
        face->ascender = r.S16(os2.offset + 68), face->descender = r.S16(os2.offset + 70), face->lineGap = r.S16(os2.offset + 72);
    }
    f.hmtx = f.Table(Tag("hmtx"));
    f.glyf = f.Table(Tag("glyf"));
    f.loca = f.Table(Tag("loca"));
    f.ParseCmap();
    f.ParseNames(face->familyName, face->styleName);
    if (const Span cffTable = f.Table(Tag("CFF ")); cffTable.size) {
        face->cff = true;
        if (!f.ParseCff(cffTable)) { return fail("bad CFF table"); }
    } else if ((!f.glyf.size || !f.loca.size) && !f.Table(Tag("CBDT")).size && !f.Table(Tag("sbix")).size) { // (bitmap emoji fonts: pictures only)
        return fail(f.Table(Tag("CFF2")).size ? "CFF2 (variable CFF) outlines are not supported" : "no outlines");
    }
    f.kern = f.Table(Tag("kern"));
    f.ParseLayout();
    return face;
}

// ---- cmap -------------------------------------------------------------------------------------------------------

void FontFace::Impl::ParseCmap() {
    const Span cmap = Table(Tag("cmap"));
    if (!cmap.size) { return; }
    const Reader r = R();
    const std::uint16_t n = r.U16(cmap.offset + 2);
    int best = -1;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t rec = cmap.offset + 4 + 8 * i;
        const std::uint16_t platform = r.U16(rec), encoding = r.U16(rec + 2);
        const std::uint32_t sub = cmap.offset + r.U32(rec + 4);
        const std::uint16_t format = r.U16(sub);
        int score = -1;
        if (format == 12 && ((platform == 3 && encoding == 10) || platform == 0)) { score = 4; }
        else if (format == 4 && ((platform == 3 && encoding == 1) || platform == 0)) { score = 3; }
        else if (format == 4 && platform == 3 && encoding == 0) { score = 2, cmapSymbol = true; }
        else if ((format == 6 || format == 0) && (platform == 0 || platform == 1 || platform == 3)) { score = 1; }
        if (score > best) { best = score, cmapOffset = sub, cmapFormat = format, cmapSymbol = (format == 4 && platform == 3 && encoding == 0); }
    }
}

std::uint32_t FontFace::GlyphIndex(std::uint32_t cp) const {
    const Impl& f = *m_impl;
    const Reader r = f.R();
    const std::uint32_t s = f.cmapOffset;
    if (!s) { return 0; }
    auto lookup = [&](std::uint32_t c) -> std::uint32_t {
        switch (f.cmapFormat) {
        case 0: return c < 256 ? r.U8(s + 6 + c) : 0;
        case 6: {
            const std::uint16_t first = r.U16(s + 6), count = r.U16(s + 8);
            return c >= first && c < std::uint32_t(first) + count ? r.U16(s + 10 + 2 * (c - first)) : 0;
        }
        case 4: {
            if (c > 0xffff) { return 0; }
            const std::uint16_t segX2 = r.U16(s + 6);
            const std::uint32_t ends = s + 14, starts = ends + segX2 + 2, deltas = starts + segX2, ranges = deltas + segX2;
            std::uint32_t lo = 0, hi = segX2 / 2;
            while (lo < hi) { // first segment whose end >= c
                const std::uint32_t mid = (lo + hi) / 2;
                if (r.U16(ends + 2 * mid) < c) { lo = mid + 1; } else { hi = mid; }
            }
            if (lo >= segX2 / 2u) { return 0; }
            const std::uint16_t start = r.U16(starts + 2 * lo);
            if (c < start) { return 0; }
            const std::uint16_t delta = r.U16(deltas + 2 * lo), range = r.U16(ranges + 2 * lo);
            if (range == 0) { return std::uint16_t(c + delta); }
            const std::uint32_t at = ranges + 2 * lo + range + 2 * (c - start);
            const std::uint16_t g = r.U16(at);
            return g ? std::uint16_t(g + delta) : 0;
        }
        case 12: {
            const std::uint32_t groups = r.U32(s + 12);
            std::uint32_t lo = 0, hi = groups;
            while (lo < hi) {
                const std::uint32_t mid = (lo + hi) / 2, g = s + 16 + 12 * mid;
                if (r.U32(g + 4) < c) { lo = mid + 1; } else { hi = mid; }
            }
            if (lo >= groups) { return 0; }
            const std::uint32_t g = s + 16 + 12 * lo;
            return c >= r.U32(g) ? r.U32(g + 8) + (c - r.U32(g)) : 0;
        }
        default: return 0;
        }
    };
    std::uint32_t g = lookup(cp);
    if (!g && f.cmapSymbol && cp < 0x100) { g = lookup(0xf000 + cp); } // symbol fonts map their glyphs at U+F0xx
    return g < numGlyphs ? g : 0;
}

void FontFace::Impl::ParseNames(std::string& family, std::string& style) {
    const Span name = Table(Tag("name"));
    if (!name.size) { return; }
    const Reader r = R();
    const std::uint16_t count = r.U16(name.offset + 2), strings = r.U16(name.offset + 4);
    auto read = [&](std::uint16_t want) {
        std::string best;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t rec = name.offset + 6 + 12 * i;
            const std::uint16_t platform = r.U16(rec), id = r.U16(rec + 6), len = r.U16(rec + 8), off = r.U16(rec + 10);
            if (id != want) { continue; }
            const std::uint32_t at = name.offset + strings + off;
            std::string s;
            if (platform == 3 || platform == 0) { // UTF-16BE -> UTF-8 (BMP only is fine for names)
                for (std::uint32_t k = 0; k + 1 < len; k += 2) {
                    const std::uint16_t c = r.U16(at + k);
                    if (c < 0x80) { s += char(c); }
                    else if (c < 0x800) { s += char(0xc0 | (c >> 6)), s += char(0x80 | (c & 63)); }
                    else { s += char(0xe0 | (c >> 12)), s += char(0x80 | ((c >> 6) & 63)), s += char(0x80 | (c & 63)); }
                }
                return s;
            }
            if (platform == 1 && best.empty()) { for (std::uint32_t k = 0; k < len; ++k) { best += char(r.U8(at + k)); } }
        }
        return best;
    };
    family = read(16);
    if (family.empty()) { family = read(1); }
    style = read(17);
    if (style.empty()) { style = read(2); }
}

// ---- metrics ----------------------------------------------------------------------------------------------------

float FontFace::Advance(std::uint32_t glyph) const {
    const Impl& f = *m_impl;
    if (!f.hmtx.size || f.numHMetrics == 0) { return 0; }
    const std::uint32_t i = std::min<std::uint32_t>(glyph, f.numHMetrics - 1u);
    return f.R().U16(f.hmtx.offset + 4 * i);
}

float FontFace::LeftSideBearing(std::uint32_t glyph) const {
    const Impl& f = *m_impl;
    if (!f.hmtx.size) { return 0; }
    if (glyph < f.numHMetrics) { return f.R().S16(f.hmtx.offset + 4 * glyph + 2); }
    return f.R().S16(f.hmtx.offset + 4 * f.numHMetrics + 2 * (glyph - f.numHMetrics));
}

float FontFace::KernTable(std::uint32_t left, std::uint32_t right) const {
    const Impl& f = *m_impl;
    if (!f.kern.size) { return 0; }
    const Reader r = f.R();
    std::uint32_t p = f.kern.offset;
    if (r.U16(p) != 0) { return 0; } // (the Apple "version 1" kern table is not read)
    const std::uint16_t n = r.U16(p + 2);
    p += 4;
    float total = 0;
    for (std::uint32_t t = 0; t < n; ++t) {
        const std::uint16_t len = r.U16(p + 2), coverage = r.U16(p + 4);
        if ((coverage & 1) && (coverage >> 8) == 0) { // horizontal, format 0
            const std::uint16_t pairs = r.U16(p + 6);
            const std::uint32_t key = left << 16 | right;
            std::uint32_t lo = 0, hi = pairs;
            while (lo < hi) {
                const std::uint32_t mid = (lo + hi) / 2, at = p + 14 + 6 * mid;
                const std::uint32_t k = r.U32(at);
                if (k == key) { total += r.S16(at + 4); break; }
                if (k < key) { lo = mid + 1; } else { hi = mid; }
            }
        }
        p += len;
    }
    return total;
}

// ---- outlines ---------------------------------------------------------------------------------------------------

namespace {
struct PathBuilder {
    std::vector<PathCommand>& out;
    float a = 1, b = 0, c = 0, d = 1, dx = 0, dy = 0; // transform (composite glyphs)
    void Map(float& x, float& y) const { const float nx = a * x + c * y + dx, ny = b * x + d * y + dy; x = nx, y = ny; }
    void Move(float x, float y) { Map(x, y); out.push_back({PathCommand::Move, x, y}); }
    void Line(float x, float y) { Map(x, y); out.push_back({PathCommand::Line, x, y}); }
    void Quad(float cx, float cy, float x, float y) { Map(cx, cy); Map(x, y); out.push_back({PathCommand::Quad, x, y, cx, cy}); }
    void Cubic(float c1x, float c1y, float c2x, float c2y, float x, float y) {
        Map(c1x, c1y); Map(c2x, c2y); Map(x, y);
        out.push_back({PathCommand::Cubic, x, y, c1x, c1y, c2x, c2y});
    }
};
} // namespace

bool FontFace::Impl::GlyfOutline(std::uint32_t glyph, std::vector<PathCommand>& out, int depth, const float* xf) const {
    if (depth > 8) { return false; }
    const Reader r = R();
    std::uint32_t start, end;
    if (longLoca) { start = r.U32(loca.offset + 4 * glyph), end = r.U32(loca.offset + 4 * glyph + 4); }
    else { start = 2u * r.U16(loca.offset + 2 * glyph), end = 2u * r.U16(loca.offset + 2 * glyph + 2); }
    if (end <= start || end > glyf.size) { return true; } // empty glyph (space)
    const std::uint32_t g = glyf.offset + start;
    const std::int16_t contours = r.S16(g);
    PathBuilder pb{out};
    if (xf) { pb.a = xf[0], pb.b = xf[1], pb.c = xf[2], pb.d = xf[3], pb.dx = xf[4], pb.dy = xf[5]; }
    if (contours >= 0) {
        const std::uint32_t endPts = g + 10;
        if (contours == 0) { return true; }
        const std::uint16_t numPoints = std::uint16_t(r.U16(endPts + 2 * std::uint32_t(contours - 1)) + 1);
        const std::uint16_t insLen = r.U16(endPts + 2 * std::uint32_t(contours));
        std::uint32_t p = endPts + 2 * std::uint32_t(contours) + 2 + insLen;
        std::vector<std::uint8_t> flags(numPoints);
        for (std::uint32_t i = 0; i < numPoints;) {
            const std::uint8_t fl = r.U8(p++);
            flags[i++] = fl;
            if (fl & 8) { for (std::uint8_t rep = r.U8(p++); rep > 0 && i < numPoints; --rep) { flags[i++] = fl; } }
        }
        std::vector<float> xs(numPoints), ys(numPoints);
        std::int32_t v = 0;
        for (std::uint32_t i = 0; i < numPoints; ++i) {
            const std::uint8_t fl = flags[i];
            if (fl & 2) { const std::uint8_t dv = r.U8(p++); v += (fl & 16) ? dv : -std::int32_t(dv); }
            else if (!(fl & 16)) { v += r.S16(p); p += 2; }
            xs[i] = float(v);
        }
        v = 0;
        for (std::uint32_t i = 0; i < numPoints; ++i) {
            const std::uint8_t fl = flags[i];
            if (fl & 4) { const std::uint8_t dv = r.U8(p++); v += (fl & 32) ? dv : -std::int32_t(dv); }
            else if (!(fl & 32)) { v += r.S16(p); p += 2; }
            ys[i] = float(v);
        }
        std::uint32_t first = 0;
        for (std::int32_t c = 0; c < contours; ++c) {
            const std::uint32_t last = r.U16(endPts + 2 * std::uint32_t(c));
            if (last < first || last >= numPoints) { break; }
            const std::uint32_t n = last - first + 1;
            auto on = [&](std::uint32_t i) { return (flags[first + i % n] & 1) != 0; };
            auto X = [&](std::uint32_t i) { return xs[first + i % n]; };
            auto Y = [&](std::uint32_t i) { return ys[first + i % n]; };
            // start at an on-curve point; with none, at the midpoint of the last and first (off-curve) points
            std::uint32_t s0 = 0;
            while (s0 < n && !on(s0)) { ++s0; }
            const bool realStart = s0 < n;
            if (!realStart) { s0 = 0; }
            const float sx = realStart ? X(s0) : (X(n - 1) + X(0)) * 0.5f, sy = realStart ? Y(s0) : (Y(n - 1) + Y(0)) * 0.5f;
            pb.Move(sx, sy);
            bool pending = false;
            float cx = 0, cy = 0;
            for (std::uint32_t k = realStart ? 1 : 0; k < n; ++k) {
                const std::uint32_t i = s0 + k;
                const float x = X(i), y = Y(i);
                if (on(i)) {
                    if (pending) { pb.Quad(cx, cy, x, y); } else { pb.Line(x, y); }
                    pending = false;
                } else {
                    if (pending) { pb.Quad(cx, cy, (cx + x) * 0.5f, (cy + y) * 0.5f); }
                    cx = x, cy = y, pending = true;
                }
            }
            if (pending) { pb.Quad(cx, cy, sx, sy); } else { pb.Line(sx, sy); }
            first = last + 1;
        }
        return true;
    }
    // composite
    std::uint32_t p = g + 10;
    for (int guard = 0; guard < 64; ++guard) {
        const std::uint16_t flags = r.U16(p), component = r.U16(p + 2);
        p += 4;
        float e = 0, fy = 0;
        if (flags & 1) { e = r.S16(p), fy = r.S16(p + 2); p += 4; }
        else { e = std::int8_t(r.U8(p)), fy = std::int8_t(r.U8(p + 1)); p += 2; }
        if (!(flags & 2)) { e = 0, fy = 0; } // point matching: not supported (rare); placed at the origin
        float m[6] = {1, 0, 0, 1, e, fy};
        auto f2dot14 = [&](std::uint32_t at) { return float(r.S16(at)) / 16384.0f; };
        if (flags & 8) { m[0] = m[3] = f2dot14(p); p += 2; }
        else if (flags & 0x40) { m[0] = f2dot14(p), m[3] = f2dot14(p + 2); p += 4; }
        else if (flags & 0x80) { m[0] = f2dot14(p), m[1] = f2dot14(p + 2), m[2] = f2dot14(p + 4), m[3] = f2dot14(p + 6); p += 8; }
        if (xf) { // compose with the parent's transform
            const float n0 = xf[0] * m[0] + xf[2] * m[1], n1 = xf[1] * m[0] + xf[3] * m[1];
            const float n2 = xf[0] * m[2] + xf[2] * m[3], n3 = xf[1] * m[2] + xf[3] * m[3];
            const float n4 = xf[0] * m[4] + xf[2] * m[5] + xf[4], n5 = xf[1] * m[4] + xf[3] * m[5] + xf[5];
            m[0] = n0, m[1] = n1, m[2] = n2, m[3] = n3, m[4] = n4, m[5] = n5;
        }
        if (component < numGlyphs) { GlyfOutline(component, out, depth + 1, m); }
        if (!(flags & 0x20)) { break; }
    }
    return true;
}

bool FontFace::Outline(std::uint32_t glyph, std::vector<PathCommand>& out) const {
    out.clear();
    if (glyph >= numGlyphs) { return false; }
    return cff ? m_impl->CffOutline(glyph, out) : m_impl->GlyfOutline(glyph, out, 0, nullptr);
}

GlyphBounds FontFace::Bounds(std::uint32_t glyph) const {
    std::vector<PathCommand> path;
    GlyphBounds b;
    if (!Outline(glyph, path)) { return b; }
    auto add = [&](float x, float y) {
        if (b.empty) { b = {x, y, x, y, false}; return; }
        b.x0 = std::min(b.x0, x), b.y0 = std::min(b.y0, y), b.x1 = std::max(b.x1, x), b.y1 = std::max(b.y1, y);
    };
    for (const PathCommand& c : path) {
        add(c.x, c.y);
        if (c.kind == PathCommand::Quad || c.kind == PathCommand::Cubic) { add(c.x1, c.y1); }
        if (c.kind == PathCommand::Cubic) { add(c.x2, c.y2); }
    }
    return b;
}

// ---- CFF --------------------------------------------------------------------------------------------------------

namespace {
struct Index { std::uint32_t count = 0, offSize = 0, offsets = 0, data = 0, end = 0; };

Index ReadIndex(const Reader& r, std::uint32_t at) {
    Index ix;
    ix.count = r.U16(at);
    if (ix.count == 0) { ix.end = at + 2; return ix; }
    ix.offSize = r.U8(at + 2);
    ix.offsets = at + 3;
    ix.data = ix.offsets + (ix.count + 1) * ix.offSize - 1;
    auto off = [&](std::uint32_t i) { std::uint32_t v = 0; for (std::uint32_t k = 0; k < ix.offSize; ++k) { v = v << 8 | r.U8(ix.offsets + i * ix.offSize + k); } return v; };
    ix.end = ix.data + off(ix.count);
    return ix;
}
bool IndexItem(const Reader& r, const Index& ix, std::uint32_t i, std::uint32_t& start, std::uint32_t& end) {
    if (i >= ix.count || ix.offSize == 0 || ix.offSize > 4) { return false; }
    auto off = [&](std::uint32_t k) { std::uint32_t v = 0; for (std::uint32_t b = 0; b < ix.offSize; ++b) { v = v << 8 | r.U8(ix.offsets + k * ix.offSize + b); } return v; };
    start = ix.data + off(i), end = ix.data + off(i + 1);
    return end >= start && end <= r.size;
}
// DICT: operator -> operands
struct Dict { std::vector<std::pair<int, std::vector<double>>> entries; const std::vector<double>* Get(int op) const { for (auto& e : entries) { if (e.first == op) { return &e.second; } } return nullptr; } };
Dict ReadDict(const Reader& r, std::uint32_t at, std::uint32_t end) {
    Dict d;
    std::vector<double> ops;
    while (at < end) {
        const std::uint8_t b = r.U8(at);
        if (b <= 21) {
            int op = b;
            ++at;
            if (b == 12) { op = 1200 + r.U8(at); ++at; }
            d.entries.push_back({op, ops});
            ops.clear();
        } else if (b == 28) { ops.push_back(r.S16(at + 1)); at += 3; }
        else if (b == 29) { ops.push_back(double(std::int32_t(r.U32(at + 1)))); at += 5; }
        else if (b == 30) { // BCD real
            std::string s;
            ++at;
            for (bool done = false; !done && at < end; ++at) {
                const std::uint8_t v = r.U8(at);
                for (int k = 0; k < 2 && !done; ++k) {
                    const int n = k == 0 ? v >> 4 : v & 15;
                    if (n <= 9) { s += char('0' + n); }
                    else if (n == 0xa) { s += '.'; }
                    else if (n == 0xb) { s += 'E'; }
                    else if (n == 0xc) { s += "E-"; }
                    else if (n == 0xe) { s += '-'; }
                    else if (n == 0xf) { done = true; }
                }
            }
            ops.push_back(std::strtod(s.c_str(), nullptr));
        }
        else if (b >= 32 && b <= 246) { ops.push_back(int(b) - 139); ++at; }
        else if (b >= 247 && b <= 250) { ops.push_back((int(b) - 247) * 256 + r.U8(at + 1) + 108); at += 2; }
        else if (b >= 251 && b <= 254) { ops.push_back(-(int(b) - 251) * 256 - r.U8(at + 1) - 108); at += 2; }
        else { ++at; }
    }
    return d;
}
std::int32_t Bias(std::uint32_t count) { return count < 1240 ? 107 : count < 33900 ? 1131 : 32768; }
} // namespace

bool FontFace::Impl::ParseCff(Span table) {
    const Reader r = R();
    const std::uint32_t base = table.offset;
    const std::uint32_t hdr = r.U8(base + 2);
    const Index names = ReadIndex(r, base + hdr);
    const Index tops = ReadIndex(r, names.end);
    const Index strings = ReadIndex(r, tops.end);
    const Index gsubrs = ReadIndex(r, strings.end);
    cffGlobalSubrs = gsubrs.end > gsubrs.data ? gsubrs.offsets - 3 : 0;
    cffGsubrAt = strings.end;
    std::uint32_t ts, te;
    if (!IndexItem(r, tops, 0, ts, te)) { return false; }
    const Dict top = ReadDict(r, ts, te);
    const auto* cs = top.Get(17);
    if (!cs || cs->empty()) { return false; }
    cffCharStrings = base + std::uint32_t((*cs)[0]);
    auto privateSubrs = [&](const Dict& d) -> std::uint32_t {
        const auto* priv = d.Get(18);
        if (!priv || priv->size() < 2) { return 0; }
        const std::uint32_t pstart = base + std::uint32_t((*priv)[1]), psize = std::uint32_t((*priv)[0]);
        const Dict pd = ReadDict(r, pstart, pstart + psize);
        const auto* subrs = pd.Get(19);
        return subrs && !subrs->empty() ? pstart + std::uint32_t((*subrs)[0]) : 0;
    };
    if (top.Get(1230)) { // ROS: CID-keyed
        const auto* fdArray = top.Get(1236);
        const auto* fdSelect = top.Get(1237);
        if (!fdArray || !fdSelect || fdArray->empty() || fdSelect->empty()) { return false; }
        const Index fds = ReadIndex(r, base + std::uint32_t((*fdArray)[0]));
        for (std::uint32_t i = 0; i < fds.count; ++i) {
            std::uint32_t s, e;
            if (!IndexItem(r, fds, i, s, e)) { return false; }
            cffFdSubrs.push_back(privateSubrs(ReadDict(r, s, e)));
        }
        cffFdSelect = base + std::uint32_t((*fdSelect)[0]);
    } else {
        cffLocalSubrs = privateSubrs(top);
    }
    return true;
}

std::uint32_t FontFace::Impl::FdFor(std::uint32_t glyph) const {
    if (!cffFdSelect) { return 0; }
    const Reader r = R();
    const std::uint8_t format = r.U8(cffFdSelect);
    if (format == 0) { return r.U8(cffFdSelect + 1 + glyph); }
    if (format == 3) {
        const std::uint16_t n = r.U16(cffFdSelect + 1);
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t rec = cffFdSelect + 3 + 3 * i;
            const std::uint16_t first = r.U16(rec), next = r.U16(rec + 3);
            if (glyph >= first && glyph < next) { return r.U8(rec + 2); }
        }
    }
    return 0;
}

bool FontFace::Impl::CffOutline(std::uint32_t glyph, std::vector<PathCommand>& out) const {
    const Reader r = R();
    const Index charStrings = ReadIndex(r, cffCharStrings);
    const Index gsubrs = ReadIndex(r, cffGsubrAt);
    std::uint32_t localAt = cffLocalSubrs;
    if (!cffFdSubrs.empty()) { const std::uint32_t fd = FdFor(glyph); localAt = fd < cffFdSubrs.size() ? cffFdSubrs[fd] : 0; }
    const Index lsubrs = localAt ? ReadIndex(r, localAt) : Index{};
    std::uint32_t start, end;
    if (!IndexItem(r, charStrings, glyph, start, end)) { return false; }
    PathBuilder pb{out};
    double stack[64];
    int sp = 0, stems = 0;
    bool open = false, haveWidth = false;
    double x = 0, y = 0;
    auto moveTo = [&](double nx, double ny) {
        x = nx, y = ny;
        pb.Move(float(x), float(y));
        open = true;
    };
    auto lineTo = [&](double nx, double ny) { x = nx, y = ny; pb.Line(float(x), float(y)); };
    auto curveTo = [&](double ax, double ay, double bx, double by, double cx, double cy) {
        pb.Cubic(float(ax), float(ay), float(bx), float(by), float(cx), float(cy));
        x = cx, y = cy;
    };
    struct Frame { std::uint32_t p, end; };
    Frame calls[12];
    int depth = 0;
    std::uint32_t p = start;
    std::uint32_t e = end;
    auto stemHint = [&] { if (sp % 2 && !haveWidth) { haveWidth = true; } stems += sp / 2; sp = 0; };
    for (int guard = 0; guard < 200000; ++guard) {
        if (p >= e) {
            if (depth == 0) { break; }
            --depth, p = calls[depth].p, e = calls[depth].end;
            continue;
        }
        const std::uint8_t b = r.U8(p++);
        if (b >= 32 || b == 28) {
            double v;
            if (b == 28) { v = r.S16(p); p += 2; }
            else if (b <= 246) { v = int(b) - 139; }
            else if (b <= 250) { v = (int(b) - 247) * 256 + r.U8(p) + 108; ++p; }
            else if (b <= 254) { v = -(int(b) - 251) * 256 - r.U8(p) - 108; ++p; }
            else { v = double(std::int32_t(r.U32(p))) / 65536.0; p += 4; }
            if (sp < 64) { stack[sp++] = v; }
            continue;
        }
        switch (b) {
        case 1: case 3: case 18: case 23: stemHint(); break; // hstem vstem hstemhm vstemhm
        case 19: case 20: // hintmask cntrmask (implicit vstems first)
            stemHint();
            p += std::uint32_t((stems + 7) / 8);
            break;
        case 21: if (sp > 2 && !haveWidth) { haveWidth = true; } moveTo(x + stack[sp - 2], y + stack[sp - 1]); sp = 0; break;
        case 22: if (sp > 1 && !haveWidth) { haveWidth = true; } moveTo(x + stack[sp - 1], y); sp = 0; break;
        case 4: if (sp > 1 && !haveWidth) { haveWidth = true; } moveTo(x, y + stack[sp - 1]); sp = 0; break;
        case 5: for (int i = 0; i + 1 < sp; i += 2) { lineTo(x + stack[i], y + stack[i + 1]); } sp = 0; break;
        case 6: case 7: { // hlineto / vlineto: alternate
            bool horiz = b == 6;
            for (int i = 0; i < sp; ++i, horiz = !horiz) { if (horiz) { lineTo(x + stack[i], y); } else { lineTo(x, y + stack[i]); } }
            sp = 0;
            break;
        }
        case 8: for (int i = 0; i + 5 < sp; i += 6) { curveTo(x + stack[i], y + stack[i + 1], x + stack[i] + stack[i + 2], y + stack[i + 1] + stack[i + 3], x + stack[i] + stack[i + 2] + stack[i + 4], y + stack[i + 1] + stack[i + 3] + stack[i + 5]); } sp = 0; break;
        case 24: { // rcurveline
            int i = 0;
            for (; i + 5 < sp - 2; i += 6) { curveTo(x + stack[i], y + stack[i + 1], x + stack[i] + stack[i + 2], y + stack[i + 1] + stack[i + 3], x + stack[i] + stack[i + 2] + stack[i + 4], y + stack[i + 1] + stack[i + 3] + stack[i + 5]); }
            if (i + 1 < sp) { lineTo(x + stack[i], y + stack[i + 1]); }
            sp = 0;
            break;
        }
        case 25: { // rlinecurve
            int i = 0;
            for (; i + 1 < sp - 6; i += 2) { lineTo(x + stack[i], y + stack[i + 1]); }
            if (i + 5 < sp) { curveTo(x + stack[i], y + stack[i + 1], x + stack[i] + stack[i + 2], y + stack[i + 1] + stack[i + 3], x + stack[i] + stack[i + 2] + stack[i + 4], y + stack[i + 1] + stack[i + 3] + stack[i + 5]); }
            sp = 0;
            break;
        }
        case 26: { // vvcurveto
            int i = 0;
            double dx1 = 0;
            if (sp % 2) { dx1 = stack[0], i = 1; }
            for (; i + 3 < sp; i += 4) {
                const double ax = x + dx1, ay = y + stack[i];
                const double bx = ax + stack[i + 1], by = ay + stack[i + 2];
                curveTo(ax, ay, bx, by, bx, by + stack[i + 3]);
                dx1 = 0;
            }
            sp = 0;
            break;
        }
        case 27: { // hhcurveto
            int i = 0;
            double dy1 = 0;
            if (sp % 2) { dy1 = stack[0], i = 1; }
            for (; i + 3 < sp; i += 4) {
                const double ax = x + stack[i], ay = y + dy1;
                const double bx = ax + stack[i + 1], by = ay + stack[i + 2];
                curveTo(ax, ay, bx, by, bx + stack[i + 3], by);
                dy1 = 0;
            }
            sp = 0;
            break;
        }
        case 30: case 31: { // vhcurveto / hvcurveto: alternate start direction
            bool horiz = b == 31;
            int i = 0;
            while (i + 3 < sp) {
                const bool last = sp - i == 5;
                if (horiz) {
                    const double ax = x + stack[i], ay = y;
                    const double bx = ax + stack[i + 1], by = ay + stack[i + 2];
                    const double cy = by + stack[i + 3], cx = bx + (last ? stack[i + 4] : 0);
                    curveTo(ax, ay, bx, by, cx, cy);
                } else {
                    const double ax = x, ay = y + stack[i];
                    const double bx = ax + stack[i + 1], by = ay + stack[i + 2];
                    const double cx = bx + stack[i + 3], cy = by + (last ? stack[i + 4] : 0);
                    curveTo(ax, ay, bx, by, cx, cy);
                }
                i += last ? 5 : 4;
                horiz = !horiz;
            }
            sp = 0;
            break;
        }
        case 10: case 29: { // callsubr / callgsubr
            if (sp < 1 || depth >= 10) { return false; }
            const Index& subrs = b == 10 ? lsubrs : gsubrs;
            const std::int32_t idx = std::int32_t(stack[--sp]) + Bias(subrs.count);
            std::uint32_t ss, se;
            if (idx < 0 || !IndexItem(r, subrs, std::uint32_t(idx), ss, se)) { return false; }
            calls[depth++] = {p, e};
            p = ss, e = se;
            break;
        }
        case 11: // return
            if (depth == 0) { return false; }
            --depth, p = calls[depth].p, e = calls[depth].end;
            break;
        case 14: // endchar
            sp = 0;
            p = e = 0, depth = 0;
            goto done;
        case 12: { // escape
            const std::uint8_t op = r.U8(p++);
            if (op == 35 && sp >= 13) { // flex
                curveTo(x + stack[0], y + stack[1], x + stack[0] + stack[2], y + stack[1] + stack[3], x + stack[0] + stack[2] + stack[4], y + stack[1] + stack[3] + stack[5]);
                curveTo(x + stack[6], y + stack[7], x + stack[6] + stack[8], y + stack[7] + stack[9], x + stack[6] + stack[8] + stack[10], y + stack[7] + stack[9] + stack[11]);
            } else if (op == 34 && sp >= 7) { // hflex
                const double y0 = y;
                curveTo(x + stack[0], y, x + stack[0] + stack[1], y + stack[2], x + stack[0] + stack[1] + stack[3], y + stack[2]);
                curveTo(x + stack[4], y, x + stack[4] + stack[5], y0, x + stack[4] + stack[5] + stack[6], y0);
            } else if (op == 36 && sp >= 9) { // hflex1
                const double y0 = y;
                curveTo(x + stack[0], y + stack[1], x + stack[0] + stack[2], y + stack[1] + stack[3], x + stack[0] + stack[2] + stack[4], y + stack[1] + stack[3]);
                curveTo(x + stack[5], y, x + stack[5] + stack[6], y + stack[7], x + stack[5] + stack[6] + stack[8], y0);
            } else if (op == 37 && sp >= 11) { // flex1
                const double sx = x, sy = y;
                double dx = 0, dy = 0;
                for (int i = 0; i < 10; i += 2) { dx += stack[i], dy += stack[i + 1]; }
                curveTo(x + stack[0], y + stack[1], x + stack[0] + stack[2], y + stack[1] + stack[3], x + stack[0] + stack[2] + stack[4], y + stack[1] + stack[3] + stack[5]);
                const double ax = x + stack[6], ay = y + stack[7], bx = ax + stack[8], by = ay + stack[9];
                if (std::abs(dx) > std::abs(dy)) { curveTo(ax, ay, bx, by, sx + dx + stack[10], sy); }
                else { curveTo(ax, ay, bx, by, sx, sy + dy + stack[10]); }
            }
            sp = 0; // (arithmetic operators are not used by real fonts' outlines: ignored)
            break;
        }
        default: sp = 0; break;
        }
    }
done:
    (void)open;
    return true;
}

} // namespace macro::text
