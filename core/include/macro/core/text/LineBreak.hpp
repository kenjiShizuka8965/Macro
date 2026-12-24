#pragma once
// Line breaking (Unicode Standard Annex #14, Unicode 15.1): where a line of text may wrap. Spaces, hyphens, CJK
// between ideographs (but not before 。or after「), never inside "1,000" or before "!", emoji modifier sequences and
// flags kept whole, Hangul syllable blocks, Brahmic aksaras (15.1 rules).
//
//   std::vector<text::LineBreak> breaks;
//   text::FindLineBreaks("Hello, world! 日本語です。", breaks);   // byte offsets where a new line may start
#include <cstddef>
#include <string_view>
#include <vector>

namespace macro::text {

struct LineBreak {
    std::size_t offset;    ///< a line may start at this byte (the end of the text is always a mandatory break)
    bool mandatory;        ///< a hard break (after a newline or paragraph separator)
};

void FindLineBreaks(std::string_view utf8, std::vector<LineBreak>& out);

} // namespace macro::text
