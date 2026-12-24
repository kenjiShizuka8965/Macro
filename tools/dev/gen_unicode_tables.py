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

BIDI_CLASSES = ['L', 'R', 'AL', 'EN', 'ES', 'ET', 'AN', 'CS', 'NSM', 'BN', 'B', 'S', 'WS', 'ON', 'LRE', 'LRO', 'RLE', 'RLO',
                'PDF', 'LRI', 'RLI', 'FSI', 'PDI']
JOINING = ['U', 'R', 'L', 'D', 'C', 'T']

def bidi(ppucd):
    # needs ICU's preparsed UCD (icu4c/source/data/unidata/ppucd.txt): bidi classes, paired brackets, mirroring and
    # Arabic joining types, which Python's unicodedata does not have
    default = {}
    blocks = []
    cps = {}
    version = '?'
    def parse(fields):
        props = {}
        for f in fields:
            if '=' in f:
                k, v = f.split('=', 1)
                props[k] = v
        return props
    def rng(text):
        a, _, b = text.partition('..')
        return int(a, 16), int(b or a, 16)
    for line in open(ppucd, encoding='utf-8'):
        parts = line.rstrip('\n').split(';')
        if parts[0] == 'ucd':
            version = parts[1]
        elif parts[0] == 'defaults':
            default = parse(parts[2:])
        elif parts[0] == 'block':
            blocks.append((rng(parts[1]), parse(parts[2:])))
        elif parts[0] == 'cp':
            lo, hi = rng(parts[1])
            props = parse(parts[2:])
            for cp in range(lo, hi + 1):
                cps[cp] = props
    blocks.sort()
    import bisect
    starts = [b[0][0] for b in blocks]
    def prop(cp, key):
        p = cps.get(cp)
        if p and key in p:
            return p[key]
        i = bisect.bisect_right(starts, cp) - 1
        if i >= 0 and blocks[i][0][0] <= cp <= blocks[i][0][1] and key in blocks[i][1]:
            return blocks[i][1][key]
        return default.get(key)
    def ranges(key, names, fallback):
        out, prev = [], None
        for cp in range(0x110000):
            v = prop(cp, key) or fallback
            k = names.index(v) if v in names else names.index(fallback)
            if k != prev:
                out.append((cp, k))
                prev = k
        return out
    bc = ranges('bc', BIDI_CLASSES, 'L')
    jt = ranges('jt', JOINING, 'U')
    brackets, mirrors = [], []
    for cp, p in sorted(cps.items()):
        if 'bpb' in p and p.get('bpt') in ('o', 'c'):
            brackets.append((cp, int(p['bpb'], 16), 0 if p['bpt'] == 'o' else 1))
        if 'bmg' in p:
            mirrors.append((cp, int(p['bmg'], 16)))
    with open('core/src/text/UnicodeBidi.inc', 'w') as f:
        f.write("// Generated from ICU's preparsed UCD (Unicode %s, icu4c/source/data/unidata/ppucd.txt) by\n"
                "// tools/dev/gen_unicode_tables.py --ppucd FILE: bidi classes, Arabic joining types, paired brackets, mirroring.\n" % version)
        f.write("enum BidiClass : std::uint8_t { " + ", ".join("BC_" + c for c in BIDI_CLASSES) + " };\n")
        f.write("enum JoiningType : std::uint8_t { " + ", ".join("JT_" + c for c in JOINING) + " };\n")
        for name, rows in (('kBidiClassRanges', bc), ('kJoiningRanges', jt)):
            f.write("static const std::uint32_t %s[][2] = {\n" % name)
            for i in range(0, len(rows), 6):
                f.write("    " + " ".join("{0x%X, %d}," % r for r in rows[i:i + 6]) + "\n")
            f.write("};\n")
        f.write("static const std::uint32_t kBrackets[][3] = { // code point, its pair, 0 = opening / 1 = closing\n")
        for i in range(0, len(brackets), 6):
            f.write("    " + " ".join("{0x%X, 0x%X, %d}," % r for r in brackets[i:i + 6]) + "\n")
        f.write("};\n")
        f.write("static const std::uint32_t kMirrors[][2] = {\n")
        for i in range(0, len(mirrors), 6):
            f.write("    " + " ".join("{0x%X, 0x%X}," % r for r in mirrors[i:i + 6]) + "\n")
        f.write("};\n")

if __name__ == '__main__':
    import sys
    if '--ppucd' in sys.argv:
        bidi(sys.argv[sys.argv.index('--ppucd') + 1])
        sys.exit(0)
    compose()
    marks()
    linebreak()
