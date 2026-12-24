#!/usr/bin/env python3
"""Generates core/src/text/Unicode*.inc from Python's unicodedata (run from the repository root)."""
import unicodedata

def compose():
    pairs = []
    for cp in range(0x110000):
        d = unicodedata.decomposition(chr(cp))
        if not d or d.startswith('<'):
            continue
        parts = [int(x, 16) for x in d.split()]
        if len(parts) != 2:
            continue
        a, b = parts
        if unicodedata.normalize('NFC', chr(a) + chr(b)) != chr(cp):  # composition exclusions
            continue
        pairs.append((a, b, cp))
    pairs.sort()
    with open('core/src/text/UnicodeCompose.inc', 'w') as f:
        f.write("// Generated from Python's unicodedata (Unicode %s): canonical pairs (first, second -> composed), sorted,\n"
                "// composition exclusions left out. Regenerate with tools/dev/gen_unicode_tables.py.\n" % unicodedata.unidata_version)
        f.write("static const std::uint32_t kCompose[][3] = {\n")
        for i in range(0, len(pairs), 4):
            f.write("    " + " ".join("{0x%X, 0x%X, 0x%X}," % p for p in pairs[i:i + 4]) + "\n")
        f.write("};\n")

def marks():
    # non-spacing / enclosing marks with their canonical combining class (ranges of equal class)
    ranges = []
    for cp in range(0x110000):
        c = chr(cp)
        if unicodedata.category(c) not in ('Mn', 'Me'):
            continue
        ccc = unicodedata.combining(c)
        if ranges and ranges[-1][1] == cp - 1 and ranges[-1][2] == ccc:
            ranges[-1][1] = cp
        else:
            ranges.append([cp, cp, ccc])
    with open('core/src/text/UnicodeMarks.inc', 'w') as f:
        f.write("// Generated from Python's unicodedata (Unicode %s): non-spacing / enclosing marks as (first, last, combining\n"
                "// class) ranges, sorted. Regenerate with tools/dev/gen_unicode_tables.py.\n" % unicodedata.unidata_version)
        f.write("static const std::uint32_t kMarks[][3] = {\n")
        for i in range(0, len(ranges), 4):
            f.write("    " + " ".join("{0x%X, 0x%X, %d}," % tuple(r) for r in ranges[i:i + 4]) + "\n")
        f.write("};\n")

LB_CLASSES = ['XX', 'BK', 'CR', 'LF', 'NL', 'SP', 'ZW', 'CM', 'ZWJ', 'WJ', 'GL', 'BA', 'BB', 'B2', 'HY', 'CB', 'CL',
              'CP', 'EX', 'IN', 'NS', 'OP', 'QU', 'IS', 'NU', 'PO', 'PR', 'SY', 'AL', 'EB', 'EM', 'H2', 'H3', 'HL', 'ID',
              'JL', 'JV', 'JT', 'RI', 'AK', 'AP', 'AS', 'VF', 'VI', 'QU_PI', 'QU_PF', 'OP_EA', 'CP_EA', 'DOTTED_CIRCLE']

def linebreak():
    # needs `pip install uniseg` (its Unicode line break data); classes resolved as UAX #14 LB1 says
    from uniseg.linebreak import line_break
    def resolve(cp):
        c = chr(cp)
        k = line_break(c).name
        if k in ('AI', 'SG', 'XX'):
            k = 'AL'
        elif k == 'SA':
            k = 'CM' if unicodedata.category(c) in ('Mn', 'Mc') else 'AL'
        elif k == 'CJ':
            k = 'NS'
        if k == 'QU':
            cat = unicodedata.category(c)
            k = 'QU_PI' if cat == 'Pi' else 'QU_PF' if cat == 'Pf' else 'QU'
        if k in ('OP', 'CP') and unicodedata.east_asian_width(c) in ('F', 'W', 'H'):
            k += '_EA'
        if cp == 0x25CC:
            k = 'DOTTED_CIRCLE'
        return LB_CLASSES.index(k)
    ranges = []
    prev = None
    for cp in range(0x110000):
        k = resolve(cp)
        if k != prev:
            ranges.append((cp, k))
            prev = k
    with open('core/src/text/UnicodeLineBreak.inc', 'w') as f:
        f.write("// Generated (Unicode %s line break classes via the uniseg package, resolved per UAX #14 LB1; quotes split by\n"
                "// Pi / Pf, East Asian OP / CP marked): (first code point, class) where the class changes. tools/dev/gen_unicode_tables.py.\n"
                % '15.1.0')
        f.write("enum LbClass : std::uint8_t { " + ", ".join("LB_" + c for c in LB_CLASSES) + " };\n")
        f.write("static const std::uint32_t kLineBreakRanges[][2] = {\n")
        for i in range(0, len(ranges), 6):
            f.write("    " + " ".join("{0x%X, %d}," % r for r in ranges[i:i + 6]) + "\n")
        f.write("};\n")
        # East Asian wide characters (F / W / H): quotes next to them may break (LB19a)
        ea = []
        for cp in range(0x110000):
            w = unicodedata.east_asian_width(chr(cp)) in ('F', 'W', 'H')
            if w and ea and ea[-1][1] == cp - 1:
                ea[-1][1] = cp
            elif w:
                ea.append([cp, cp])
        f.write("static const std::uint32_t kEastAsianWide[][2] = {\n")
        for i in range(0, len(ea), 6):
            f.write("    " + " ".join("{0x%X, 0x%X}," % tuple(r) for r in ea[i:i + 6]) + "\n")
        f.write("};\n")

if __name__ == '__main__':
    compose()
    marks()
    linebreak()
