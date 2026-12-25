struct GoldenShape { const char* font; const char* text; std::vector<std::array<int, 4>> glyphs; bool rtl = false; };
static const GoldenShape kGoldenShapes[] = { // HarfBuzz results (uharfbuzz 0.57.0), glyph, advance, x / y offset
    {"assets/fonts/NotoSans-Regular.ttf", "office AV", {{82, 605, 0, 0}, {1656, 946, 0, 0}, {70, 480, 0, 0}, {72, 564, 0, 0}, {3, 260, 0, 0}, {36, 599, 0, 0}, {57, 600, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "na\xc3""\xaf""ve caf\xc3""\xa9""", {{81, 618, 0, 0}, {68, 561, 0, 0}, {177, 258, 0, 0}, {89, 508, 0, 0}, {72, 564, 0, 0}, {3, 260, 0, 0}, {70, 480, 0, 0}, {68, 561, 0, 0}, {73, 344, 0, 0}, {171, 564, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "ae\xcc""\x81"" o\xcc""\x88""", {{68, 561, 0, 0}, {171, 564, 0, 0}, {3, 260, 0, 0}, {184, 605, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "\xd0""\x9f""\xd1""\x80""\xd0""\xb8""\xd0""\xb2""\xd0""\xb5""\xd1""\x82""", {{439, 733, 0, 0}, {472, 608, 0, 0}, {464, 621, 0, 0}, {458, 564, 0, 0}, {461, 541, 0, 0}, {474, 465, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "Ta To", {{55, 476, 0, 0}, {68, 561, 0, 0}, {3, 260, 0, 0}, {55, 486, 0, 0}, {82, 605, 0, 0}}},
    {"tests/data/fonts/ArchivoBlack-Regular.ttf", "WAVE fi", {{117, 1000, 0, 0}, {4, 723, 0, 0}, {116, 778, 0, 0}, {28, 722, 0, 0}, {3, 333, 0, 0}, {264, 667, 0, 0}}},
    {"tests/data/fonts/ArchivoBlack-Regular.ttf", "Te Yo", {{100, 662, 0, 0}, {156, 667, 0, 0}, {3, 333, 0, 0}, {123, 693, 0, 0}, {205, 667, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "\xe1""\xbc""\x88""\xce""\xb8""\xe1""\xbf""\x86""\xce""\xbd""\xce""\xb1""\xce""\xb9"" \xce""\xb1""\xce""\xb2""\xce""\xb3""", {{2987, 694, 0, 0}, {388, 594, 0, 0}, {3182, 603, 0, 0}, {393, 506, 0, 0}, {381, 623, 0, 0}, {389, 332, 0, 0}, {3, 260, 0, 0}, {381, 623, 0, 0}, {382, 593, 0, 0}, {383, 516, 0, 0}}},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd8""\xa7""\xd9""\x84""\xd8""\xb3""\xd9""\x84""\xd8""\xa7""\xd9""\x85"" \xd8""\xb9""\xd9""\x84""\xd9""\x8a""\xd9""\x83""\xd9""\x85""", {{62, 1363, 0, 0}, {58, 1131, 0, 0}, {71, 618, 0, 0}, {61, 678, 0, 0}, {54, 1222, 0, 0}, {1, 651, 0, 0}, {27, 1268, 0, 0}, {73, 1222, 0, 0}, {52, 1827, 0, 0}, {60, 624, 0, 0}, {18, 569, 0, 0}}, true},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd8""\xa8""\xd9""\x8a""\xd8""\xaa""", {{46, 2011, 0, 0}, {71, 618, 0, 0}, {44, 570, 0, 0}}, true},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd9""\x80""\xd8""\xa8""\xd9""\x80""", {{24, 600, 0, 0}, {45, 618, 0, 0}, {24, 600, 0, 0}}, true},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd7""\xa9""\xd6""\xb8""\xd7""\x81""\xd7""\x9c""\xd7""\x95""\xd6""\xb9""\xd7""\x9d""", {{16, 1359, 0, 0}, {12, 0, 0, 0}, {14, 558, 0, 0}, {15, 1164, 0, 0}, {11, 0, 0, 0}, {13, 0, 0, 0}, {17, 1451, 0, 0}}, true},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd8""\xb1""\xd9""\x8e""\xd8""\xa8""\xd9""\x8e""\xd9""\x91""\xd9""\x86""\xd8""\xa7""", {{42, 624, 0, 0}, {67, 618, 0, 0}, {79, 0, -213, -200}, {44, 570, 0, 0}, {31, 0, 188, -450}, {21, 989, 0, 0}}, true},
    {"tests/data/fonts/DejaVuSans-subset.ttf", "\xd0""\x9f""\xd1""\x80""\xd0""\xb8""\xd0""\xb2""\xd0""\xb5""\xd1""\x82"" \xd0""\xbc""\xd0""\xb8""\xd1""\x80""", {{4, 1540, 0, 0}, {9, 1300, 0, 0}, {7, 1331, 0, 0}, {5, 1207, 0, 0}, {6, 1260, 0, 0}, {10, 1193, 0, 0}, {1, 651, 0, 0}, {8, 1545, 0, 0}, {7, 1331, 0, 0}, {9, 1300, 0, 0}}},
};
