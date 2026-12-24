// Font baking: TrueType / OpenType -> MTSDF glyph atlas (core/text: our own font parser, shaper and MSDF generator).
// See macro/core/render/Font.hpp.
//
// Latin-1 is baked when the font loads; every other character the first time it is drawn (GlyphAtlas::Bake), from the
// font itself or else from the first fallback font that has it: MACRO_FONT_FALLBACKS (a ';'-separated list of files),
// then the system's fonts (CJK, Hangul, Indic, Arabic, symbols - see SystemFallbacks). Fallback files are read once
// per process and shared by every font.
#include "macro/core/render/Font.hpp"
#include "macro/render/FontBaker.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "macro/core/Log.hpp"
#include "macro/core/SpinLock.hpp"
#include "macro/core/render/IRenderDevice.hpp"
#include <unordered_map>
#include "macro/core/text/Msdf.hpp"
#include "macro/core/text/OpenType.hpp"
#include "macro/core/text/Bidi.hpp"

namespace macro {

namespace {

// Multi-channel signed distance fields (Chlumsky 2015) with the true distance in alpha: each texel stores distances to
// the outline (0.5 = on it) in three channels whose median keeps corners sharp, so one small atlas draws crisp text at
// any size; the shader turns the median into coverage one screen pixel wide.
constexpr float kBake = 48.0f;   // pixels from ascent to descent
constexpr int kPadding = 4;      // distance range on each side of the outline, in baked pixels
constexpr int kStartSize = 1024, kMaxSize = 2048; // the atlas doubles once when non-Latin text needs room (~1100 CJK glyphs)
constexpr std::size_t kMaxFontBytes = 64u * 1024u * 1024u;

/// One face of a font file (a .ttc holds several).
struct Face {
    std::unique_ptr<text::FontFace> font;
    float scale = 0;      ///< font units -> baked pixels
    std::uint32_t id = 0; ///< 0 = the font itself, others = fallbacks (the high half of Font::byGlyphId keys)
};
bool InitFace(Face& f, const std::vector<unsigned char>& bytes, int index) {
    f.font = text::FontFace::Load(bytes, index);
    if (!f.font) { return false; }
    const float height = float(f.font->ascender - f.font->descender);
    f.scale = kBake / (height > 0 ? height : float(f.font->unitsPerEm));
    return true;
}
std::vector<std::string> SystemFallbacks() {
    std::vector<std::string> files;
    if (const char* env = std::getenv("MACRO_FONT_FALLBACKS")) { // first: the user's own choice
        std::string list = env;
        for (std::size_t start = 0; start <= list.size();) {
            const std::size_t end = std::min(list.find(';', start), list.size());
            if (end > start) { files.push_back(list.substr(start, end - start)); }
            start = end + 1;
        }
    }
#if defined(_WIN32)
    std::string dir = "C:\\Windows\\Fonts\\";
    if (const char* windir = std::getenv("WINDIR")) { dir = std::string(windir) + "\\Fonts\\"; }
    for (const char* f : {"YuGothR.ttc", "YuGothM.ttc", "msgothic.ttc", "meiryo.ttc", "msyh.ttc", "msjh.ttc", "malgun.ttf", "Nirmala.ttf",
                          "segoeui.ttf", "seguiemj.ttf", "seguisym.ttf", "tahoma.ttf", "arial.ttf", "ebrima.ttf"}) {
        files.push_back(dir + f);
    }
#elif defined(__APPLE__)
    // (Hiragino and Apple SD Gothic are CID-keyed CFF collections: our parser reads them; they stay last as before)
    for (const char* f : {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/Library/Fonts/Arial Unicode.ttf",
                          "/System/Library/Fonts/STHeiti Light.ttc", "/System/Library/Fonts/STHeiti Medium.ttc",
                          "/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Apple Color Emoji.ttc", "/System/Library/Fonts/Apple Symbols.ttf",
                          "/System/Library/Fonts/Supplemental/DevanagariMT.ttc", "/System/Library/Fonts/SFArabic.ttf",
                          "/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/AppleSDGothicNeo.ttc"}) {
        files.push_back(f);
    }
#elif !defined(__wasi__) && !defined(__EMSCRIPTEN__)
    for (const char* f : {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                          "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJKjp-Regular.otf",
                          "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf", "/usr/share/fonts/noto/NotoColorEmoji.ttf",
                          "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                          "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                          "/usr/share/fonts/dejavu/DejaVuSans.ttf"}) {
        files.push_back(f);
    }
#endif
    return files;
}

std::shared_ptr<const std::vector<unsigned char>> ReadFile(const std::string& path) {
#if defined(__wasi__) || defined(__EMSCRIPTEN__)
    (void)path;
    return nullptr;
#else
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { return nullptr; }
    std::vector<unsigned char> bytes;
    if (std::fseek(f, 0, SEEK_END) == 0) {
        const long size = std::ftell(f);
        if (size > 12 && std::size_t(size) <= kMaxFontBytes && std::fseek(f, 0, SEEK_SET) == 0) {
            bytes.resize(std::size_t(size));
            if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) { bytes.clear(); }
        }
    }
    std::fclose(f);
    return bytes.empty() ? nullptr : std::make_shared<const std::vector<unsigned char>>(std::move(bytes));
#endif
}

FontImageDecoder& ImageDecoder() { static FontImageDecoder d; return d; } // (set once by the render module at start-up)

/// The fallback faces, opened lazily: file by file only until one has the character asked for. Process-wide.
class Fallbacks {
public:
    static Fallbacks& Get() { static Fallbacks f; return f; }
    /// The first fallback face with a glyph for `codepoint` (null: none has it).
    const Face* Find(std::uint32_t codepoint) {
        LockGuard lock(m_mutex); // (font loads are rare: a spin lock is fine, and wasm has no std::mutex)
        if (!m_listed) { m_files = SystemFallbacks(), m_listed = true; }
        for (std::size_t i = 0;; ++i) {
            while (i >= m_faces.size() && m_nextFile < m_files.size()) { Open(m_files[m_nextFile++]); }
            if (i >= m_faces.size()) { return nullptr; }
            if (m_faces[i]->font->GlyphIndex(codepoint) != 0) { return m_faces[i].get(); }
        }
    }

    /// The fallback face with this id (Face::id), or null.
    const Face* ById(std::uint32_t id) {
        LockGuard lock(m_mutex);
        return id >= 1 && id <= m_faces.size() ? m_faces[id - 1].get() : nullptr;
    }

private:
    void Open(const std::string& path) {
        auto bytes = ReadFile(path);
        if (!bytes) { return; }
        int opened = 0;
        const int faces = std::min(text::FontFace::FaceCount(*bytes), 4);
        for (int index = 0; index < faces; ++index) { // a collection's first faces (regular weights come first)
            auto face = std::make_unique<Face>();
            if (!InitFace(*face, *bytes, index)) { break; }
            face->id = std::uint32_t(m_faces.size() + 1);
            m_faces.push_back(std::move(face)), ++opened;
        }
        if (opened) { LogPrintf(LogLevel::Debug, "[font] fallback %s (%d face%s)\n", path.c_str(), opened, opened == 1 ? "" : "s"); }
    }
    SpinLock m_mutex;
    std::vector<std::string> m_files;
    std::vector<std::unique_ptr<Face>> m_faces; // (pointers stay valid as the list grows)
    std::size_t m_nextFile = 0;
    bool m_listed = false;
};

/// One font's atlas: the CPU copy of the MTSDF texels, the shelf packer's pen, the GPU texture to update, and a cache
/// of shaped lines (UI text is drawn every frame; shaping it once is enough).
class GlyphAtlas final : public FontGlyphSource {
public:
    explicit GlyphAtlas(const std::vector<unsigned char>& bytes) : m_texels(std::size_t(kStartSize) * kStartSize, 0u) {
        m_ok = InitFace(m_face, bytes, 0);
    }
    bool Ok() const { return m_ok; }
    const Face& Primary() const { return m_face; }
    void Attach(IRenderDevice* device, TextureId texture) { m_device = device, m_texture = texture; }

    /// Packs glyph `glyph` of `face` and describes it in `g`; false only when the atlas is full.
    bool Add(const Face& face, std::uint32_t glyph, Font& font, Font::Glyph& g) {
        g = {};
        g.advance = face.font->Advance(glyph) * face.scale;
        g.present = true;
        if (face.font->HasColorGlyphs()) {
            int w = 0, h = 0;
            float x0 = 0, y0 = 0, advance = g.advance;
            std::vector<std::uint8_t> rgba;
            if (ColorGlyph(face, glyph, m_device && m_device->LinearBlending(), w, h, x0, y0, advance, rgba)) {
                if (!Place(w, h, rgba, font, g)) { g.present = false; return false; }
                g.x0 = x0, g.y0 = y0, g.x1 = x0 + float(w), g.y1 = y0 + float(h), g.advance = advance, g.color = true;
                return true;
            }
        }
        std::vector<text::PathCommand> path;
        text::MsdfGlyph m;
        if (!face.font->Outline(glyph, path) || !text::GenerateMsdf(path, face.scale, float(kPadding), m)) { return true; } // empty (space)
        const int w = m.width, h = m.height;
        if (m_penX + w + 1 > m_size) { m_penX = 1, m_penY += m_rowHeight + 1, m_rowHeight = 0; }
        if (m_penY + h + 1 > m_size && !Grow(font)) { g.present = false; return false; }
        for (int y = 0; y < h; ++y) {
            std::memcpy(&m_texels[std::size_t(m_penY + y) * std::size_t(m_size) + std::size_t(m_penX)], &m.pixels[std::size_t(y) * std::size_t(w) * 4], std::size_t(w) * 4);
        }
        const float size = float(m_size);
        g.u0 = float(m_penX) / size, g.v0 = float(m_penY) / size, g.u1 = float(m_penX + w) / size, g.v1 = float(m_penY + h) / size;
        g.x0 = -m.originX, g.y0 = -m.originY, g.x1 = g.x0 + float(w), g.y1 = g.y0 + float(h);
        m_penX += w + 1;
        m_rowHeight = std::max(m_rowHeight, h);
        m_dirty = true;
        return true;
    }

    /// Packs RGBA8 texels (rows top-down) into the atlas; g gets their UVs. False when the atlas is full.
    bool Place(int w, int h, const std::vector<std::uint8_t>& rgba, Font& font, Font::Glyph& g) {
        if (m_penX + w + 1 > m_size) { m_penX = 1, m_penY += m_rowHeight + 1, m_rowHeight = 0; }
        if (m_penY + h + 1 > m_size && !Grow(font)) { return false; }
        for (int y = 0; y < h; ++y) {
            std::memcpy(&m_texels[std::size_t(m_penY + y) * std::size_t(m_size) + std::size_t(m_penX)], &rgba[std::size_t(y) * std::size_t(w) * 4], std::size_t(w) * 4);
        }
        const float size = float(m_size);
        g.u0 = float(m_penX) / size, g.v0 = float(m_penY) / size, g.u1 = float(m_penX + w) / size, g.v1 = float(m_penY + h) / size;
        m_penX += w + 1;
        m_rowHeight = std::max(m_rowHeight, h);
        m_dirty = true;
        return true;
    }

    /// A colour glyph at the bake size: a bitmap emoji scaled down (area average), or COLR layers composited from
    /// their distance fields. Straight alpha; colours linear when the device blends in linear light (the atlas is
    /// not an sRGB texture), else as stored. Quad in baked pixels.
    static bool ColorGlyph(const Face& face, std::uint32_t glyph, bool linear, int& w, int& h, float& x0, float& y0, float& advance, std::vector<std::uint8_t>& out) {
        const float pixelsPerEm = face.scale * float(face.font->unitsPerEm);
        static const auto linearTable = [] { std::array<float, 256> t{}; for (int i = 0; i < 256; ++i) { const float v = float(i) / 255.0f; t[std::size_t(i)] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); } return t; }();
        static const auto storedTable = [] { std::array<float, 256> t{}; for (int i = 0; i < 256; ++i) { t[std::size_t(i)] = float(i) / 255.0f; } return t; }();
        const std::array<float, 256>& toLinear = linear ? linearTable : storedTable;
        text::FontFace::ColorBitmap bm;
        const FontImageDecoder& decode = ImageDecoder();
        if (decode && face.font->BitmapGlyph(glyph, pixelsPerEm, bm)) {
            int sw = 0, sh = 0;
            std::vector<std::uint8_t> src;
            if (!decode(bm.png, sw, sh, src) || sw <= 0 || sh <= 0 || src.size() < std::size_t(sw) * std::size_t(sh) * 4) { return false; }
            const float s = pixelsPerEm / std::max(bm.ppem, 1.0f);
            w = std::max(1, int(std::lround(float(sw) * s))), h = std::max(1, int(std::lround(float(sh) * s)));
            out.assign(std::size_t(w) * std::size_t(h) * 4, 0);
            for (int y = 0; y < h; ++y) { // box filter over the source texels each target texel covers (premultiplied)
                const int sy0 = y * sh / h, sy1 = std::max(sy0 + 1, (y + 1) * sh / h);
                for (int x = 0; x < w; ++x) {
                    const int sx0 = x * sw / w, sx1 = std::max(sx0 + 1, (x + 1) * sw / w);
                    float r = 0, gg = 0, b = 0, a = 0;
                    for (int yy = sy0; yy < sy1; ++yy) {
                        for (int xx = sx0; xx < sx1; ++xx) {
                            const std::uint8_t* p = &src[(std::size_t(yy) * std::size_t(sw) + std::size_t(xx)) * 4];
                            const float al = float(p[3]) / 255.0f;
                            r += toLinear[p[0]] * al, gg += toLinear[p[1]] * al, b += toLinear[p[2]] * al, a += al;
                        }
                    }
                    const float n = float((sy1 - sy0) * (sx1 - sx0));
                    std::uint8_t* q = &out[(std::size_t(y) * std::size_t(w) + std::size_t(x)) * 4];
                    if (a > 0) { q[0] = std::uint8_t(std::lround(std::min(r / a, 1.0f) * 255)), q[1] = std::uint8_t(std::lround(std::min(gg / a, 1.0f) * 255)), q[2] = std::uint8_t(std::lround(std::min(b / a, 1.0f) * 255)); }
                    q[3] = std::uint8_t(std::lround(a / n * 255));
                }
            }
            x0 = bm.bearingX * s;
            y0 = bm.fromBottom ? -(bm.bottomY * s + float(h)) : -bm.bearingY * s; // (y down from the baseline)
            if (bm.advance > 0) { advance = bm.advance * s; }
            return true;
        }
        std::vector<text::FontFace::ColorLayer> layers;
        if (!face.font->ColorLayers(glyph, layers)) { return false; }
        struct Layer { text::MsdfGlyph m; std::uint32_t rgba; };
        std::vector<Layer> made;
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        std::vector<text::PathCommand> path;
        for (const auto& l : layers) {
            Layer m;
            m.rgba = l.foreground ? 0xFFFFFFFFu : l.rgba; // (the text colour multiplies a white layer)
            if (!face.font->Outline(l.glyph, path) || !text::GenerateMsdf(path, face.scale, float(kPadding), m.m)) { continue; }
            minX = std::min(minX, -m.m.originX), minY = std::min(minY, -m.m.originY);
            maxX = std::max(maxX, float(m.m.width) - m.m.originX), maxY = std::max(maxY, float(m.m.height) - m.m.originY);
            made.push_back(std::move(m));
        }
        if (made.empty()) { return false; }
        w = int(std::ceil(maxX - minX)), h = int(std::ceil(maxY - minY));
        std::vector<float> acc(std::size_t(w) * std::size_t(h) * 4, 0.0f); // premultiplied linear
        for (const Layer& l : made) {
            const float cr = toLinear[l.rgba >> 24], cg = toLinear[(l.rgba >> 16) & 255], cb = toLinear[(l.rgba >> 8) & 255], ca = float(l.rgba & 255) / 255.0f;
            const int ox = int(std::lround(-l.m.originX - minX)), oy = int(std::lround(-l.m.originY - minY));
            for (int y = 0; y < l.m.height; ++y) {
                for (int x = 0; x < l.m.width; ++x) {
                    const int tx = x + ox, ty = y + oy;
                    if (tx < 0 || ty < 0 || tx >= w || ty >= h) { continue; }
                    const float d = float(l.m.pixels[(std::size_t(y) * std::size_t(l.m.width) + std::size_t(x)) * 4 + 3]) / 255.0f;
                    const float cover = std::clamp((d - 0.5f) * 2.0f * float(kPadding) + 0.5f, 0.0f, 1.0f) * ca;
                    float* p = &acc[(std::size_t(ty) * std::size_t(w) + std::size_t(tx)) * 4];
                    p[0] = cr * cover + p[0] * (1 - cover), p[1] = cg * cover + p[1] * (1 - cover), p[2] = cb * cover + p[2] * (1 - cover), p[3] = cover + p[3] * (1 - cover);
                }
            }
        }
        out.assign(acc.size(), 0);
        for (std::size_t i = 0; i < acc.size(); i += 4) {
            const float a = acc[i + 3];
            if (a > 0) { for (int k = 0; k < 3; ++k) { out[i + std::size_t(k)] = std::uint8_t(std::lround(std::min(acc[i + std::size_t(k)] / a, 1.0f) * 255)); } }
            out[i + 3] = std::uint8_t(std::lround(a * 255));
        }
        x0 = minX, y0 = minY;
        return true;
    }

    /// Latin-1 at load.
    bool BakeLatin(Font& font) {
        for (std::uint32_t cp = Font::kFirst; cp <= Font::kLast; ++cp) {
            const std::uint32_t glyph = m_face.font->GlyphIndex(cp);
            if (glyph == 0 && cp != ' ') { continue; } // a fallback may have it (Bake)
            if (!Add(m_face, glyph, font, font.glyphs[cp - Font::kFirst])) { return false; }
        }
        return true;
    }

    void Bake(std::uint32_t codepoint, Font& font) override {
        Font::Glyph g;
        const Face* face = m_face.font->GlyphIndex(codepoint) != 0 ? &m_face : Fallbacks::Get().Find(codepoint);
        if (!face || !Add(*face, face->font->GlyphIndex(codepoint), font, g)) { g = {}; } // nobody has it (or the atlas is full)
        font.more[codepoint] = g;
        if (!face && !m_warned) {
            m_warned = true;
            LogPrintf(LogLevel::Warning, "[font] no font has U+%04X (more may follow): set MACRO_FONT_FALLBACKS to a font file that does\n", codepoint);
        }
    }

    const Font::Glyph* GlyphById(const Face& face, std::uint32_t glyph, Font& font) {
        const std::uint64_t key = std::uint64_t(face.id) << 32 | glyph;
        auto it = font.byGlyphId.find(key);
        if (it == font.byGlyphId.end()) {
            Font::Glyph g;
            if (!Add(face, glyph, font, g)) { g = {}; }
            it = font.byGlyphId.emplace(key, g).first;
        }
        return it->second.present ? &it->second : nullptr;
    }

    bool Shape(std::string_view text, Font& font, std::vector<FontPlacedGlyph>& out, float& advance) override {
        // the cache keeps glyph keys, not pointers: the Font may have been copied or moved since (asset storage)
        if (const auto it = m_shaped.find(std::string(text)); it != m_shaped.end()) {
            out.clear();
            for (const CachedGlyph& c : it->second.glyphs) {
                const Font::Glyph* g = nullptr;
                if (c.key == kQuestion) { g = font.Find('?'); }
                else if (const auto f = font.byGlyphId.find(c.key); f != font.byGlyphId.end() && f->second.present) { g = &f->second; }
                else if (const Face* face = c.key >> 32 == 0 ? &m_face : Fallbacks::Get().ById(std::uint32_t(c.key >> 32))) {
                    g = GlyphById(*face, std::uint32_t(c.key), font);
                }
                if (g) { out.push_back({g, c.x, c.y}); }
            }
            advance = it->second.advance;
            return true;
        }
        out.clear();
        std::vector<CachedGlyph> keys;
        float pen = 0;
        // bidi runs in display order (UAX #9, paragraph direction from the first strong character); inside each, runs
        // of characters drawn from the same face (the font, else the fallback that has them). Marks stay with the run
        // before them so they can attach to their base.
        std::vector<text::ShapedGlyph> shaped;
        auto shapeRun = [&](std::size_t start, std::size_t end, const Face* face, bool rtl) {
            if (end <= start || !face) { return; }
            text::ShapeOptions options;
            options.rtl = rtl;
            text::Shape(*face->font, text.substr(start, end - start), shaped, options);
            for (const text::ShapedGlyph& sg : shaped) {
                const Font::Glyph* g = sg.glyph ? GlyphById(*face, sg.glyph, font) : nullptr;
                if (!g && sg.glyph == 0) { g = font.Find('?'); }
                if (g) {
                    const float x = pen + sg.xOffset * face->scale, y = -sg.yOffset * face->scale;
                    out.push_back({g, x, y});
                    keys.push_back({sg.glyph == 0 ? kQuestion : (std::uint64_t(face->id) << 32 | sg.glyph), x, y});
                }
                pen += (g && sg.glyph == 0 ? g->advance : sg.xAdvance * face->scale);
            }
        };
        struct FaceRun { std::size_t start, end; const Face* face; };
        std::vector<FaceRun> faceRuns;
        auto shapeSpan = [&](std::size_t from, std::size_t to, bool rtl) {
            faceRuns.clear();
            for (std::size_t i = from; i < to;) {
                const std::size_t at = i;
                const unsigned char c = static_cast<unsigned char>(text[i]);
                std::uint32_t cp = 0xfffd;
                std::size_t n = 1;
                if (c < 0x80) { cp = c; }
                else if ((c & 0xe0) == 0xc0 && i + 1 < to) { cp = (c & 31u) << 6 | (text[i + 1] & 63u), n = 2; }
                else if ((c & 0xf0) == 0xe0 && i + 2 < to) { cp = (c & 15u) << 12 | (text[i + 1] & 63u) << 6 | (text[i + 2] & 63u), n = 3; }
                else if ((c & 0xf8) == 0xf0 && i + 3 < to) { cp = (c & 7u) << 18 | (text[i + 1] & 63u) << 12 | (text[i + 2] & 63u) << 6 | (text[i + 3] & 63u), n = 4; }
                i += n;
                const bool combining = (cp >= 0x300 && cp < 0x370) || (cp >= 0x1ab0 && cp < 0x1b00) || (cp >= 0x20d0 && cp < 0x2100) ||
                                       (cp >= 0xfe20 && cp < 0xfe30) || (cp >= 0x590 && text::JoiningType(cp) == 5); // 5 = transparent
                const Face* face = m_face.font->GlyphIndex(cp) != 0 || cp < 0x20 ? &m_face : Fallbacks::Get().Find(cp);
                if (!face) { face = &m_face; } // drawn as '?'
                if (!faceRuns.empty() && (face == faceRuns.back().face || combining)) { faceRuns.back().end = i; continue; }
                faceRuns.push_back({at, i, face});
            }
            if (rtl) { std::reverse(faceRuns.begin(), faceRuns.end()); }
            for (const FaceRun& r : faceRuns) { shapeRun(r.start, r.end, r.face, rtl); }
        };
        if (text::HasRightToLeft(text)) {
            std::vector<text::BidiRun> runs;
            text::BidiLine(text, -1, runs);
            for (const text::BidiRun& r : runs) { shapeSpan(r.start, r.end, r.rtl()); }
        } else {
            shapeSpan(0, text.size(), false);
        }
        advance = pen;
        if (m_shaped.size() > 4096) { m_shaped.clear(); } // (a cache, not a record: start again when it grows)
        m_shaped.emplace(std::string(text), Shaped{std::move(keys), advance});
        return true;
    }

    void Flush() override {
        if (!m_dirty || !m_device) { return; }
        m_dirty = false;
        TextureDesc desc{m_size, m_size};
        desc.filter = TextureFilter::Linear;
        desc.srgb = false; // distances, not colours
        m_device->UpdateTexture(m_texture, desc, m_texels.data());
    }

    /// RGBA texels: rgb = multi-channel distance, alpha = true distance (Shape::SdfGlyph takes the median of rgb).
    void Rgba(std::vector<std::uint32_t>& rgba) const { rgba = m_texels; }
    int Size() const { return m_size; }

private:
    /// Doubles the atlas (the old content stays at the top left; every glyph's UVs halve). False at the maximum size.
    bool Grow(Font& font) {
        if (m_size >= kMaxSize) {
            if (!m_fullWarned) { m_fullWarned = true, LogPrintf(LogLevel::Warning, "[font] glyph atlas full (%dx%d): new characters draw as '?'\n", m_size, m_size); }
            return false;
        }
        const int size = m_size * 2;
        std::vector<std::uint32_t> texels(std::size_t(size) * std::size_t(size), 0u);
        for (int y = 0; y < m_size; ++y) { std::memcpy(&texels[std::size_t(y) * std::size_t(size)], &m_texels[std::size_t(y) * std::size_t(m_size)], std::size_t(m_size) * 4); }
        m_texels.swap(texels);
        auto halve = [](Font::Glyph& g) { g.u0 *= 0.5f, g.v0 *= 0.5f, g.u1 *= 0.5f, g.v1 *= 0.5f; };
        for (Font::Glyph& g : font.glyphs) { halve(g); }
        for (auto& [cp, g] : font.more) { halve(g); }
        for (auto& [id, g] : font.byGlyphId) { halve(g); }
        // The pen continues below what is packed (the new right half of the old rows stays empty: simpler, and
        // there is room for ~1000 more glyphs anyway).
        m_penX = 1, m_penY += m_rowHeight + 1, m_rowHeight = 0;
        m_size = size;
        font.atlasWidth = font.atlasHeight = size;
        m_dirty = true;
        return true;
    }

    static constexpr std::uint64_t kQuestion = ~std::uint64_t(0);
    struct CachedGlyph { std::uint64_t key; float x, y; };
    struct Shaped { std::vector<CachedGlyph> glyphs; float advance = 0; };
    Face m_face;
    std::vector<std::uint32_t> m_texels; // (empty texels are 0: far outside every glyph)
    std::unordered_map<std::string, Shaped> m_shaped;
    int m_size = kStartSize, m_penX = 1, m_penY = 1, m_rowHeight = 0;
    IRenderDevice* m_device = nullptr;
    TextureId m_texture{};
    bool m_ok = false, m_dirty = false, m_warned = false, m_fullWarned = false;
};

} // namespace

std::shared_ptr<FontGlyphSource> BakeFont(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba) {
    // Our parser reads only inside the file's bytes (hostile fonts cannot make it read out of bounds); the size is capped.
    if (bytes.size() < 12 || bytes.size() > kMaxFontBytes) { return nullptr; }
    const std::vector<unsigned char> copy(reinterpret_cast<const unsigned char*>(bytes.data()), reinterpret_cast<const unsigned char*>(bytes.data()) + bytes.size());
    auto atlas = std::make_shared<GlyphAtlas>(copy);
    if (!atlas->Ok()) { return nullptr; }
    font = Font{};
    const Face& face = atlas->Primary();
    font.bakedHeight = kBake;
    font.ascent = float(face.font->ascender) * face.scale;
    if (const text::GlyphBounds xb = face.font->Bounds(face.font->GlyphIndex('x')); !xb.empty) { font.xHeight = xb.y1 * face.scale; }
    font.descent = -float(face.font->descender) * face.scale;
    font.lineGap = float(face.font->lineGap) * face.scale;
    font.atlasWidth = font.atlasHeight = kStartSize;
    font.sdf = true, font.msdf = true;
    font.sdfSpread = float(kPadding);
    if (!atlas->BakeLatin(font)) { return nullptr; }
    atlas->Rgba(rgba);
    font.source = atlas;
    return atlas;
}

void AttachFontTexture(Font& font, IRenderDevice* device) {
    if (auto* atlas = dynamic_cast<GlyphAtlas*>(font.source.get())) { atlas->Attach(device, font.texture); }
}

bool BakeFontAtlas(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba) {
    if (!BakeFont(bytes, font, rgba)) { return false; }
    font.source.reset(); // Latin-1 only (tools, tests): nothing baked later (and no shaping: characters one by one)
    return true;
}

void SetFontImageDecoder(FontImageDecoder decoder) { ImageDecoder() = std::move(decoder); }

} // namespace macro
