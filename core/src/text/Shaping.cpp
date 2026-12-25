// OpenType shaping: cmap -> GSUB (substitutions) -> advances -> GPOS (positioning). Covers what Latin, Cyrillic,
// Greek and CJK text and most game fonts use: single / multiple / alternate / ligature / contextual / chained
// substitutions, single / pair / mark-to-base / mark-to-ligature / mark-to-mark / contextual positioning, GDEF glyph
// classes and lookup flags, the old 'kern' table, Arabic-style joining forms, cursive attachment. Not yet: Indic
// reordering, reverse chaining, variable fonts.
#include <algorithm>
#include "macro/core/Utf8.hpp"
#include "OpenTypeInternal.hpp"
#include "macro/core/text/Bidi.hpp"

namespace macro::text {

namespace {
#include "UnicodeCompose.inc"
#include "UnicodeMarks.inc"
/// Combining class + 1 for a non-spacing / enclosing mark (so 0 = not a mark).
int MarkClass(std::uint32_t cp) {
    std::size_t lo = 0, hi = sizeof(kMarks) / sizeof(kMarks[0]);
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (cp < kMarks[mid][0]) { hi = mid; } else if (cp > kMarks[mid][1]) { lo = mid + 1; } else { return int(kMarks[mid][2]) + 1; }
    }
    return 0;
}
std::uint32_t ComposePair(std::uint32_t a, std::uint32_t b) {
    std::size_t lo = 0, hi = sizeof(kCompose) / sizeof(kCompose[0]);
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        const auto& e = kCompose[mid];
        if (e[0] == a && e[1] == b) { return e[2]; }
        if (e[0] < a || (e[0] == a && e[1] < b)) { lo = mid + 1; } else { hi = mid; }
    }
    return 0;
}
/// The combining class canonical ordering sorts by, with HarfBuzz's changes so fonts see marks in the order their
/// lookups expect: Hebrew shin / sin dot and dagesh before the vowel points, Arabic shadda before the other harakat.
int ModifiedCombiningClass(int ccc) {
    static constexpr std::uint8_t kHebrew[17] = {22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26}; // ccc 10..26
    if (ccc >= 10 && ccc <= 26) { return kHebrew[ccc - 10]; }
    if (ccc >= 27 && ccc <= 32) { return ccc + 1; } // Arabic fathatan..kasra make room for shadda
    if (ccc == 33) { return 27; }                    // shadda
    return ccc;
}

bool Decompose(std::uint32_t cp, std::uint32_t& a, std::uint32_t& b) {
    for (const auto& e : kCompose) { // (only for characters the font lacks: rare, so a scan is fine)
        if (e[2] == cp) { a = e[0], b = e[1]; return true; }
    }
    return false;
}
} // namespace

void FontFace::Impl::ParseLayout() {
    gsub = Table(Tag("GSUB"));
    gpos = Table(Tag("GPOS"));
    gdef = Table(Tag("GDEF"));
    if (gdef.size) {
        const Reader r = R();
        auto at = [&](std::uint32_t field) { const std::uint16_t o = r.U16(gdef.offset + field); return o ? gdef.offset + o : 0u; };
        glyphClassDef = at(4);
        markAttachClassDef = at(10);
        if (r.U16(gdef.offset + 2) >= 2) { markGlyphSets = at(12); }
    }
}

namespace {

// Per-glyph feature masks: global features apply everywhere, positional (Arabic joining) ones only to glyphs
// with that form.
constexpr std::uint32_t kGlobalMask = 1;
enum JoinForm : std::uint32_t { kIsol = 2, kFina = 4, kMedi = 8, kInit = 16 };
struct LookupRef { std::uint32_t index, mask; };

struct Glyph {
    std::uint32_t id;
    std::uint32_t cluster;
    std::uint8_t cls = 0;      ///< GDEF class: 1 base, 2 ligature, 3 mark, 4 component (0 = unknown -> base)
    float ax = 0, ay = 0, dx = 0, dy = 0;
    std::int32_t attach = -1;  ///< mark: index of the glyph it attaches to (after GPOS), with anchors below
    float anchorDx = 0, anchorDy = 0; ///< base anchor - mark anchor
    std::uint8_t ligComponents = 1;
    std::int32_t cursiveParent = -1; ///< cursive attachment: the glyph whose y this one follows, plus cursiveDy
    float cursiveDy = 0;
    std::uint8_t unicodeMark = 0; ///< combining class + 1 of the character (0 = not a mark)
    bool ignorable = false;       ///< default-ignorable character (ZWJ, bidi controls...): drawn as nothing
    std::uint32_t mask = kGlobalMask; ///< features that apply to this glyph (bit per positional form, see JoinForm)
};

struct Shaper {
    const FontFace& face;
    const FontFace::Impl& f;
    Reader r;
    std::vector<Glyph>& buf;
    bool gposKernApplied = false;
    bool rtl = false; ///< run direction (cursive attachment depends on it)

    Shaper(const FontFace& fa, std::vector<Glyph>& b) : face(fa), f(fa.Internal()), r(f.R()), buf(b) {}

    // ---- common tables
    std::int32_t Coverage(std::uint32_t at, std::uint32_t glyph) const {
        const std::uint16_t format = r.U16(at);
        if (format == 1) {
            const std::uint16_t n = r.U16(at + 2);
            std::uint32_t lo = 0, hi = n;
            while (lo < hi) {
                const std::uint32_t mid = (lo + hi) / 2;
                const std::uint16_t g = r.U16(at + 4 + 2 * mid);
                if (g == glyph) { return std::int32_t(mid); }
                if (g < glyph) { lo = mid + 1; } else { hi = mid; }
            }
        } else if (format == 2) {
            const std::uint16_t n = r.U16(at + 2);
            std::uint32_t lo = 0, hi = n;
            while (lo < hi) {
                const std::uint32_t mid = (lo + hi) / 2, rec = at + 4 + 6 * mid;
                const std::uint16_t s = r.U16(rec), e = r.U16(rec + 2);
                if (glyph < s) { hi = mid; } else if (glyph > e) { lo = mid + 1; } else { return std::int32_t(r.U16(rec + 4) + (glyph - s)); }
            }
        }
        return -1;
    }
    std::uint16_t ClassOf(std::uint32_t at, std::uint32_t glyph) const {
        if (!at) { return 0; }
        const std::uint16_t format = r.U16(at);
        if (format == 1) {
            const std::uint16_t start = r.U16(at + 2), n = r.U16(at + 4);
            return glyph >= start && glyph < std::uint32_t(start) + n ? r.U16(at + 6 + 2 * (glyph - start)) : 0;
        }
        if (format == 2) {
            const std::uint16_t n = r.U16(at + 2);
            std::uint32_t lo = 0, hi = n;
            while (lo < hi) {
                const std::uint32_t mid = (lo + hi) / 2, rec = at + 4 + 6 * mid;
                const std::uint16_t s = r.U16(rec), e = r.U16(rec + 2);
                if (glyph < s) { hi = mid; } else if (glyph > e) { lo = mid + 1; } else { return r.U16(rec + 4); }
            }
        }
        return 0;
    }

    // ---- lookup flags
    std::uint16_t flags = 0;
    std::uint16_t markFilterSet = 0;
    bool Skip(const Glyph& g) const {
        if (g.cls == 1 && (flags & 2)) { return true; }
        if (g.cls == 2 && (flags & 4)) { return true; }
        if (g.cls == 3) {
            if (flags & 8) { return true; }
            if ((flags & 0x10) && f.markGlyphSets) {
                const std::uint32_t setOff = r.U32(f.markGlyphSets + 4 + 4 * markFilterSet);
                if (!setOff || Coverage(f.markGlyphSets + setOff, g.id) < 0) { return true; }
            } else if ((flags & 0xff00) && f.markAttachClassDef && ClassOf(f.markAttachClassDef, g.id) != (flags >> 8)) {
                return true;
            }
        }
        return false;
    }
    std::int32_t Next(std::int32_t i) const { // next glyph after i that the lookup does not skip
        for (++i; i < std::int32_t(buf.size()); ++i) { if (!Skip(buf[std::size_t(i)])) { return i; } }
        return -1;
    }
    std::int32_t Prev(std::int32_t i) const {
        for (--i; i >= 0; --i) { if (!Skip(buf[std::size_t(i)])) { return i; } }
        return -1;
    }

    // ---- lookups
    bool gposMode = false;
    std::uint32_t lookupList = 0;
    int nesting = 0;

    std::uint32_t LookupAt(std::uint32_t index) const {
        if (index >= r.U16(lookupList)) { return 0; }
        return lookupList + r.U16(lookupList + 2 + 2 * index);
    }

    /// Applies one lookup at buffer position i; returns true if it applied (i may change for substitutions).
    bool ApplyLookupAt(std::uint32_t lookup, std::size_t i) {
        const std::uint16_t type = r.U16(lookup), lflags = r.U16(lookup + 2), n = r.U16(lookup + 4);
        const std::uint16_t savedFlags = flags, savedSet = markFilterSet;
        flags = lflags;
        markFilterSet = (lflags & 0x10) ? r.U16(lookup + 6 + 2 * n) : 0;
        bool applied = false;
        if (!Skip(buf[i])) {
            for (std::uint32_t s = 0; s < n && !applied; ++s) {
                std::uint32_t sub = lookup + r.U16(lookup + 6 + 2 * s);
                std::uint16_t t = type;
                const std::uint16_t ext = gposMode ? 9 : 7;
                if (t == ext) { t = r.U16(sub + 2); sub += r.U32(sub + 4); }
                applied = gposMode ? Position(t, sub, i) : Substitute(t, sub, i);
            }
        }
        flags = savedFlags, markFilterSet = savedSet;
        return applied;
    }

    void ApplyLookup(std::uint32_t lookup, std::uint32_t mask = ~0u) {
        for (std::size_t i = 0; i < buf.size(); ++i) {
            if (!(buf[i].mask & mask)) { continue; }
            const std::size_t before = buf.size();
            if (ApplyLookupAt(lookup, i) && buf.size() > before) { i += buf.size() - before; } // past inserted glyphs
        }
    }

    // contexts: positions of the matched input sequence, then nested lookups at those positions
    bool ApplyNested(std::vector<std::int32_t> positions, std::uint32_t records, std::uint16_t count) {
        if (++nesting > 6) { --nesting; return false; }
        for (std::uint32_t k = 0; k < count; ++k) {
            const std::uint16_t seq = r.U16(records + 4 * k), lk = r.U16(records + 4 * k + 2);
            if (seq >= positions.size()) { continue; }
            const std::size_t before = buf.size();
            const std::uint32_t at = LookupAt(lk);
            if (at) { ApplyLookupAt(at, std::size_t(positions[seq])); }
            const std::int64_t delta = std::int64_t(buf.size()) - std::int64_t(before);
            if (delta) { for (std::size_t q = seq + 1; q < positions.size(); ++q) { positions[q] = std::int32_t(positions[q] + delta); } }
        }
        --nesting;
        return true;
    }
    // match helpers: `test(k, glyph)` for the k-th element of a sequence
    template <typename Test> bool MatchForward(std::size_t i, std::uint32_t count, Test test, std::vector<std::int32_t>* positions) {
        std::int32_t p = std::int32_t(i);
        if (positions) { positions->assign(1, p); }
        for (std::uint32_t k = 0; k < count; ++k) {
            p = Next(p);
            if (p < 0 || !test(k, buf[std::size_t(p)].id)) { return false; }
            if (positions) { positions->push_back(p); }
        }
        return true;
    }
    template <typename Test> bool MatchBack(std::size_t i, std::uint32_t count, Test test) {
        std::int32_t p = std::int32_t(i);
        for (std::uint32_t k = 0; k < count; ++k) {
            p = Prev(p);
            if (p < 0 || !test(k, buf[std::size_t(p)].id)) { return false; }
        }
        return true;
    }
    std::int32_t LastOf(const std::vector<std::int32_t>& pos) const { return pos.empty() ? -1 : pos.back(); }

    bool Context(std::uint16_t type, std::uint32_t sub, std::size_t i) { // GSUB 5/6, GPOS 7/8
        const bool chained = (gposMode ? type == 8 : type == 6);
        const std::uint16_t format = r.U16(sub);
        const std::uint32_t g = buf[i].id;
        std::vector<std::int32_t> positions;
        if (format == 1 || format == 2) {
            std::uint32_t inputClassDef = 0, backClassDef = 0, aheadClassDef = 0;
            std::uint32_t setCount, sets;
            if (format == 1) {
                if (Coverage(sub + r.U16(sub + 2), g) < 0) { return false; }
                setCount = r.U16(sub + 4), sets = sub + 6;
            } else {
                if (Coverage(sub + r.U16(sub + 2), g) < 0) { return false; }
                if (chained) {
                    backClassDef = sub + r.U16(sub + 4), inputClassDef = sub + r.U16(sub + 6), aheadClassDef = sub + r.U16(sub + 8);
                    setCount = r.U16(sub + 10), sets = sub + 12;
                } else {
                    inputClassDef = sub + r.U16(sub + 4);
                    setCount = r.U16(sub + 6), sets = sub + 8;
                }
            }
            const std::uint32_t key = format == 1 ? std::uint32_t(Coverage(sub + r.U16(sub + 2), g)) : ClassOf(inputClassDef, g);
            if (key >= setCount) { return false; }
            const std::uint16_t setOff = r.U16(sets + 2 * key);
            if (!setOff) { return false; }
            const std::uint32_t set = sub + setOff;
            const std::uint16_t rules = r.U16(set);
            for (std::uint32_t k = 0; k < rules; ++k) {
                std::uint32_t rule = set + r.U16(set + 2 + 2 * k);
                auto matchValue = [&](std::uint32_t classDef) {
                    return [this, classDef, format](std::uint16_t want, std::uint32_t glyph) {
                        return format == 1 ? glyph == want : ClassOf(classDef, glyph) == want;
                    };
                };
                if (chained) {
                    const std::uint16_t back = r.U16(rule);
                    const std::uint32_t backArr = rule + 2;
                    const std::uint16_t input = r.U16(backArr + 2 * back);
                    const std::uint32_t inArr = backArr + 2 * back + 2;
                    const std::uint16_t ahead = r.U16(inArr + 2 * (input ? input - 1u : 0u));
                    const std::uint32_t aheadArr = inArr + 2 * (input ? input - 1u : 0u) + 2;
                    const std::uint16_t lookups = r.U16(aheadArr + 2 * ahead);
                    const std::uint32_t recs = aheadArr + 2 * ahead + 2;
                    auto mb = matchValue(backClassDef), mi = matchValue(inputClassDef), ma = matchValue(aheadClassDef);
                    if (!input) { continue; }
                    if (!MatchForward(i, input - 1u, [&](std::uint32_t q, std::uint32_t gl) { return mi(r.U16(inArr + 2 * q), gl); }, &positions)) { continue; }
                    if (!MatchBack(i, back, [&](std::uint32_t q, std::uint32_t gl) { return mb(r.U16(backArr + 2 * q), gl); })) { continue; }
                    if (!MatchForward(std::size_t(LastOf(positions)), ahead, [&](std::uint32_t q, std::uint32_t gl) { return ma(r.U16(aheadArr + 2 * q), gl); }, nullptr)) { continue; }
                    return ApplyNested(positions, recs, lookups);
                }
                const std::uint16_t input = r.U16(rule), lookups = r.U16(rule + 2);
                const std::uint32_t inArr = rule + 4;
                auto mi = matchValue(inputClassDef);
                if (!input) { continue; }
                if (!MatchForward(i, input - 1u, [&](std::uint32_t q, std::uint32_t gl) { return mi(r.U16(inArr + 2 * q), gl); }, &positions)) { continue; }
                return ApplyNested(positions, inArr + 2 * (input - 1u), lookups);
            }
            return false;
        }
        if (format == 3) {
            if (chained) {
                const std::uint16_t back = r.U16(sub + 2);
                const std::uint32_t backArr = sub + 4;
                const std::uint16_t input = r.U16(backArr + 2 * back);
                const std::uint32_t inArr = backArr + 2 * back + 2;
                const std::uint16_t ahead = r.U16(inArr + 2 * input);
                const std::uint32_t aheadArr = inArr + 2 * input + 2;
                const std::uint16_t lookups = r.U16(aheadArr + 2 * ahead);
                const std::uint32_t recs = aheadArr + 2 * ahead + 2;
                if (!input || Coverage(sub + r.U16(inArr), g) < 0) { return false; }
                if (!MatchForward(i, input - 1u, [&](std::uint32_t q, std::uint32_t gl) { return Coverage(sub + r.U16(inArr + 2 * (q + 1)), gl) >= 0; }, &positions)) { return false; }
                if (!MatchBack(i, back, [&](std::uint32_t q, std::uint32_t gl) { return Coverage(sub + r.U16(backArr + 2 * q), gl) >= 0; })) { return false; }
                if (!MatchForward(std::size_t(LastOf(positions)), ahead, [&](std::uint32_t q, std::uint32_t gl) { return Coverage(sub + r.U16(aheadArr + 2 * q), gl) >= 0; }, nullptr)) { return false; }
                return ApplyNested(positions, recs, lookups);
            }
            const std::uint16_t input = r.U16(sub + 2), lookups = r.U16(sub + 4);
            const std::uint32_t covArr = sub + 6;
            if (!input || Coverage(sub + r.U16(covArr), g) < 0) { return false; }
            if (!MatchForward(i, input - 1u, [&](std::uint32_t q, std::uint32_t gl) { return Coverage(sub + r.U16(covArr + 2 * (q + 1)), gl) >= 0; }, &positions)) { return false; }
            return ApplyNested(positions, covArr + 2 * input, lookups);
        }
        return false;
    }

    // ---- GSUB
    std::uint8_t ClassFor(std::uint32_t glyph) const { return f.glyphClassDef ? std::uint8_t(ClassOf(f.glyphClassDef, glyph)) : 0; }
    void SetGlyph(Glyph& gl, std::uint32_t id) { gl.id = id; if (f.glyphClassDef) { gl.cls = ClassFor(id); } }

    bool Substitute(std::uint16_t type, std::uint32_t sub, std::size_t i) {
        const std::uint32_t g = buf[i].id;
        switch (type) {
        case 1: {
            const std::int32_t c = Coverage(sub + r.U16(sub + 2), g);
            if (c < 0) { return false; }
            if (r.U16(sub) == 1) { SetGlyph(buf[i], std::uint16_t(g + std::uint32_t(r.S16(sub + 4)))); }
            else { if (std::uint32_t(c) >= r.U16(sub + 4)) { return false; } SetGlyph(buf[i], r.U16(sub + 6 + 2 * std::uint32_t(c))); }
            return true;
        }
        case 2: case 3: {
            const std::int32_t c = Coverage(sub + r.U16(sub + 2), g);
            if (c < 0 || std::uint32_t(c) >= r.U16(sub + 4)) { return false; }
            const std::uint32_t seq = sub + r.U16(sub + 6 + 2 * std::uint32_t(c));
            const std::uint16_t count = r.U16(seq);
            if (count == 0) { if (type == 2) { buf.erase(buf.begin() + std::ptrdiff_t(i)); return true; } return false; }
            if (type == 3) { SetGlyph(buf[i], r.U16(seq + 2)); return true; } // alternate: the first one
            Glyph base = buf[i];
            SetGlyph(buf[i], r.U16(seq + 2));
            for (std::uint32_t k = 1; k < count; ++k) {
                Glyph extra = base;
                SetGlyph(extra, r.U16(seq + 2 + 2 * k));
                buf.insert(buf.begin() + std::ptrdiff_t(i + k), extra);
            }
            return true;
        }
        case 4: {
            const std::int32_t c = Coverage(sub + r.U16(sub + 2), g);
            if (c < 0 || std::uint32_t(c) >= r.U16(sub + 4)) { return false; }
            const std::uint32_t set = sub + r.U16(sub + 6 + 2 * std::uint32_t(c));
            const std::uint16_t ligs = r.U16(set);
            for (std::uint32_t k = 0; k < ligs; ++k) {
                const std::uint32_t lig = set + r.U16(set + 2 + 2 * k);
                const std::uint16_t ligGlyph = r.U16(lig), comps = r.U16(lig + 2);
                if (comps == 0) { continue; }
                std::vector<std::int32_t> positions;
                if (!MatchForward(i, comps - 1u, [&](std::uint32_t q, std::uint32_t gl) { return gl == r.U16(lig + 4 + 2 * q); }, &positions)) { continue; }
                std::uint32_t cluster = buf[i].cluster;
                for (std::int32_t p : positions) { cluster = std::min(cluster, buf[std::size_t(p)].cluster); }
                SetGlyph(buf[i], ligGlyph);
                buf[i].cluster = cluster;
                buf[i].ligComponents = std::uint8_t(std::min<std::uint16_t>(comps, 255));
                if (!f.glyphClassDef) { buf[i].cls = 2; }
                for (std::size_t q = positions.size(); q-- > 1;) { buf.erase(buf.begin() + positions[q]); } // (skipped marks stay)
                return true;
            }
            return false;
        }
        case 5: case 6: return Context(type, sub, i);
        default: return false; // 8 (reverse chaining): not supported
        }
    }

    // ---- GPOS
    struct Value { float x = 0, y = 0, ax = 0, ay = 0; };
    static int ValueSize(std::uint16_t format) { int n = 0; for (int b = 0; b < 8; ++b) { n += (format >> b) & 1; } return n * 2; }
    Value ReadValue(std::uint32_t at, std::uint16_t format) const {
        Value v;
        if (format & 1) { v.x = r.S16(at); at += 2; }
        if (format & 2) { v.y = r.S16(at); at += 2; }
        if (format & 4) { v.ax = r.S16(at); at += 2; }
        if (format & 8) { v.ay = r.S16(at); at += 2; }
        return v; // (device tables / variation indices ignored)
    }
    static void AddValue(Glyph& g, const Value& v) { g.dx += v.x, g.dy += v.y, g.ax += v.ax, g.ay += v.ay; }
    void Anchor(std::uint32_t at, float& x, float& y) const { x = r.S16(at + 2), y = r.S16(at + 4); }

    bool Position(std::uint16_t type, std::uint32_t sub, std::size_t i) {
        const std::uint32_t g = buf[i].id;
        const std::uint16_t format = r.U16(sub);
        switch (type) {
        case 1: {
            const std::int32_t c = Coverage(sub + r.U16(sub + 2), g);
            if (c < 0) { return false; }
            const std::uint16_t vf = r.U16(sub + 4);
            AddValue(buf[i], ReadValue(format == 1 ? sub + 6 : sub + 8 + std::uint32_t(c) * std::uint32_t(ValueSize(vf)), vf));
            return true;
        }
        case 2: {
            const std::int32_t c = Coverage(sub + r.U16(sub + 2), g);
            if (c < 0) { return false; }
            const std::int32_t j = Next(std::int32_t(i));
            if (j < 0) { return false; }
            const std::uint32_t g2 = buf[std::size_t(j)].id;
            const std::uint16_t vf1 = r.U16(sub + 4), vf2 = r.U16(sub + 6);
            const int s1 = ValueSize(vf1), s2 = ValueSize(vf2);
            if (format == 1) {
                if (std::uint32_t(c) >= r.U16(sub + 8)) { return false; }
                const std::uint32_t set = sub + r.U16(sub + 10 + 2 * std::uint32_t(c));
                const std::uint16_t count = r.U16(set);
                const std::uint32_t recSize = 2 + std::uint32_t(s1 + s2);
                std::uint32_t lo = 0, hi = count;
                while (lo < hi) {
                    const std::uint32_t mid = (lo + hi) / 2, rec = set + 2 + mid * recSize;
                    const std::uint16_t second = r.U16(rec);
                    if (second == g2) {
                        AddValue(buf[i], ReadValue(rec + 2, vf1));
                        AddValue(buf[std::size_t(j)], ReadValue(rec + 2 + std::uint32_t(s1), vf2));
                        return true;
                    }
                    if (second < g2) { lo = mid + 1; } else { hi = mid; }
                }
                return false;
            }
            if (format == 2) {
                const std::uint32_t cd1 = sub + r.U16(sub + 8), cd2 = sub + r.U16(sub + 10);
                const std::uint16_t n1 = r.U16(sub + 12), n2 = r.U16(sub + 14);
                const std::uint16_t c1 = ClassOf(cd1, g), c2 = ClassOf(cd2, g2);
                if (c1 >= n1 || c2 >= n2) { return false; }
                const std::uint32_t rec = sub + 16 + (std::uint32_t(c1) * n2 + c2) * std::uint32_t(s1 + s2);
                AddValue(buf[i], ReadValue(rec, vf1));
                AddValue(buf[std::size_t(j)], ReadValue(rec + std::uint32_t(s1), vf2));
                return true;
            }
            return false;
        }
        case 4: case 5: case 6: { // mark to base / ligature / mark
            const std::int32_t mc = Coverage(sub + r.U16(sub + 2), g);
            if (mc < 0 || buf[i].cls != 3) { return false; }
            // the glyph it attaches to: the previous base / ligature (marks skipped), or for mark-to-mark the previous mark
            std::int32_t j = std::int32_t(i) - 1;
            if (type == 6) { if (j < 0 || buf[std::size_t(j)].cls != 3) { return false; } }
            else { while (j >= 0 && buf[std::size_t(j)].cls == 3) { --j; } }
            if (j < 0) { return false; }
            const std::int32_t bc = Coverage(sub + r.U16(sub + 4), buf[std::size_t(j)].id);
            if (bc < 0) { return false; }
            const std::uint16_t classCount = r.U16(sub + 6);
            const std::uint32_t markArray = sub + r.U16(sub + 8), baseArray = sub + r.U16(sub + 10);
            const std::uint32_t markRec = markArray + 2 + 4 * std::uint32_t(mc);
            const std::uint16_t markClass = r.U16(markRec);
            if (markClass >= classCount) { return false; }
            float mx, my, bx, by;
            Anchor(markArray + r.U16(markRec + 2), mx, my);
            std::uint32_t anchorOff;
            std::uint32_t anchorBase;
            if (type == 5) { // the ligature's last component
                const std::uint32_t ligAttach = baseArray + r.U16(baseArray + 2 + 2 * std::uint32_t(bc));
                const std::uint16_t comps = r.U16(ligAttach);
                if (!comps) { return false; }
                const std::uint32_t compRec = ligAttach + 2 + (std::uint32_t(comps) - 1) * classCount * 2;
                anchorOff = r.U16(compRec + 2 * markClass), anchorBase = ligAttach;
            } else {
                const std::uint32_t baseRec = baseArray + 2 + std::uint32_t(bc) * classCount * 2;
                anchorOff = r.U16(baseRec + 2 * markClass), anchorBase = baseArray;
            }
            if (!anchorOff) { return false; }
            Anchor(anchorBase + anchorOff, bx, by);
            buf[i].attach = j, buf[i].anchorDx = bx - mx, buf[i].anchorDy = by - my;
            return true;
        }
        case 3: { // cursive: this glyph's entry anchor meets the previous glyph's exit anchor (as HarfBuzz places them)
            const std::uint32_t cov = sub + r.U16(sub + 2);
            const std::int32_t c = Coverage(cov, g);
            if (c < 0) { return false; }
            const std::uint16_t entry = r.U16(sub + 6 + 4 * std::uint32_t(c));
            if (!entry) { return false; }
            const std::int32_t pi = Prev(std::int32_t(i));
            if (pi < 0) { return false; }
            const std::size_t p = std::size_t(pi);
            const std::int32_t pc = Coverage(cov, buf[p].id);
            if (pc < 0) { return false; }
            const std::uint16_t exit = r.U16(sub + 6 + 4 * std::uint32_t(pc) + 2);
            if (!exit) { return false; }
            float exitX, exitY, entryX, entryY;
            Anchor(sub + exit, exitX, exitY);
            Anchor(sub + entry, entryX, entryY);
            Glyph &a = buf[p], &b = buf[i];
            if (!rtl) {
                a.ax = exitX + a.dx;
                const float d = entryX + b.dx;
                b.ax -= d, b.dx -= d;
            } else {
                const float d = exitX + a.dx;
                a.ax -= d, a.dx -= d;
                b.ax = entryX + b.dx;
            }
            float dy = entryY - exitY;
            std::size_t child = p, parent = i; // RightToLeft flag: the earlier glyph hangs off the later one
            if (!(flags & 1)) { child = i, parent = p, dy = -dy; }
            if (buf[parent].cursiveParent == std::int32_t(child)) { buf[parent].cursiveParent = -1; } // no cycles
            buf[child].cursiveParent = std::int32_t(parent), buf[child].cursiveDy = dy;
            return true;
        }
        case 7: case 8: return Context(type, sub, i);
        default: return false;
        }
    }

    // ---- features
    /// The lookups of the features in a stage, in lookup order, each with the glyph mask it applies to.
    std::vector<LookupRef> Lookups(Span table, std::uint32_t script, std::uint32_t lang, const std::vector<std::uint32_t>& features,
                                   std::uint32_t (*maskOf)(std::uint32_t tag) = nullptr) const {
        std::vector<LookupRef> out;
        if (!table.size) { return out; }
        const std::uint32_t base = table.offset;
        const std::uint32_t scriptList = base + r.U16(base + 4), featureList = base + r.U16(base + 6);
        auto findScript = [&](std::uint32_t tag) -> std::uint32_t {
            const std::uint16_t n = r.U16(scriptList);
            for (std::uint32_t k = 0; k < n; ++k) {
                if (r.U32(scriptList + 2 + 6 * k) == tag) { return scriptList + r.U16(scriptList + 6 + 6 * k); }
            }
            return 0;
        };
        std::uint32_t s = script ? findScript(script) : 0;
        if (!s) { s = findScript(Tag("DFLT")); }
        if (!s) { s = findScript(Tag("latn")); }
        if (!s) { return out; }
        std::uint32_t langSys = r.U16(s) ? s + r.U16(s) : 0;
        if (lang) {
            const std::uint16_t n = r.U16(s + 2);
            for (std::uint32_t k = 0; k < n; ++k) { if (r.U32(s + 4 + 6 * k) == lang) { langSys = s + r.U16(s + 8 + 6 * k); } }
        }
        if (!langSys) { return out; }
        const std::uint16_t required = r.U16(langSys + 2), count = r.U16(langSys + 4);
        auto addFeature = [&](std::uint16_t fi, bool force) {
            if (fi >= r.U16(featureList)) { return; }
            const std::uint32_t tag = r.U32(featureList + 2 + 6 * fi);
            if (!force && std::find(features.begin(), features.end(), tag) == features.end()) { return; }
            const std::uint32_t feat = featureList + r.U16(featureList + 6 + 6 * fi);
            const std::uint16_t lc = r.U16(feat + 2);
            const std::uint32_t mask = force || !maskOf ? kGlobalMask : maskOf(tag);
            for (std::uint32_t k = 0; k < lc; ++k) { out.push_back({r.U16(feat + 4 + 2 * k), mask}); }
        };
        if (required != 0xffff) { addFeature(required, true); }
        for (std::uint32_t k = 0; k < count; ++k) { addFeature(r.U16(langSys + 6 + 2 * k), false); }
        std::sort(out.begin(), out.end(), [](const LookupRef& a, const LookupRef& b) { return a.index < b.index; });
        std::vector<LookupRef> merged; // one entry per lookup; masks of features sharing it are combined
        for (const LookupRef& l : out) {
            if (!merged.empty() && merged.back().index == l.index) { merged.back().mask |= l.mask; } else { merged.push_back(l); }
        }
        return merged;
    }

    void Run(Span table, bool positioning, const std::vector<LookupRef>& lookups) {
        if (!table.size) { return; }
        gposMode = positioning;
        lookupList = table.offset + r.U16(table.offset + 8);
        for (const LookupRef& l : lookups) {
            const std::uint32_t at = LookupAt(l.index);
            if (at) { ApplyLookup(at, l.mask); }
        }
    }
};

std::uint32_t GuessScript(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const std::uint32_t cp = std::uint32_t(DecodeUtf8(text, i));
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0xc0 && cp < 0x250)) { return Tag("latn"); }
        if (cp >= 0x370 && cp < 0x400) { return Tag("grek"); }
        if (cp >= 0x400 && cp < 0x530) { return Tag("cyrl"); }
        if (cp >= 0x590 && cp < 0x600) { return Tag("hebr"); }
        if (cp >= 0x600 && cp < 0x700) { return Tag("arab"); }
        if (cp >= 0x900 && cp < 0x980) { return Tag("dev2"); }
        if (cp >= 0xe00 && cp < 0xe80) { return Tag("thai"); }
        if (cp >= 0xac00 && cp < 0xd7b0) { return Tag("hang"); }
        if (cp >= 0x3040 && cp < 0x3100) { return Tag("kana"); }
        if (cp >= 0x4e00 && cp < 0xa000) { return Tag("hani"); }
    }
    return 0;
}

bool DefaultIgnorable(std::uint32_t cp) {
    return cp == 0xad || cp == 0x34f || cp == 0x61c || (cp >= 0x115f && cp <= 0x1160) || (cp >= 0x17b4 && cp <= 0x17b5) ||
           (cp >= 0x180b && cp <= 0x180f) || (cp >= 0x200b && cp <= 0x200f) || (cp >= 0x202a && cp <= 0x202e) ||
           (cp >= 0x2060 && cp <= 0x206f) || cp == 0x3164 || (cp >= 0xfe00 && cp <= 0xfe0f) || cp == 0xfeff || cp == 0xffa0 ||
           (cp >= 0x1bca0 && cp <= 0x1bca3) || (cp >= 0x1d173 && cp <= 0x1d17a) || (cp >= 0xe0000 && cp <= 0xe0fff);
}

std::uint32_t ArabicMask(std::uint32_t tag) {
    if (tag == Tag("isol")) { return kIsol; }
    if (tag == Tag("fina")) { return kFina; }
    if (tag == Tag("medi")) { return kMedi; }
    if (tag == Tag("init")) { return kInit; }
    return kGlobalMask;
}

/// Joining forms (Arabic, Syriac, N'Ko, Mongolian...): a character joins the one before it when it is right- or
/// dual-joining (or join-causing) and that one is left- or dual-joining (or join-causing); transparent characters
/// (most marks) are passed over.
void JoiningMasks(const std::vector<std::uint32_t>& cps, std::vector<std::uint32_t>& masks) {
    enum { U, R, L, D, C, T };
    const std::size_t n = cps.size();
    std::vector<std::uint8_t> jt(n);
    for (std::size_t i = 0; i < n; ++i) { jt[i] = JoiningType(cps[i]); }
    masks.assign(n, kGlobalMask);
    auto joinsLeft = [](std::uint8_t t) { return t == L || t == D || t == C; };   // can join to the following character
    auto joinsRight = [](std::uint8_t t) { return t == R || t == D || t == C; };  // can join to the preceding character
    std::int64_t prev = -1;
    for (std::size_t i = 0; i < n; ++i) {
        if (jt[i] == T) { continue; }
        std::size_t next = i + 1;
        while (next < n && jt[next] == T) { ++next; }
        const bool before = prev >= 0 && joinsLeft(jt[std::size_t(prev)]) && joinsRight(jt[i]);
        const bool after = next < n && joinsLeft(jt[i]) && joinsRight(jt[next]);
        if (jt[i] == R || jt[i] == L || jt[i] == D) {
            masks[i] |= before && after ? kMedi : before ? kFina : after ? kInit : kIsol;
        }
        prev = std::int64_t(i);
    }
}

} // namespace

void Shape(const FontFace& face, std::string_view utf8, std::vector<ShapedGlyph>& out, const ShapeOptions& options) {
    out.clear();
    std::vector<Glyph> buf;
    // decode UTF-8 (invalid bytes -> U+FFFD)
    struct Char { std::uint32_t cp, cluster; };
    std::vector<Char> chars;
    for (std::size_t i = 0; i < utf8.size();) {
        const std::uint32_t at = std::uint32_t(i);
        chars.push_back({std::uint32_t(DecodeUtf8(utf8, i)), at});
    }
    // normalisation as HarfBuzz does it: decompose what the font lacks, compose what it has (é rather than e + ´)
    for (std::size_t i = 0; i < chars.size(); ++i) {
        std::uint32_t a, b;
        std::uint32_t a2, b2;
        if (!face.GlyphIndex(chars[i].cp) && Decompose(chars[i].cp, a, b) && face.GlyphIndex(b) &&
            (face.GlyphIndex(a) || (Decompose(a, a2, b2) && face.GlyphIndex(a2) && face.GlyphIndex(b2)))) {
            chars[i].cp = a;
            chars.insert(chars.begin() + std::ptrdiff_t(i + 1), {b, chars[i].cluster});
            --i; // a may decompose further
        }
    }
    // canonical ordering of each run of marks (stable, by modified combining class); moved marks share one cluster
    for (std::size_t i = 0; i < chars.size();) {
        if (!MarkClass(chars[i].cp)) { ++i; continue; }
        std::size_t end = i;
        while (end < chars.size() && MarkClass(chars[end].cp)) { ++end; }
        if (end - i > 1) {
            auto key = [](const Char& c) { return ModifiedCombiningClass(MarkClass(c.cp) - 1); };
            if (!std::is_sorted(chars.begin() + std::ptrdiff_t(i), chars.begin() + std::ptrdiff_t(end), [&](const Char& a, const Char& b) { return key(a) < key(b); })) {
                std::stable_sort(chars.begin() + std::ptrdiff_t(i), chars.begin() + std::ptrdiff_t(end), [&](const Char& a, const Char& b) { return key(a) < key(b); });
                std::uint32_t first = chars[i].cluster;
                for (std::size_t k = i; k < end; ++k) { first = std::min(first, chars[k].cluster); }
                for (std::size_t k = i; k < end; ++k) { chars[k].cluster = first; }
            }
        }
        i = end;
    }
    for (std::size_t i = 1; i < chars.size();) {
        const std::uint32_t composed = ComposePair(chars[i - 1].cp, chars[i].cp);
        if (composed && face.GlyphIndex(composed)) {
            chars[i - 1].cp = composed;
            chars.erase(chars.begin() + std::ptrdiff_t(i));
        } else {
            ++i;
        }
    }
    if (options.rtl) { // mirrored brackets and the like (U+0028 -> U+0029) where the font has the mirror
        for (Char& c : chars) {
            const std::uint32_t m = BidiMirror(c.cp);
            if (m != c.cp && face.GlyphIndex(m)) { c.cp = m; }
        }
    }
    const std::uint32_t script = options.script ? options.script : GuessScript(utf8);
    const bool joining = script == Tag("arab") || script == Tag("syrc") || script == Tag("nko ") || script == Tag("mong");
    std::vector<std::uint32_t> masks;
    if (joining) {
        std::vector<std::uint32_t> cps;
        cps.reserve(chars.size());
        for (const Char& c : chars) { cps.push_back(c.cp); }
        JoiningMasks(cps, masks);
    }
    for (std::size_t ci = 0; ci < chars.size(); ++ci) {
        const Char& c = chars[ci];
        Glyph g{};
        if (joining) { g.mask = masks[ci]; }
        g.ignorable = DefaultIgnorable(c.cp);
        g.id = face.GlyphIndex(c.cp);
        g.cluster = c.cluster;
        g.unicodeMark = std::uint8_t(std::min(MarkClass(c.cp), 255));
        buf.push_back(g);
    }
    Shaper sh(face, buf);
    sh.rtl = options.rtl;
    const FontFace::Impl& fi = face.Internal();
    for (Glyph& g : buf) { g.cls = fi.glyphClassDef ? sh.ClassFor(g.id) : (g.unicodeMark ? 3 : 1); } // no GDEF: classes from Unicode
    auto featureSet = [&](std::initializer_list<std::uint32_t> defaults) {
        std::vector<std::uint32_t> fs(defaults);
        for (const auto& [tag, on] : options.features) {
            if (on) { fs.push_back(tag); } else { fs.erase(std::remove(fs.begin(), fs.end(), tag), fs.end()); }
        }
        return fs;
    };
    // substitutions
    std::vector<std::uint32_t> gsubFeatures = featureSet({Tag("ccmp"), Tag("locl"), Tag("rlig"), Tag("calt"), Tag("rclt")});
    if (options.ligatures) { gsubFeatures.push_back(Tag("liga")); gsubFeatures.push_back(Tag("clig")); }
    for (const auto& [tag, on] : options.features) { if (!on) { gsubFeatures.erase(std::remove(gsubFeatures.begin(), gsubFeatures.end(), tag), gsubFeatures.end()); } }
    const FontFace::Impl& f = face.Internal();
    if (joining) { // HarfBuzz's Arabic stages: each positional feature fully before the next, then the rest
        auto erased = [&](std::uint32_t tag) {
            return std::find_if(options.features.begin(), options.features.end(), [&](const auto& p) { return p.first == tag && !p.second; }) != options.features.end();
        };
        const std::vector<std::uint32_t> first{Tag("stch"), Tag("ccmp"), Tag("locl")};
        std::vector<std::uint32_t> stage;
        for (std::uint32_t t : first) { if (!erased(t)) { stage.push_back(t); } }
        sh.Run(f.gsub, false, sh.Lookups(f.gsub, script, options.language, stage));
        for (std::uint32_t form : {Tag("isol"), Tag("fina"), Tag("fin2"), Tag("fin3"), Tag("medi"), Tag("med2"), Tag("init"), Tag("rlig")}) {
            if (erased(form)) { continue; }
            sh.Run(f.gsub, false, sh.Lookups(f.gsub, script, options.language, {form}, ArabicMask));
        }
        std::vector<std::uint32_t> rest;
        for (std::uint32_t t : gsubFeatures) {
            if (std::find(first.begin(), first.end(), t) == first.end() && t != Tag("rlig")) { rest.push_back(t); }
        }
        if (!erased(Tag("calt"))) { sh.Run(f.gsub, false, sh.Lookups(f.gsub, script, options.language, {Tag("calt")})); }
        rest.erase(std::remove(rest.begin(), rest.end(), Tag("calt")), rest.end());
        if (!erased(Tag("mset"))) { rest.push_back(Tag("mset")); }
        sh.Run(f.gsub, false, sh.Lookups(f.gsub, script, options.language, rest));
    } else {
        sh.Run(f.gsub, false, sh.Lookups(f.gsub, script, options.language, gsubFeatures));
    }
    // default-ignorables that survived substitution become an invisible space (as HarfBuzz does), or go
    const std::uint32_t space = face.GlyphIndex(' ');
    for (std::size_t i = 0; i < buf.size();) {
        if (!buf[i].ignorable) { ++i; continue; }
        if (space) { buf[i].id = space, buf[i].cls = 1, ++i; } else { buf.erase(buf.begin() + std::ptrdiff_t(i)); }
    }
    // advances, then positioning
    for (Glyph& g : buf) { g.ax = g.ignorable ? 0.0f : face.Advance(g.id); }
    std::vector<std::uint32_t> gposFeatures = featureSet({Tag("mark"), Tag("mkmk"), Tag("dist"), Tag("abvm"), Tag("blwm"), Tag("curs")});
    bool kernFromGpos = false;
    if (options.kerning) {
        gposFeatures.push_back(Tag("kern"));
        kernFromGpos = !sh.Lookups(f.gpos, script, options.language, {Tag("kern")}).empty();
    }
    for (const auto& [tag, on] : options.features) { if (!on) { gposFeatures.erase(std::remove(gposFeatures.begin(), gposFeatures.end(), tag), gposFeatures.end()); } }
    const bool gposMarks = !sh.Lookups(f.gpos, script, options.language, {Tag("mark")}).empty();
    sh.Run(f.gpos, true, sh.Lookups(f.gpos, script, options.language, gposFeatures));
    // cursive chains: each glyph's y follows its parent's (resolved root first; depth bounded by the buffer)
    for (std::size_t i = 0; i < buf.size(); ++i) {
        if (buf[i].cursiveParent < 0) { continue; }
        float dy = 0;
        std::size_t at = i, steps = 0;
        while (buf[at].cursiveParent >= 0 && steps++ < buf.size()) { dy += buf[at].cursiveDy; at = std::size_t(buf[at].cursiveParent); }
        buf[i].dy = dy + buf[at].dy; // (a cursive child's own y offset is replaced, as in HarfBuzz)
    }
    for (Glyph& g : buf) { if (g.cls == 3 || g.ignorable) { g.ax = 0, g.ay = 0; } } // marks take no space (placed by GPOS anchors)
    if (!gposMarks) { // no mark positioning in the font: centre marks over / under their base by combining class
        const float gap = float(face.unitsPerEm) / 16.0f;
        float above = 0, below = 0;
        std::int32_t base = -1;
        GlyphBounds bb;
        for (std::size_t i = 0; i < buf.size(); ++i) {
            Glyph& g = buf[i];
            if (g.cls != 3) {
                base = std::int32_t(i), bb = face.Bounds(g.id);
                above = bb.empty ? 0 : bb.y1, below = bb.empty ? 0 : bb.y0;
                continue;
            }
            if (base < 0 || g.attach >= 0 || !g.unicodeMark) { continue; }
            const GlyphBounds mb = face.Bounds(g.id);
            if (mb.empty) { continue; }
            const int ccc = g.unicodeMark - 1;
            const bool isBelow = ccc == 202 || ccc == 218 || ccc == 220 || ccc == 222 || ccc == 233;
            const float baseCx = bb.empty ? buf[std::size_t(base)].ax * 0.5f : (bb.x0 + bb.x1) * 0.5f;
            g.attach = base;
            g.anchorDx = baseCx - (mb.x0 + mb.x1) * 0.5f;
            if (isBelow) { g.anchorDy = below - gap - mb.y1; below -= gap + (mb.y1 - mb.y0); }
            else { g.anchorDy = above + gap - mb.y0; above += gap + (mb.y1 - mb.y0); }
        }
    }
    if (options.kerning && !kernFromGpos && f.kern.size) {
        for (std::size_t i = 0; i + 1 < buf.size(); ++i) { buf[i].ax += face.KernTable(buf[i].id, buf[i + 1].id); }
    }
    // output order, then mark offsets from the pen positions of mark and base
    std::vector<std::size_t> order(buf.size());
    for (std::size_t i = 0; i < order.size(); ++i) { order[i] = options.rtl ? buf.size() - 1 - i : i; }
    std::vector<float> pen(buf.size());
    float x = 0;
    for (std::size_t k = 0; k < order.size(); ++k) { pen[order[k]] = x; x += buf[order[k]].ax; }
    for (std::size_t i = 0; i < buf.size(); ++i) { // logical order: a mark's base (even a mark) is placed first
        Glyph& g = buf[i];
        if (g.attach >= 0 && std::size_t(g.attach) < i) {
            const Glyph& b = buf[std::size_t(g.attach)];
            g.dx = pen[std::size_t(g.attach)] + b.dx + g.anchorDx - pen[i];
            g.dy = b.dy + g.anchorDy;
        }
    }
    for (std::size_t i : order) {
        const Glyph& g = buf[i];
        out.push_back({g.id, g.cluster, g.ax, g.ay, g.dx, g.dy});
    }
}

} // namespace macro::text
