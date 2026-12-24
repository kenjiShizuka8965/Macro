#pragma once
// Internal to core/text: big-endian reading and the parsed font state shared by OpenType.cpp and Shaping.cpp.
#include <cstdint>
#include <cstring>
#include <vector>
#include "macro/core/text/OpenType.hpp"

namespace macro::text {

/// Bounds-checked big-endian reads (out of range reads give 0: hostile fonts cannot read past the data).
struct Reader {
    const std::uint8_t* data;
    std::size_t size;
    std::uint8_t U8(std::uint32_t at) const { return at < size ? data[at] : 0; }
    std::uint16_t U16(std::uint32_t at) const { return std::uint64_t(at) + 2 <= size ? std::uint16_t(data[at] << 8 | data[at + 1]) : 0; }
    std::int16_t S16(std::uint32_t at) const { return std::int16_t(U16(at)); }
    std::uint32_t U32(std::uint32_t at) const {
        return std::uint64_t(at) + 4 <= size ? std::uint32_t(data[at]) << 24 | std::uint32_t(data[at + 1]) << 16 | std::uint32_t(data[at + 2]) << 8 | data[at + 3] : 0;
    }
};

struct Span { std::uint32_t offset = 0, size = 0; };

struct FontFace::Impl {
    std::vector<std::uint8_t> bytes;
    struct TableRecord { std::uint32_t tag, offset, length; };
    std::vector<TableRecord> tables;
    Reader R() const { return {bytes.data(), bytes.size()}; }
    Span Table(std::uint32_t tag) const {
        for (const TableRecord& t : tables) { if (t.tag == tag) { return {t.offset, t.length}; } }
        return {};
    }
    // metrics / outlines
    bool longLoca = false;
    std::uint32_t numGlyphs = 0;
    std::uint16_t numHMetrics = 0;
    Span hmtx, glyf, loca, kern;
    std::uint32_t cmapOffset = 0;
    std::uint16_t cmapFormat = 0;
    bool cmapSymbol = false;
    // CFF
    std::uint32_t cffCharStrings = 0, cffGsubrAt = 0, cffGlobalSubrs = 0, cffLocalSubrs = 0, cffFdSelect = 0;
    std::vector<std::uint32_t> cffFdSubrs;
    // layout
    Span gsub, gpos, gdef;
    std::uint32_t glyphClassDef = 0, markAttachClassDef = 0, markGlyphSets = 0; ///< absolute offsets (0 = none)

    void ParseCmap();
    void ParseNames(std::string& family, std::string& style);
    bool ParseCff(Span table);
    std::uint32_t FdFor(std::uint32_t glyph) const;
    bool GlyfOutline(std::uint32_t glyph, std::vector<PathCommand>& out, int depth, const float* xf) const;
    bool CffOutline(std::uint32_t glyph, std::vector<PathCommand>& out) const;
    void ParseLayout();
};

} // namespace macro::text
