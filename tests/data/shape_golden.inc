struct GoldenShape { const char* font; const char* text; std::vector<std::array<int, 4>> glyphs; };
static const GoldenShape kGoldenShapes[] = { // HarfBuzz results (uharfbuzz 0.57), glyph, advance, x / y offset
    {"assets/fonts/NotoSans-Regular.ttf", "office AV", {{82, 605, 0, 0}, {1656, 946, 0, 0}, {70, 480, 0, 0}, {72, 564, 0, 0}, {3, 260, 0, 0}, {36, 599, 0, 0}, {57, 600, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "na\xc3""\xaf""ve caf\xc3""\xa9""", {{81, 618, 0, 0}, {68, 561, 0, 0}, {177, 258, 0, 0}, {89, 508, 0, 0}, {72, 564, 0, 0}, {3, 260, 0, 0}, {70, 480, 0, 0}, {68, 561, 0, 0}, {73, 344, 0, 0}, {171, 564, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "ae\xcc""\x81"" o\xcc""\x88""", {{68, 561, 0, 0}, {171, 564, 0, 0}, {3, 260, 0, 0}, {184, 605, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "\xd0""\x9f""\xd1""\x80""\xd0""\xb8""\xd0""\xb2""\xd0""\xb5""\xd1""\x82""", {{439, 733, 0, 0}, {472, 608, 0, 0}, {464, 621, 0, 0}, {458, 564, 0, 0}, {461, 541, 0, 0}, {474, 465, 0, 0}}},
    {"assets/fonts/NotoSans-Regular.ttf", "Ta To", {{55, 476, 0, 0}, {68, 561, 0, 0}, {3, 260, 0, 0}, {55, 486, 0, 0}, {82, 605, 0, 0}}},
    {"tests/data/fonts/ArchivoBlack-Regular.ttf", "WAVE fi", {{117, 1000, 0, 0}, {4, 723, 0, 0}, {116, 778, 0, 0}, {28, 722, 0, 0}, {3, 333, 0, 0}, {264, 667, 0, 0}}},
    {"tests/data/fonts/ArchivoBlack-Regular.ttf", "Te Yo", {{100, 662, 0, 0}, {156, 667, 0, 0}, {3, 333, 0, 0}, {123, 693, 0, 0}, {205, 667, 0, 0}}},
};
