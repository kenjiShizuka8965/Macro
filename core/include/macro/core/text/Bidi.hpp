#pragma once
// The Unicode Bidirectional Algorithm (UAX #9): mixed left-to-right and right-to-left text (Arabic, Hebrew next to
// Latin and numbers) in display order. Explicit embeddings / overrides / isolates, weak types, paired brackets (N0),
// neutrals, implicit levels, line-end whitespace (L1) and reordering (L2).
//
//   std::vector<text::BidiRun> runs;
//   text::BidiLine("abc אבג 123", -1, runs);   // runs in display order: [abc ][אבג (rtl)][ 123]
//   // shape each run (ShapeOptions::rtl = run.rtl()) and place them left to right
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace macro::text {

struct BidiRun {
    std::size_t start = 0, end = 0;   ///< byte range of the run in the text (logical order inside it)
    std::uint8_t level = 0;           ///< embedding level: odd = right-to-left
    bool rtl() const { return level & 1; }
};

/// Embedding levels of one paragraph, one per character (code point). `baseLevel` 0 = left-to-right, 1 = right-to-
/// left, -1 = from the first strong character (P2 / P3). Returns the paragraph level.
int BidiLevels(std::string_view utf8, int baseLevel, std::vector<std::uint8_t>& levels);
/// One line of text in display order (L1 + L2 applied). Text with no right-to-left characters gives one run fast.
int BidiLine(std::string_view utf8, int baseLevel, std::vector<BidiRun>& runs);
/// True if the text needs the algorithm at all (has right-to-left letters, Arabic numbers or bidi controls).
bool HasRightToLeft(std::string_view utf8);
/// The mirrored form of a character in right-to-left text ('(' -> ')'), or the character itself.
std::uint32_t BidiMirror(std::uint32_t cp);
/// Arabic-style joining type: 0 U (non-joining), 1 R, 2 L, 3 D (dual), 4 C (join-causing), 5 T (transparent).
std::uint8_t JoiningType(std::uint32_t cp);

} // namespace macro::text
