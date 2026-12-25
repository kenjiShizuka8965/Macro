#!/usr/bin/env python3
"""Regenerates tests/data/shape_golden.inc: HarfBuzz (uharfbuzz) shaping results the engine's shaper must match.

The Arabic / Hebrew cases use tests/data/fonts/DejaVuSans-subset.ttf, a subset of DejaVu Sans (its licence is
beside it) cut to the test strings with every layout feature kept. Re-cut it with --subset PATH/TO/DejaVuSans.ttf.
pip install uharfbuzz fonttools
"""
import sys, uharfbuzz as hb

NOTO = "assets/fonts/NotoSans-Regular.ttf"
ARCHIVO = "tests/data/fonts/ArchivoBlack-Regular.ttf"
DEJAVU = "tests/data/fonts/DejaVuSans-subset.ttf"
CASES = [  # font, text, right-to-left
    (NOTO, "office AV", False), (NOTO, "naïve café", False), (NOTO, "ae\u0301 o\u0308", False), (NOTO, "Привет", False),
    (NOTO, "Ta To", False), (ARCHIVO, "WAVE fi", False), (ARCHIVO, "Te Yo", False),
    (NOTO, "Ἀθῆναι αβγ", False),                              # Greek with precomposed polytonic letters
    (DEJAVU, "السلام عليكم", True),                          # Arabic joining forms + the lam-alef ligature
    (DEJAVU, "بيت", True), (DEJAVU, "ـبـ", True),             # initial / medial / final, tatweel
    (DEJAVU, "שָׁלוֹם", True),                                 # Hebrew points (marks on their bases)
    (DEJAVU, "رَبَّنا", True),                                  # fatha typed before shadda: reordered, then marks placed
    (DEJAVU, "Привет мир", False),
]

def subset(src):
    from fontTools import subset as fs
    text = "".join(t for f, t, _ in CASES if f == DEJAVU)
    opts = fs.Options(); opts.layout_features = ["*"]; opts.name_IDs = ["*"]; opts.notdef_outline = True
    font = fs.load_font(src, opts); s = fs.Subsetter(opts); s.populate(text=text); s.subset(font)
    fs.save_font(font, DEJAVU, opts)

def c_string(t):
    return "".join(c if c.isascii() and c not in '"\\' else "".join('\\x%02x""' % b for b in c.encode()) for c in t)

def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--subset": subset(sys.argv[2])
    out = ["struct GoldenShape { const char* font; const char* text; std::vector<std::array<int, 4>> glyphs; bool rtl = false; };",
           "static const GoldenShape kGoldenShapes[] = { // HarfBuzz results (uharfbuzz %s), glyph, advance, x / y offset" % hb.__version__]
    for font, text, rtl in CASES:
        face = hb.Face(open(font, "rb").read()); f = hb.Font(face)
        buf = hb.Buffer(); buf.add_str(text); buf.guess_segment_properties()
        hb.shape(f, buf, {})
        glyphs = ", ".join("{%d, %d, %d, %d}" % (i.codepoint, p.x_advance, p.x_offset, p.y_offset) for i, p in zip(buf.glyph_infos, buf.glyph_positions))
        assert (buf.direction == "rtl") == rtl, text
        out.append('    {"%s", "%s", {%s}%s},' % (font, c_string(text), glyphs, ", true" if rtl else ""))
    out.append("};")
    open("tests/data/shape_golden.inc", "w").write("\n".join(out) + "\n")

main()
