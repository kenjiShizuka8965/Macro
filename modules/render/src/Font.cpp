// Font baking: TrueType / OpenType -> signed-distance-field glyph atlas (stb_truetype). See macro/core/render/Font.hpp.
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
#include "stb_truetype.h" // implementation in stb_impl.c

namespace macro {

namespace {

// Signed distance field glyphs (Valve, Green 2007, "Improved Alpha-Tested Magnification for Vector Textures and
// Special Effects"): each texel stores the distance to the outline, 0.5 = on it, so one small atlas draws sharp text
// at any size; the shader turns distance into coverage one screen pixel wide.
constexpr float kBake = 48.0f;   // pixels from ascent to descent
constexpr int kPadding = 6;      // distance range around each glyph, in baked pixels
constexpr unsigned char kOnEdge = 128;
constexpr float kDistScale = static_cast<float>(kOnEdge) / static_cast<float>(kPadding); // alpha per pixel of distance
constexpr int kStartSize = 1024, kMaxSize = 2048; // the atlas doubles once when non-Latin text needs room (~1100 CJK glyphs)
constexpr std::size_t kMaxFontBytes = 64u * 1024u * 1024u;

/// One face of a font file (a .ttc holds several).
struct Face {
    std::shared_ptr<const std::vector<unsigned char>> bytes;
    stbtt_fontinfo info{};
    float scale = 0; ///< font units -> baked pixels
};

bool InitFace(Face& f, std::shared_ptr<const std::vector<unsigned char>> bytes, int index) {
    const int offset = stbtt_GetFontOffsetForIndex(bytes->data(), index);
    if (offset < 0 || !stbtt_InitFont(&f.info, bytes->data(), offset)) { return false; }
    f.bytes = std::move(bytes);
    f.scale = stbtt_ScaleForPixelHeight(&f.info, kBake);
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
                          "segoeui.ttf", "seguisym.ttf", "tahoma.ttf", "arial.ttf", "ebrima.ttf"}) {
        files.push_back(dir + f);
    }
#elif defined(__APPLE__)
    // TrueType-outline fonts first: Hiragino and Apple SD Gothic are CID-keyed CFF collections, which stb_truetype
    // draws as gibberish (seen with Japanese on macOS 15), so they come last and only for what nothing else has.
    for (const char* f : {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", "/Library/Fonts/Arial Unicode.ttf",
                          "/System/Library/Fonts/STHeiti Light.ttc", "/System/Library/Fonts/STHeiti Medium.ttc",
                          "/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Apple Symbols.ttf",
                          "/System/Library/Fonts/Supplemental/DevanagariMT.ttc", "/System/Library/Fonts/SFArabic.ttf",
                          "/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/AppleSDGothicNeo.ttc"}) {
        files.push_back(f);
    }
#elif !defined(__wasi__) && !defined(__EMSCRIPTEN__)
    for (const char* f : {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                          "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJKjp-Regular.otf",
                          "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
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
            if (stbtt_FindGlyphIndex(&m_faces[i]->info, int(codepoint)) != 0) { return m_faces[i].get(); }
        }
    }

private:
    void Open(const std::string& path) {
        auto bytes = ReadFile(path);
        if (!bytes) { return; }
        int opened = 0;
        for (int index = 0; index < 4; ++index) { // a collection's first faces (regular weights come first)
            auto face = std::make_unique<Face>();
            if (!InitFace(*face, bytes, index)) { break; }
            if (face->info.fdselect.size > 0) { continue; } // CID-keyed CFF: stb_truetype maps its glyphs wrongly (gibberish)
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

/// One font's atlas: the CPU copy of the distance field, the shelf packer's pen, and the GPU texture to update.
class GlyphAtlas final : public FontGlyphSource {
public:
    explicit GlyphAtlas(std::shared_ptr<const std::vector<unsigned char>> bytes) : m_alpha(std::size_t(kStartSize) * kStartSize, 0) {
        m_ok = InitFace(m_face, std::move(bytes), 0);
    }
    bool Ok() const { return m_ok; }
    void Attach(IRenderDevice* device, TextureId texture) { m_device = device, m_texture = texture; }

    /// Packs one glyph of `face` into the atlas and describes it in `g`; false only when the atlas is full.
    bool Add(const Face& face, std::uint32_t codepoint, Font& font, Font::Glyph& g) {
        const int index = stbtt_FindGlyphIndex(&face.info, int(codepoint));
        int advance = 0, bearing = 0;
        stbtt_GetGlyphHMetrics(&face.info, index, &advance, &bearing);
        g = {};
        g.advance = float(advance) * face.scale;
        g.present = true;
        int w = 0, h = 0, xoff = 0, yoff = 0;
        unsigned char* bitmap = stbtt_GetGlyphSDF(&face.info, face.scale, index, kPadding, kOnEdge, kDistScale, &w, &h, &xoff, &yoff);
        if (!bitmap) { return true; } // empty glyph (space): advance only
        if (m_penX + w + 1 > m_size) { m_penX = 1, m_penY += m_rowHeight + 1, m_rowHeight = 0; }
        if (m_penY + h + 1 > m_size && !Grow(font)) { stbtt_FreeSDF(bitmap, nullptr); g.present = false; return false; }
        for (int y = 0; y < h; ++y) {
            std::memcpy(&m_alpha[std::size_t(m_penY + y) * std::size_t(m_size) + std::size_t(m_penX)], bitmap + y * w, std::size_t(w));
        }
        stbtt_FreeSDF(bitmap, nullptr);
        const float size = float(m_size);
        g.u0 = float(m_penX) / size, g.v0 = float(m_penY) / size, g.u1 = float(m_penX + w) / size, g.v1 = float(m_penY + h) / size;
        g.x0 = float(xoff), g.y0 = float(yoff), g.x1 = float(xoff + w), g.y1 = float(yoff + h);
        m_penX += w + 1;
        m_rowHeight = std::max(m_rowHeight, h);
        m_dirty = true;
        return true;
    }

    /// Latin-1 at load.
    bool BakeLatin(Font& font) {
        for (std::uint32_t cp = Font::kFirst; cp <= Font::kLast; ++cp) {
            if (stbtt_FindGlyphIndex(&m_face.info, int(cp)) == 0 && cp != ' ') { continue; } // a fallback may have it (Bake)
            if (!Add(m_face, cp, font, font.glyphs[cp - Font::kFirst])) { return false; }
        }
        return true;
    }

    void Bake(std::uint32_t codepoint, Font& font) override {
        Font::Glyph g;
        const Face* face = stbtt_FindGlyphIndex(&m_face.info, int(codepoint)) != 0 ? &m_face : Fallbacks::Get().Find(codepoint);
        if (!face || !Add(*face, codepoint, font, g)) { g = {}; } // nobody has it (or the atlas is full): '?' from now on
        font.more[codepoint] = g;
        if (!face && !m_warned) {
            m_warned = true;
            LogPrintf(LogLevel::Warning, "[font] no font has U+%04X (more may follow): set MACRO_FONT_FALLBACKS to a font file that does\n", codepoint);
        }
    }

    void Flush() override {
        if (!m_dirty || !m_device) { return; }
        m_dirty = false;
        std::vector<std::uint32_t> rgba;
        Rgba(rgba);
        TextureDesc desc{m_size, m_size};
        desc.filter = TextureFilter::Linear;
        m_device->UpdateTexture(m_texture, desc, rgba.data());
    }

    /// White texels with the distance in alpha (Shape::SdfGlyph turns it into coverage).
    void Rgba(std::vector<std::uint32_t>& rgba) const {
        rgba.resize(m_alpha.size());
        for (std::size_t i = 0; i < m_alpha.size(); ++i) { rgba[i] = 0x00FFFFFFu | (std::uint32_t(m_alpha[i]) << 24); }
    }
    int Size() const { return m_size; }

private:
    /// Doubles the atlas (the old content stays at the top left; every glyph's UVs halve). False at the maximum size.
    bool Grow(Font& font) {
        if (m_size >= kMaxSize) {
            if (!m_fullWarned) { m_fullWarned = true, LogPrintf(LogLevel::Warning, "[font] glyph atlas full (%dx%d): new characters draw as '?'\n", m_size, m_size); }
            return false;
        }
        const int size = m_size * 2;
        std::vector<unsigned char> alpha(std::size_t(size) * std::size_t(size), 0);
        for (int y = 0; y < m_size; ++y) { std::memcpy(&alpha[std::size_t(y) * std::size_t(size)], &m_alpha[std::size_t(y) * std::size_t(m_size)], std::size_t(m_size)); }
        m_alpha.swap(alpha);
        auto halve = [](Font::Glyph& g) { g.u0 *= 0.5f, g.v0 *= 0.5f, g.u1 *= 0.5f, g.v1 *= 0.5f; };
        for (Font::Glyph& g : font.glyphs) { halve(g); }
        for (auto& [cp, g] : font.more) { halve(g); }
        // The pen continues below what is packed (the new right half of the old rows stays empty: simpler, and
        // there is room for ~1000 more glyphs anyway).
        m_penX = 1, m_penY += m_rowHeight + 1, m_rowHeight = 0;
        m_size = size;
        font.atlasWidth = font.atlasHeight = size;
        m_dirty = true;
        return true;
    }

    Face m_face;
    std::vector<unsigned char> m_alpha;
    int m_size = kStartSize, m_penX = 1, m_penY = 1, m_rowHeight = 0;
    IRenderDevice* m_device = nullptr;
    TextureId m_texture{};
    bool m_ok = false, m_dirty = false, m_warned = false, m_fullWarned = false;
};

} // namespace

std::shared_ptr<FontGlyphSource> BakeFont(const ByteBuffer& bytes, Font& font, std::vector<std::uint32_t>& rgba) {
    // stb_truetype trusts the file's tables (a hostile file could make it read out of bounds): fonts are meant to come
    // from the game's own assets (or the system's). The size is capped and the font must have a valid table offset.
    if (bytes.size() < 12 || bytes.size() > kMaxFontBytes) { return nullptr; }
    auto copy = std::make_shared<const std::vector<unsigned char>>(reinterpret_cast<const unsigned char*>(bytes.data()),
                                                                   reinterpret_cast<const unsigned char*>(bytes.data()) + bytes.size());
    auto atlas = std::make_shared<GlyphAtlas>(std::move(copy));
    if (!atlas->Ok()) { return nullptr; }
    font = Font{};
    {
        stbtt_fontinfo meta;
        const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
        const int offset = stbtt_GetFontOffsetForIndex(data, 0);
        if (offset < 0 || !stbtt_InitFont(&meta, data, offset)) { return nullptr; }
        const float scale = stbtt_ScaleForPixelHeight(&meta, kBake);
        int ascent = 0, descent = 0, gap = 0;
        stbtt_GetFontVMetrics(&meta, &ascent, &descent, &gap);
        font.bakedHeight = kBake;
        // pair kerning for Latin-1 (kern table and GPOS pair positioning: stb_truetype reads both)
        int glyphIndex[256] = {};
        for (int c = 32; c < 256; ++c) { glyphIndex[c] = stbtt_FindGlyphIndex(&meta, c); }
        for (int a = 32; a < 256; ++a) {
            if (!glyphIndex[a]) { continue; }
            for (int b = 32; b < 256; ++b) {
                if (!glyphIndex[b]) { continue; }
                const int k = stbtt_GetGlyphKernAdvance(&meta, glyphIndex[a], glyphIndex[b]);
                if (k != 0) { font.kerning[std::uint16_t(a << 8 | b)] = float(k) * scale; }
            }
        }
        font.ascent = float(ascent) * scale;
        font.descent = -float(descent) * scale;
        font.lineGap = float(gap) * scale;
    }
    font.atlasWidth = font.atlasHeight = kStartSize;
    font.sdf = true;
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
    font.source.reset(); // Latin-1 only (tools, tests): nothing baked later
    return true;
}

} // namespace macro
