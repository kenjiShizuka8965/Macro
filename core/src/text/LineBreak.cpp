// UAX #14 line breaking (Unicode 15.1 rules LB1-LB31). Classes come from UnicodeLineBreak.inc (generated).
#include "macro/core/text/LineBreak.hpp"
#include <cstdint>

namespace macro::text {

namespace {
#include "UnicodeLineBreak.inc"

std::uint8_t ClassOf(std::uint32_t cp) {
    std::size_t lo = 0, hi = sizeof(kLineBreakRanges) / sizeof(kLineBreakRanges[0]);
    while (hi - lo > 1) { // last range starting at or before cp
        const std::size_t mid = (lo + hi) / 2;
        if (kLineBreakRanges[mid][0] <= cp) { lo = mid; } else { hi = mid; }
    }
    return std::uint8_t(kLineBreakRanges[lo][1]);
}

bool EastAsian(std::uint32_t cp) {
    std::size_t lo = 0, hi = sizeof(kEastAsianWide) / sizeof(kEastAsianWide[0]);
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (cp < kEastAsianWide[mid][0]) { hi = mid; } else if (cp > kEastAsianWide[mid][1]) { lo = mid + 1; } else { return true; }
    }
    return false;
}

// the plain class (quote, East Asian bracket and dotted-circle variants folded)
std::uint8_t Base(std::uint8_t c) {
    switch (c) {
    case LB_QU_PI: case LB_QU_PF: return LB_QU;
    case LB_OP_EA: return LB_OP;
    case LB_CP_EA: return LB_CP;
    case LB_DOTTED_CIRCLE: return LB_AL;
    default: return c;
    }
}
bool In(std::uint8_t c, std::initializer_list<std::uint8_t> set) {
    for (std::uint8_t s : set) { if (c == s) { return true; } }
    return false;
}
} // namespace

void FindLineBreaks(std::string_view text, std::vector<LineBreak>& out) {
    out.clear();
    // decode
    std::vector<std::uint8_t> raw;   // class of each character
    std::vector<std::size_t> start;  // its byte offset
    std::vector<std::uint32_t> cps;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = 0xfffd;
        std::size_t n = 1;
        if (c < 0x80) { cp = c; }
        else if ((c & 0xe0) == 0xc0 && i + 1 < text.size()) { cp = (c & 31u) << 6 | (text[i + 1] & 63u), n = 2; }
        else if ((c & 0xf0) == 0xe0 && i + 2 < text.size()) { cp = (c & 15u) << 12 | (text[i + 1] & 63u) << 6 | (text[i + 2] & 63u), n = 3; }
        else if ((c & 0xf8) == 0xf0 && i + 3 < text.size()) { cp = (c & 7u) << 18 | (text[i + 1] & 63u) << 12 | (text[i + 2] & 63u) << 6 | (text[i + 3] & 63u), n = 4; }
        raw.push_back(ClassOf(cp));
        start.push_back(i);
        cps.push_back(cp);
        i += n;
    }
    const std::size_t n = raw.size();
    if (n == 0) { return; }
    // LB9 / LB10: combining marks (and ZWJ) take the class of what they follow, or become AL
    std::vector<std::uint8_t> cls(raw);
    std::vector<std::uint8_t> ea(n);         // East Asian wide (of the base character for marks)
    std::vector<std::uint32_t> ch(cps);      // the character rules look at (the base for absorbed marks)
    for (std::size_t i = 0; i < n; ++i) {
        ea[i] = EastAsian(cps[i]) ? 1 : 0;
        if (raw[i] != LB_CM && raw[i] != LB_ZWJ) { continue; }
        if (i > 0 && !In(raw[i - 1], {LB_BK, LB_CR, LB_LF, LB_NL, LB_SP, LB_ZW})) { cls[i] = cls[i - 1], ea[i] = ea[i - 1], ch[i] = ch[i - 1]; }
        else { cls[i] = LB_AL, ea[i] = 0, ch[i] = 'A'; }
    }
    auto prevNonSpace = [&](std::size_t i) -> std::int64_t { // index of the last non-SP before boundary i
        std::int64_t j = std::int64_t(i) - 1;
        while (j >= 0 && raw[std::size_t(j)] == LB_SP) { --j; }
        return j;
    };
    for (std::size_t i = 1; i <= n; ++i) {
        if (i == n) { out.push_back({text.size(), true}); break; } // LB3
        const std::uint8_t ra = raw[i - 1], rb = raw[i];
        const std::uint8_t xa = cls[i - 1], xb = cls[i];
        const std::uint8_t a = Base(xa), b = Base(xb);
        int verdict = -1; // 0 no break, 1 break, 2 mandatory
        auto decide = [&]() -> int {
            if (ra == LB_BK) { return 2; }                                                    // LB4
            if (ra == LB_CR && rb == LB_LF) { return 0; }                                     // LB5
            if (ra == LB_CR || ra == LB_LF || ra == LB_NL) { return 2; }
            if (In(rb, {LB_BK, LB_CR, LB_LF, LB_NL})) { return 0; }                           // LB6
            if (rb == LB_SP || rb == LB_ZW) { return 0; }                                     // LB7
            { const std::int64_t j = prevNonSpace(i); if (j >= 0 && raw[std::size_t(j)] == LB_ZW) { return 1; } } // LB8
            if (ra == LB_ZWJ) { return 0; }                                                   // LB8a
            if ((rb == LB_CM || rb == LB_ZWJ) && !In(ra, {LB_BK, LB_CR, LB_LF, LB_NL, LB_SP, LB_ZW})) { return 0; } // LB9
            if (a == LB_WJ || b == LB_WJ) { return 0; }                                       // LB11
            if (a == LB_GL) { return 0; }                                                     // LB12
            if (b == LB_GL && !In(a, {LB_SP, LB_BA, LB_HY})) { return 0; }                    // LB12a
            if (In(b, {LB_CL, LB_CP, LB_EX, LB_SY})) { return 0; }                            // LB13
            const std::int64_t j = prevNonSpace(i);
            const std::uint8_t pj = j >= 0 ? Base(cls[std::size_t(j)]) : 0xff;
            if (pj == LB_OP) { return 0; }                                                    // LB14
            if (j >= 0 && cls[std::size_t(j)] == LB_QU_PI) {                                  // LB15a
                const std::uint8_t before = j > 0 ? Base(cls[std::size_t(j) - 1]) : 0xff;
                if (j == 0 || In(before, {LB_BK, LB_CR, LB_LF, LB_NL, LB_OP, LB_QU, LB_GL, LB_SP, LB_ZW})) { return 0; }
            }
            if (xb == LB_QU_PF) {                                                             // LB15b
                const std::uint8_t after = i + 1 < n ? Base(cls[i + 1]) : 0xff;
                if (i + 1 >= n || In(after, {LB_SP, LB_GL, LB_WJ, LB_CL, LB_QU, LB_CP, LB_EX, LB_IS, LB_SY, LB_BK, LB_CR, LB_LF, LB_NL, LB_ZW})) { return 0; }
            }
            if (a == LB_SP && b == LB_IS && i + 1 < n && Base(cls[i + 1]) == LB_NU) { return 1; } // LB15c
            if (b == LB_IS) { return 0; }                                                     // LB15d
            if ((pj == LB_CL || pj == LB_CP) && b == LB_NS) { return 0; }                     // LB16
            if (pj == LB_B2 && b == LB_B2) { return 0; }                                      // LB17
            if (a == LB_SP) { return 1; }                                                     // LB18
            if ((b == LB_QU && xb != LB_QU_PI) || (a == LB_QU && xa != LB_QU_PF)) { return 0; } // LB19 (15.1: by Pi / Pf)
            { // LB19a: quotes are glued to non-East-Asian text
                const bool eaPrev = ea[i - 1], eaCur = ea[i], eaNext = i + 1 < n ? ea[i + 1] : 0;
                if ((!eaPrev && b == LB_QU) || (b == LB_QU && (i + 1 >= n || !eaNext)) || (a == LB_QU && !eaCur) ||
                    (a == LB_QU && (i < 2 || !ea[i - 2]))) { return 0; }
            }
            if (a == LB_CB || b == LB_CB) { return 1; }                                       // LB20
            if (b == LB_AL && (a == LB_HY || ch[i - 1] == 0x2010) && In(a, {LB_HY, LB_BA})) { // LB20a: a word-initial hyphen
                const std::uint8_t before = i >= 2 ? Base(cls[i - 2]) : 0xff;
                if (i < 2 || In(before, {LB_BK, LB_CR, LB_LF, LB_NL, LB_SP, LB_ZW, LB_CB, LB_GL})) { return 0; }
            }
            if (In(b, {LB_BA, LB_HY, LB_NS}) || a == LB_BB) { return 0; }                     // LB21
            if ((a == LB_HY || a == LB_BA) && i >= 2 && Base(cls[i - 2]) == LB_HL && b != LB_HL) { return 0; } // LB21a
            if (a == LB_SY && b == LB_HL) { return 0; }                                       // LB21b
            if (b == LB_IN) { return 0; }                                                     // LB22
            if ((In(a, {LB_AL, LB_HL}) && b == LB_NU) || (a == LB_NU && In(b, {LB_AL, LB_HL}))) { return 0; } // LB23
            if ((a == LB_PR && In(b, {LB_ID, LB_EB, LB_EM})) || (In(a, {LB_ID, LB_EB, LB_EM}) && b == LB_PO)) { return 0; } // LB23a
            if ((In(a, {LB_PR, LB_PO}) && In(b, {LB_AL, LB_HL})) || (In(a, {LB_AL, LB_HL}) && In(b, {LB_PR, LB_PO}))) { return 0; } // LB24
            { // LB25: numbers with their prefixes / suffixes, signs and punctuation
                auto at = [&](std::size_t k) { return k < n ? Base(cls[k]) : std::uint8_t(0xff); };
                auto nuBefore = [&](std::int64_t k) { // skip SY / IS back from k; is the class there NU?
                    while (k >= 0 && In(Base(cls[std::size_t(k)]), {LB_SY, LB_IS})) { --k; }
                    return k >= 0 && Base(cls[std::size_t(k)]) == LB_NU;
                };
                const std::int64_t p = std::int64_t(i) - 1;
                if (In(b, {LB_PO, LB_PR}) && ((In(a, {LB_CL, LB_CP}) && nuBefore(p - 1)) || nuBefore(p))) { return 0; }
                if (In(a, {LB_PO, LB_PR}) && b == LB_OP && (at(i + 1) == LB_NU || (at(i + 1) == LB_IS && at(i + 2) == LB_NU))) { return 0; }
                if (In(a, {LB_PO, LB_PR, LB_HY, LB_IS}) && b == LB_NU) { return 0; }
                if (b == LB_NU && nuBefore(p)) { return 0; }
            }
            if ((a == LB_JL && In(b, {LB_JL, LB_JV, LB_H2, LB_H3})) || (In(a, {LB_JV, LB_H2}) && In(b, {LB_JV, LB_JT})) ||
                (In(a, {LB_JT, LB_H3}) && b == LB_JT)) { return 0; }                                                // LB26
            if ((In(a, {LB_JL, LB_JV, LB_JT, LB_H2, LB_H3}) && b == LB_PO) || (a == LB_PR && In(b, {LB_JL, LB_JV, LB_JT, LB_H2, LB_H3}))) { return 0; } // LB27
            if (In(a, {LB_AL, LB_HL}) && In(b, {LB_AL, LB_HL})) { return 0; }                 // LB28 (dotted circle counts as AL)
            { // LB28a (Brahmic aksaras)
                auto akLike = [](std::uint8_t c) { return c == LB_AK || c == LB_DOTTED_CIRCLE || c == LB_AS; };
                if (xa == LB_AP && akLike(xb)) { return 0; }
                if (akLike(xa) && (xb == LB_VF || xb == LB_VI)) { return 0; }
                if (xa == LB_VI && i >= 2 && akLike(cls[i - 2]) && (xb == LB_AK || xb == LB_DOTTED_CIRCLE)) { return 0; }
                if (akLike(xa) && akLike(xb) && i + 1 < n && cls[i + 1] == LB_VF) { return 0; }
            }
            if (a == LB_IS && In(b, {LB_AL, LB_HL})) { return 0; }                            // LB29
            if ((In(a, {LB_AL, LB_HL, LB_NU}) && xb == LB_OP) || (xa == LB_CP && In(b, {LB_AL, LB_HL, LB_NU}))) { return 0; } // LB30
            if (a == LB_RI && b == LB_RI) {                                                   // LB30a
                std::size_t count = 0;
                for (std::size_t k = i; k-- > 0 && cls[k] == LB_RI;) { ++count; }
                if (count % 2 == 1) { return 0; }
            }
            if (a == LB_EB && b == LB_EM) { return 0; }                                       // LB30b
            return 1;                                                                         // LB31
        };
        verdict = decide();
        if (verdict > 0) { out.push_back({start[i], verdict == 2}); }
    }
}

} // namespace macro::text
