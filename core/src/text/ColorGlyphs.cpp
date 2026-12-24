// Colour glyphs: bitmap emoji (CBDT / CBLC, sbix: PNG pictures per strike) and layered COLR v0 glyphs with CPAL
// colours. The PNG bytes are handed out as they are: the render module decodes them (IMediaCodecs).
#include "OpenTypeInternal.hpp"

namespace macro::text {

bool FontFace::BitmapGlyph(std::uint32_t glyph, float ppem, ColorBitmap& out) const {
    const Impl& f = *m_impl;
    const Reader r = f.R();
    if (const Span cblc = f.Table(Tag("CBLC")), cbdt = f.Table(Tag("CBDT")); cblc.size && cbdt.size) {
        const std::uint32_t sizes = r.U32(cblc.offset + 4);
        std::int64_t best = -1;
        int bestPpem = 0;
        for (std::uint32_t i = 0; i < sizes && i < 64; ++i) { // the smallest strike at least ppem, else the biggest
            const std::uint32_t rec = cblc.offset + 8 + 48 * i;
            const std::uint16_t first = r.U16(rec + 40), last = r.U16(rec + 42);
            if (glyph < first || glyph > last) { continue; }
            const int p = r.U8(rec + 44);
            const bool better = best < 0 || (bestPpem < ppem ? p > bestPpem : (p >= ppem && p < bestPpem));
            if (better) { best = rec, bestPpem = p; }
        }
        if (best < 0) { return false; }
        const std::uint32_t rec = std::uint32_t(best);
        const std::uint32_t arrayAt = cblc.offset + r.U32(rec), count = r.U32(rec + 8);
        for (std::uint32_t i = 0; i < count && i < 4096; ++i) {
            const std::uint32_t e = arrayAt + 8 * i;
            const std::uint16_t first = r.U16(e), last = r.U16(e + 2);
            if (glyph < first || glyph > last) { continue; }
            const std::uint32_t sub = arrayAt + r.U32(e + 4);
            const std::uint16_t indexFormat = r.U16(sub), imageFormat = r.U16(sub + 2);
            const std::uint32_t imageData = cbdt.offset + r.U32(sub + 4), k = glyph - first;
            std::uint32_t at = 0, size = 0, bigMetrics = 0;
            if (indexFormat == 1) { at = imageData + r.U32(sub + 8 + 4 * k), size = r.U32(sub + 12 + 4 * k) - r.U32(sub + 8 + 4 * k); }
            else if (indexFormat == 3) { at = imageData + r.U16(sub + 8 + 2 * k), size = std::uint32_t(r.U16(sub + 10 + 2 * k) - r.U16(sub + 8 + 2 * k)); }
            else if (indexFormat == 2) { size = r.U32(sub + 8), bigMetrics = sub + 12, at = imageData + k * size; }
            else if (indexFormat == 4) {
                const std::uint32_t n = r.U32(sub + 8);
                for (std::uint32_t j = 0; j < n; ++j) {
                    if (r.U16(sub + 12 + 4 * j) == glyph) { at = imageData + r.U16(sub + 14 + 4 * j), size = std::uint32_t(r.U16(sub + 18 + 4 * j) - r.U16(sub + 14 + 4 * j)); break; }
                }
            } else if (indexFormat == 5) {
                size = r.U32(sub + 8), bigMetrics = sub + 12;
                const std::uint32_t n = r.U32(sub + 20);
                for (std::uint32_t j = 0; j < n; ++j) { if (r.U16(sub + 24 + 2 * j) == glyph) { at = imageData + j * size; break; } }
            }
            if (!at || !size || at + size > f.bytes.size()) { return false; }
            out = {};
            out.ppem = float(bestPpem);
            std::uint32_t png = 0, len = 0;
            if (imageFormat == 17) { // smallGlyphMetrics: height, width, bearingX, bearingY, advance
                out.bearingX = float(std::int8_t(r.U8(at + 2))), out.bearingY = float(std::int8_t(r.U8(at + 3))), out.advance = float(r.U8(at + 4));
                len = r.U32(at + 5), png = at + 9;
            } else if (imageFormat == 18) { // bigGlyphMetrics: height, width, horiBearingX, horiBearingY, horiAdvance, vert...
                out.bearingX = float(std::int8_t(r.U8(at + 2))), out.bearingY = float(std::int8_t(r.U8(at + 3))), out.advance = float(r.U8(at + 4));
                len = r.U32(at + 8), png = at + 12;
            } else if (imageFormat == 19 && bigMetrics) {
                out.bearingX = float(std::int8_t(r.U8(bigMetrics + 2))), out.bearingY = float(std::int8_t(r.U8(bigMetrics + 3))), out.advance = float(r.U8(bigMetrics + 4));
                len = r.U32(at), png = at + 4;
            } else {
                return false; // (uncompressed bitmap formats: not in colour fonts)
            }
            if (png + len > f.bytes.size()) { return false; }
            out.png = {f.bytes.data() + png, len};
            return true;
        }
        return false;
    }
    if (const Span sbix = f.Table(Tag("sbix")); sbix.size) {
        const std::uint32_t strikes = r.U32(sbix.offset + 4);
        std::uint32_t best = 0;
        int bestPpem = 0;
        for (std::uint32_t i = 0; i < strikes && i < 64; ++i) {
            const std::uint32_t at = sbix.offset + r.U32(sbix.offset + 8 + 4 * i);
            const int p = r.U16(at);
            const std::uint32_t a = r.U32(at + 4 + 4 * glyph), b = r.U32(at + 8 + 4 * glyph);
            if (b <= a + 8) { continue; } // nothing for this glyph in this strike
            const bool better = !best || (bestPpem < ppem ? p > bestPpem : (p >= ppem && p < bestPpem));
            if (better) { best = at, bestPpem = p; }
        }
        if (!best) { return false; }
        const std::uint32_t a = best + r.U32(best + 4 + 4 * glyph), b = best + r.U32(best + 8 + 4 * glyph);
        if (r.U32(a + 4) != Tag("png ") || b > f.bytes.size()) { return false; }
        out = {};
        out.ppem = float(bestPpem), out.fromBottom = true;
        out.bearingX = float(r.S16(a)), out.bottomY = float(r.S16(a + 2));
        out.advance = Advance(glyph) * float(bestPpem) / float(unitsPerEm);
        out.png = {f.bytes.data() + a + 8, b - a - 8};
        return true;
    }
    return false;
}

bool FontFace::ColorLayers(std::uint32_t glyph, std::vector<ColorLayer>& out) const {
    out.clear();
    const Impl& f = *m_impl;
    const Reader r = f.R();
    const Span colr = f.Table(Tag("COLR")), cpal = f.Table(Tag("CPAL"));
    if (!colr.size) { return false; }
    const std::uint16_t bases = r.U16(colr.offset + 2), layersCount = r.U16(colr.offset + 12);
    const std::uint32_t baseAt = colr.offset + r.U32(colr.offset + 4), layerAt = colr.offset + r.U32(colr.offset + 8);
    std::uint32_t lo = 0, hi = bases;
    while (lo < hi) { // base glyph records are sorted by glyph id
        const std::uint32_t mid = (lo + hi) / 2, rec = baseAt + 6 * mid;
        const std::uint16_t g = r.U16(rec);
        if (g == glyph) {
            const std::uint16_t first = r.U16(rec + 2), n = r.U16(rec + 4);
            const std::uint32_t colours = cpal.size ? cpal.offset + r.U32(cpal.offset + 8) : 0;
            const std::uint16_t paletteStart = cpal.size ? r.U16(cpal.offset + 12) : 0, entries = cpal.size ? r.U16(cpal.offset + 2) : 0;
            for (std::uint32_t k = 0; k < n && first + k < layersCount; ++k) {
                const std::uint32_t l = layerAt + 4 * (first + k);
                ColorLayer layer;
                layer.glyph = r.U16(l);
                const std::uint16_t index = r.U16(l + 2);
                if (index == 0xffff || index >= entries || !colours) { layer.foreground = true; }
                else {
                    const std::uint32_t c = colours + 4 * (paletteStart + index); // B, G, R, A
                    layer.rgba = std::uint32_t(r.U8(c + 2)) << 24 | std::uint32_t(r.U8(c + 1)) << 16 | std::uint32_t(r.U8(c)) << 8 | r.U8(c + 3);
                }
                out.push_back(layer);
            }
            return !out.empty();
        }
        if (g < glyph) { lo = mid + 1; } else { hi = mid; }
    }
    return false;
}

} // namespace macro::text
