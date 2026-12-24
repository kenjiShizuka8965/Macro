// UAX #9 (the Unicode Bidirectional Algorithm), rules P2-P3, X1-X10, W1-W7, N0-N2, I1-I2, L1-L2.
#include "macro/core/text/Bidi.hpp"
#include <algorithm>

namespace macro::text {

namespace {
#include "UnicodeBidi.inc"

template <std::size_t N> std::uint8_t RangeLookup(const std::uint32_t (&table)[N][2], std::uint32_t cp) {
    std::size_t lo = 0, hi = N;
    while (hi - lo > 1) {
        const std::size_t mid = (lo + hi) / 2;
        if (table[mid][0] <= cp) { lo = mid; } else { hi = mid; }
    }
    return std::uint8_t(table[lo][1]);
}
std::uint8_t ClassOf(std::uint32_t cp) { return RangeLookup(kBidiClassRanges, cp); }

struct Decoded { std::vector<std::uint32_t> cps; std::vector<std::size_t> at; };
void Decode(std::string_view text, Decoded& d) {
    d.cps.clear(), d.at.clear();
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = 0xfffd;
        std::size_t n = 1;
        if (c < 0x80) { cp = c; }
        else if ((c & 0xe0) == 0xc0 && i + 1 < text.size()) { cp = (c & 31u) << 6 | (text[i + 1] & 63u), n = 2; }
        else if ((c & 0xf0) == 0xe0 && i + 2 < text.size()) { cp = (c & 15u) << 12 | (text[i + 1] & 63u) << 6 | (text[i + 2] & 63u), n = 3; }
        else if ((c & 0xf8) == 0xf0 && i + 3 < text.size()) { cp = (c & 7u) << 18 | (text[i + 1] & 63u) << 12 | (text[i + 2] & 63u) << 6 | (text[i + 3] & 63u), n = 4; }
        d.cps.push_back(cp), d.at.push_back(i);
        i += n;
    }
}

bool IsIsolateInit(std::uint8_t c) { return c == BC_LRI || c == BC_RLI || c == BC_FSI; }
bool IsRemoved(std::uint8_t c) { return c == BC_RLE || c == BC_LRE || c == BC_RLO || c == BC_LRO || c == BC_PDF || c == BC_BN; }
bool IsNI(std::uint8_t c) { return c == BC_B || c == BC_S || c == BC_WS || c == BC_ON || c == BC_LRI || c == BC_RLI || c == BC_FSI || c == BC_PDI; }

/// P2 / P3 on [from, to): 0 L, 1 R, -1 none. Isolated content (initiator to matching PDI) is skipped.
int FirstStrong(const std::vector<std::uint8_t>& cls, std::size_t from, std::size_t to) {
    int depth = 0;
    for (std::size_t i = from; i < to; ++i) {
        const std::uint8_t c = cls[i];
        if (IsIsolateInit(c)) { ++depth; continue; }
        if (c == BC_PDI) { if (depth > 0) { --depth; } continue; }
        if (c == BC_B) { break; }
        if (depth > 0) { continue; }
        if (c == BC_L) { return 0; }
        if (c == BC_R || c == BC_AL) { return 1; }
    }
    return -1;
}

/// BD9: the matching PDI of every isolate initiator (or n), and whether each PDI is matched.
void MatchIsolates(const std::vector<std::uint8_t>& cls, std::vector<std::size_t>& match) {
    const std::size_t n = cls.size();
    match.assign(n, n);
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < n; ++i) {
        if (IsIsolateInit(cls[i])) { stack.push_back(i); }
        else if (cls[i] == BC_PDI && !stack.empty()) { match[stack.back()] = i, match[i] = stack.back(); stack.pop_back(); }
        else if (cls[i] == BC_B) { stack.clear(); }
    }
}

struct Levels {
    std::vector<std::uint8_t> original, cls, level;
    std::vector<std::size_t> match;
    int paragraph = 0;
};

void Resolve(const Decoded& d, int baseLevel, Levels& L) {
    const std::size_t n = d.cps.size();
    L.original.resize(n);
    for (std::size_t i = 0; i < n; ++i) { L.original[i] = ClassOf(d.cps[i]); }
    L.cls = L.original;
    std::vector<std::uint8_t>& cls = L.cls;
    MatchIsolates(cls, L.match);
    int para = baseLevel;
    if (para < 0) { const int s = FirstStrong(cls, 0, n); para = s < 0 ? 0 : s; }
    L.paragraph = para;
    L.level.assign(n, std::uint8_t(para));
    // X1-X8: explicit levels
    struct Entry { std::uint8_t level; std::uint8_t override_; bool isolate; };
    constexpr int kMaxDepth = 125;
    constexpr std::uint8_t kNoOverride = 0xff;
    std::vector<Entry> stack{{std::uint8_t(para), kNoOverride, false}};
    int overflowIsolate = 0, overflowEmbedding = 0, validIsolate = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t t = cls[i];
        const Entry& top = stack.back();
        auto nextLevel = [&](bool odd) { const int l = top.level; return odd ? ((l + 1) | 1) : ((l + 2) & ~1); };
        switch (t) {
        case BC_RLE: case BC_LRE: case BC_RLO: case BC_LRO: {
            const int nl = nextLevel(t == BC_RLE || t == BC_RLO);
            L.level[i] = top.level;
            if (nl <= kMaxDepth && overflowIsolate == 0 && overflowEmbedding == 0) {
                stack.push_back({std::uint8_t(nl), std::uint8_t(t == BC_RLO ? BC_R : t == BC_LRO ? BC_L : kNoOverride), false});
            } else if (overflowIsolate == 0) { ++overflowEmbedding; }
            break;
        }
        case BC_RLI: case BC_LRI: case BC_FSI: {
            L.level[i] = top.level;
            if (top.override_ != kNoOverride) { cls[i] = top.override_; }
            bool rtl = t == BC_RLI;
            if (t == BC_FSI) { rtl = FirstStrong(L.cls, i + 1, L.match[i] < n ? L.match[i] : n) == 1; }
            const int nl = nextLevel(rtl);
            if (nl <= kMaxDepth && overflowIsolate == 0 && overflowEmbedding == 0) {
                ++validIsolate;
                stack.push_back({std::uint8_t(nl), kNoOverride, true});
            } else { ++overflowIsolate; }
            break;
        }
        case BC_PDI:
            if (overflowIsolate > 0) { --overflowIsolate; }
            else if (validIsolate > 0) {
                overflowEmbedding = 0;
                while (!stack.back().isolate) { stack.pop_back(); }
                stack.pop_back();
                --validIsolate;
            }
            L.level[i] = stack.back().level;
            if (stack.back().override_ != kNoOverride) { cls[i] = stack.back().override_; }
            break;
        case BC_PDF:
            L.level[i] = top.level;
            if (overflowIsolate > 0) {}
            else if (overflowEmbedding > 0) { --overflowEmbedding; }
            else if (!top.isolate && stack.size() >= 2) { stack.pop_back(); }
            break;
        case BC_B:
            L.level[i] = std::uint8_t(para);
            break;
        case BC_BN:
            L.level[i] = top.level;
            break;
        default:
            L.level[i] = top.level;
            if (top.override_ != kNoOverride) { cls[i] = top.override_; }
            break;
        }
    }
    // X9 / X10: level runs of the kept characters, joined into isolating run sequences
    std::vector<std::size_t> kept;
    for (std::size_t i = 0; i < n; ++i) { if (!IsRemoved(L.original[i])) { kept.push_back(i); } }
    std::vector<std::vector<std::size_t>> runs; // indices into the text
    for (std::size_t k = 0; k < kept.size(); ++k) {
        const std::size_t i = kept[k];
        if (runs.empty() || L.level[i] != L.level[runs.back().back()]) { runs.emplace_back(); }
        runs.back().push_back(i);
    }
    std::vector<int> runOf(n, -1);
    for (std::size_t r = 0; r < runs.size(); ++r) { for (std::size_t i : runs[r]) { runOf[i] = int(r); } }
    std::vector<std::vector<std::size_t>> sequences;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        const std::size_t first = runs[r].front();
        if (L.original[first] == BC_PDI && L.match[first] < n) { continue; } // continues an earlier sequence
        std::vector<std::size_t> seq;
        std::size_t cur = r;
        while (true) {
            seq.insert(seq.end(), runs[cur].begin(), runs[cur].end());
            const std::size_t last = runs[cur].back();
            if (IsIsolateInit(L.original[last]) && L.match[last] < n && runOf[L.match[last]] >= 0) { cur = std::size_t(runOf[L.match[last]]); continue; }
            break;
        }
        sequences.push_back(std::move(seq));
    }
    const std::vector<std::uint8_t> explicitLevel = L.level; // sos / eos use embedding levels, not resolved ones
    auto prevKeptLevel = [&](std::size_t i) -> int { // level of the kept character before i, or the paragraph's
        for (std::size_t j = i; j-- > 0;) { if (!IsRemoved(L.original[j])) { return explicitLevel[j]; } }
        return para;
    };
    auto nextKeptLevel = [&](std::size_t i) -> int {
        for (std::size_t j = i + 1; j < n; ++j) { if (!IsRemoved(L.original[j])) { return explicitLevel[j]; } }
        return para;
    };
    for (const std::vector<std::size_t>& seq : sequences) {
        const std::size_t first = seq.front(), last = seq.back();
        const int lvl = L.level[first];
        const std::uint8_t sos = (std::max(lvl, prevKeptLevel(first)) & 1) ? BC_R : BC_L;
        const int after = IsIsolateInit(L.original[last]) ? para : nextKeptLevel(last); // (an initiator ending a sequence has no PDI in it)
        const std::uint8_t eos = (std::max(lvl, after) & 1) ? BC_R : BC_L;
        const std::size_t m = seq.size();
        auto C = [&](std::size_t k) -> std::uint8_t& { return cls[seq[k]]; };
        // W1
        for (std::size_t k = 0; k < m; ++k) {
            if (C(k) != BC_NSM) { continue; }
            if (k == 0) { C(k) = sos; }
            else { const std::uint8_t p = C(k - 1); C(k) = (IsIsolateInit(p) || p == BC_PDI) ? BC_ON : p; }
        }
        // W2, W3
        std::uint8_t lastStrong = sos;
        for (std::size_t k = 0; k < m; ++k) {
            const std::uint8_t c = C(k);
            if (c == BC_EN && lastStrong == BC_AL) { C(k) = BC_AN; }
            if (c == BC_L || c == BC_R || c == BC_AL) { lastStrong = c; }
        }
        for (std::size_t k = 0; k < m; ++k) { if (C(k) == BC_AL) { C(k) = BC_R; } }
        // W4
        for (std::size_t k = 1; k + 1 < m; ++k) {
            const std::uint8_t c = C(k), a = C(k - 1), b = C(k + 1);
            if (c == BC_ES && a == BC_EN && b == BC_EN) { C(k) = BC_EN; }
            else if (c == BC_CS && a == BC_EN && b == BC_EN) { C(k) = BC_EN; }
            else if (c == BC_CS && a == BC_AN && b == BC_AN) { C(k) = BC_AN; }
        }
        // W5
        for (std::size_t k = 0; k < m; ++k) {
            if (C(k) != BC_ET) { continue; }
            std::size_t e = k;
            while (e < m && C(e) == BC_ET) { ++e; }
            const bool en = (k > 0 && C(k - 1) == BC_EN) || (e < m && C(e) == BC_EN);
            if (en) { for (std::size_t q = k; q < e; ++q) { C(q) = BC_EN; } }
            k = e;
        }
        // W6
        for (std::size_t k = 0; k < m; ++k) { if (C(k) == BC_ES || C(k) == BC_ET || C(k) == BC_CS) { C(k) = BC_ON; } }
        // W7
        lastStrong = sos;
        for (std::size_t k = 0; k < m; ++k) {
            const std::uint8_t c = C(k);
            if (c == BC_EN && lastStrong == BC_L) { C(k) = BC_L; }
            if (c == BC_L || c == BC_R) { lastStrong = c; }
        }
        // N0: paired brackets
        const std::uint8_t e = (lvl & 1) ? BC_R : BC_L;
        constexpr std::uint8_t kNone = 0xff;
        auto strongOf = [](std::uint8_t c) -> std::uint8_t { return c == BC_L ? BC_L : (c == BC_R || c == BC_EN || c == BC_AN) ? BC_R : kNone; };
        std::vector<std::pair<std::size_t, std::size_t>> pairs;
        {
            struct Open { std::uint32_t closer; std::size_t k; };
            std::vector<Open> open;
            for (std::size_t k = 0; k < m; ++k) {
                if (C(k) != BC_ON) { continue; }
                const std::uint32_t cp = d.cps[seq[k]];
                const std::uint32_t* br = nullptr;
                for (const auto& b : kBrackets) { if (b[0] == cp) { br = b; break; } }
                if (!br) { continue; }
                if (br[2] == 0) {
                    if (open.size() >= 63) { break; }
                    open.push_back({br[1], k});
                } else {
                    for (std::size_t q = open.size(); q-- > 0;) {
                        const bool same = open[q].closer == cp || (cp == 0x232A && open[q].closer == 0x3009) || (cp == 0x3009 && open[q].closer == 0x232A);
                        if (same) { pairs.push_back({open[q].k, k}); open.resize(q); break; }
                    }
                }
            }
            std::sort(pairs.begin(), pairs.end());
        }
        for (const auto& [o, c] : pairs) {
            bool hasE = false, hasOpp = false;
            for (std::size_t k = o + 1; k < c; ++k) {
                const std::uint8_t s = strongOf(C(k));
                if (s == e) { hasE = true; break; }
                if (s != kNone) { hasOpp = true; }
            }
            std::uint8_t set = kNone;
            if (hasE) { set = e; }
            else if (hasOpp) {
                std::uint8_t before = sos;
                for (std::size_t k = o; k-- > 0;) { const std::uint8_t s = strongOf(C(k)); if (s != kNone) { before = s; break; } }
                set = before != e ? before : e;
            }
            if (set == kNone) { continue; }
            C(o) = C(c) = set;
            for (std::size_t k = o + 1; k < m && L.original[seq[k]] == BC_NSM; ++k) { C(k) = set; }
            for (std::size_t k = c + 1; k < m && L.original[seq[k]] == BC_NSM; ++k) { C(k) = set; }
        }
        // N1, N2
        for (std::size_t k = 0; k < m; ++k) {
            if (!IsNI(C(k))) { continue; }
            std::size_t end = k;
            while (end < m && IsNI(C(end))) { ++end; }
            const std::uint8_t before = k == 0 ? sos : strongOf(C(k - 1)) != kNone ? strongOf(C(k - 1)) : e;
            const std::uint8_t afterT = end >= m ? eos : strongOf(C(end)) != kNone ? strongOf(C(end)) : e;
            const std::uint8_t set = before == afterT ? before : e;
            for (std::size_t q = k; q < end; ++q) { C(q) = set; }
            k = end;
        }
        // I1, I2
        for (std::size_t k = 0; k < m; ++k) {
            const std::size_t i = seq[k];
            const std::uint8_t c = C(k);
            int l = L.level[i];
            if ((l & 1) == 0) { if (c == BC_R) { l += 1; } else if (c == BC_AN || c == BC_EN) { l += 2; } }
            else if (c == BC_L || c == BC_EN || c == BC_AN) { l += 1; }
            L.level[i] = std::uint8_t(l);
        }
    }
    // removed characters take the level of the character before them (they are invisible; keeps runs together)
    for (std::size_t i = 0; i < n; ++i) { if (IsRemoved(L.original[i])) { L.level[i] = i > 0 ? L.level[i - 1] : std::uint8_t(para); } }
}
} // namespace

std::uint32_t BidiMirror(std::uint32_t cp) {
    std::size_t lo = 0, hi = sizeof(kMirrors) / sizeof(kMirrors[0]);
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (kMirrors[mid][0] == cp) { return kMirrors[mid][1]; }
        if (kMirrors[mid][0] < cp) { lo = mid + 1; } else { hi = mid; }
    }
    return cp;
}

std::uint8_t JoiningType(std::uint32_t cp) { return RangeLookup(kJoiningRanges, cp); }

bool HasRightToLeft(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) { continue; }
        // decode just enough: any R / AL / AN / explicit control
        std::uint32_t cp = 0;
        if ((c & 0xe0) == 0xc0 && i + 1 < text.size()) { cp = (c & 31u) << 6 | (text[i + 1] & 63u); }
        else if ((c & 0xf0) == 0xe0 && i + 2 < text.size()) { cp = (c & 15u) << 12 | (text[i + 1] & 63u) << 6 | (text[i + 2] & 63u); }
        else if ((c & 0xf8) == 0xf0 && i + 3 < text.size()) { cp = (c & 7u) << 18 | (text[i + 1] & 63u) << 12 | (text[i + 2] & 63u) << 6 | (text[i + 3] & 63u); }
        else { continue; }
        const std::uint8_t k = ClassOf(cp);
        if (k == BC_R || k == BC_AL || k == BC_AN || (k >= BC_LRE && k <= BC_PDI)) { return true; }
    }
    return false;
}

int BidiLevels(std::string_view text, int baseLevel, std::vector<std::uint8_t>& levels) {
    Decoded d;
    Decode(text, d);
    Levels L;
    Resolve(d, baseLevel, L);
    levels = std::move(L.level);
    return L.paragraph;
}

int BidiLine(std::string_view text, int baseLevel, std::vector<BidiRun>& runs) {
    runs.clear();
    if (text.empty()) { return baseLevel > 0 ? 1 : 0; }
    if (baseLevel <= 0 && !HasRightToLeft(text)) { runs.push_back({0, text.size(), 0}); return 0; }
    Decoded d;
    Decode(text, d);
    Levels L;
    Resolve(d, baseLevel, L);
    const std::size_t n = d.cps.size();
    std::vector<std::uint8_t> level = L.level;
    // L1: segment / paragraph separators and the whitespace before them or at the line end go to the paragraph level
    for (std::size_t i = n; i-- > 0;) {
        const std::uint8_t o = L.original[i];
        if (o == BC_S || o == BC_B) {
            level[i] = std::uint8_t(L.paragraph);
            for (std::size_t j = i; j-- > 0;) {
                const std::uint8_t w = L.original[j];
                if (w == BC_WS || IsIsolateInit(w) || w == BC_PDI || IsRemoved(w)) { level[j] = std::uint8_t(L.paragraph); } else { break; }
            }
        }
    }
    for (std::size_t j = n; j-- > 0;) {
        const std::uint8_t w = L.original[j];
        if (w == BC_WS || IsIsolateInit(w) || w == BC_PDI || IsRemoved(w)) { level[j] = std::uint8_t(L.paragraph); } else { break; }
    }
    // runs of equal level (logical order), then L2: reverse from the highest level down to the lowest odd one
    std::vector<BidiRun> logical;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t end = i + 1 < n ? d.at[i + 1] : text.size();
        if (!logical.empty() && logical.back().level == level[i]) { logical.back().end = end; }
        else { logical.push_back({d.at[i], end, level[i]}); }
    }
    std::uint8_t maxLevel = 0, minOdd = 255;
    for (const BidiRun& r : logical) { maxLevel = std::max(maxLevel, r.level); if (r.level & 1) { minOdd = std::min(minOdd, r.level); } }
    for (int l = maxLevel; l >= int(minOdd) && minOdd != 255; --l) {
        for (std::size_t i = 0; i < logical.size();) {
            if (logical[i].level < l) { ++i; continue; }
            std::size_t j = i;
            while (j < logical.size() && logical[j].level >= l) { ++j; }
            std::reverse(logical.begin() + std::ptrdiff_t(i), logical.begin() + std::ptrdiff_t(j));
            i = j;
        }
    }
    runs = std::move(logical);
    return L.paragraph;
}

} // namespace macro::text
