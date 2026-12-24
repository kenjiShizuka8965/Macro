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

if __name__ == '__main__':
    compose()
    marks()
