// Animated GIF and APNG -> composited frames (IMediaCodecs::DecodeAnimation for the built-in codecs).
// GIF: stb_image decodes and composites (disposal, transparency). APNG: each frame's data is rewrapped as a small PNG
// of its own (IHDR with the frame's size + the palette / transparency chunks + its IDAT / fdAT data) and decoded by
// stb_image; the frames are then composited here by the APNG rules (dispose: none / background / previous; blend:
// source / over).
#include "Animation.hpp"
#include <algorithm>
#include <cstring>
#include "stb_image.h"

namespace macro::media {
namespace {
std::uint32_t Be32(const std::uint8_t* p) { return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3]; }
std::uint16_t Be16(const std::uint8_t* p) { return std::uint16_t(p[0] << 8 | p[1]); }
void PutBe32(std::vector<std::uint8_t>& o, std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) { o.push_back(std::uint8_t(v >> s)); } }

std::uint32_t Crc(const std::uint8_t* d, std::size_t n, std::uint32_t c = 0xFFFFFFFFu) {
    for (std::size_t i = 0; i < n; ++i) { c ^= d[i]; for (int k = 0; k < 8; ++k) { c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); } }
    return c;
}
void Chunk(std::vector<std::uint8_t>& o, const char type[4], const std::uint8_t* data, std::size_t n) {
    PutBe32(o, std::uint32_t(n));
    const std::size_t at = o.size();
    o.insert(o.end(), type, type + 4);
    o.insert(o.end(), data, data + n);
    PutBe32(o, ~Crc(o.data() + at, n + 4));
}

std::optional<ImageAnimation> Fail(std::string* error, const char* why) { if (error) { *error = why; } return std::nullopt; }
} // namespace

bool IsApng(std::span<const std::byte> file) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(file.data());
    if (file.size() < 8 || std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0) { return false; }
    for (std::size_t at = 8; at + 8 <= file.size();) {
        const std::uint32_t n = Be32(p + at);
        if (std::memcmp(p + at + 4, "acTL", 4) == 0) { return true; }
        if (std::memcmp(p + at + 4, "IDAT", 4) == 0 || at + 12 + std::uint64_t(n) > file.size()) { return false; } // (acTL comes before the image data)
        at += 12 + n;
    }
    return false;
}

std::optional<ImageAnimation> DecodeApng(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(file.data());
    if (!IsApng(file)) { return Fail(error, "not an animated PNG"); }
    struct Control { std::uint32_t w = 0, h = 0, x = 0, y = 0; int delayMs = 100; std::uint8_t dispose = 0, blend = 0; };
    std::vector<std::uint8_t> ihdr, extras; // IHDR data; PLTE / tRNS / gAMA... chunks to copy into every frame's PNG
    struct Pending { Control c; std::vector<std::uint8_t> data; bool valid = false; };
    std::vector<Pending> frames;
    Pending current;
    ImageAnimation out;
    bool sawIdat = false;
    for (std::size_t at = 8; at + 12 <= file.size();) {
        const std::uint32_t n = Be32(p + at);
        if (at + 12 + std::uint64_t(n) > file.size()) { return Fail(error, "truncated chunk"); }
        const std::uint8_t* d = p + at + 8;
        const std::string_view type(reinterpret_cast<const char*>(p + at + 4), 4);
        if (type == "IHDR" && n == 13) {
            ihdr.assign(d, d + 13);
            out.width = int(Be32(d)), out.height = int(Be32(d + 4));
        } else if (type == "acTL" && n == 8) {
            out.loops = int(Be32(d + 4));
        } else if (type == "fcTL" && n == 26) {
            if (current.valid) { frames.push_back(std::move(current)), current = {}; }
            Control c;
            c.w = Be32(d + 4), c.h = Be32(d + 8), c.x = Be32(d + 12), c.y = Be32(d + 16);
            const int num = Be16(d + 20), den = Be16(d + 22) ? Be16(d + 22) : 100;
            c.delayMs = std::max(10, num * 1000 / den), c.dispose = d[24], c.blend = d[25];
            if (c.w == 0 || c.h == 0 || std::uint64_t(c.x) + c.w > std::uint64_t(out.width) || std::uint64_t(c.y) + c.h > std::uint64_t(out.height)) { return Fail(error, "frame outside the canvas"); }
            current.c = c, current.valid = true, current.data.clear();
        } else if (type == "IDAT") {
            sawIdat = true;
            if (current.valid) { current.data.insert(current.data.end(), d, d + n); } // (the default image is frame 0 only after an fcTL)
        } else if (type == "fdAT" && n >= 4) {
            if (current.valid) { current.data.insert(current.data.end(), d + 4, d + n); }
        } else if (type == "PLTE" || type == "tRNS" || type == "gAMA" || type == "sRGB" || type == "cHRM" || type == "iCCP") {
            if (!sawIdat) { extras.insert(extras.end(), p + at, p + at + 12 + n); }
        } else if (type == "IEND") {
            break;
        }
        at += 12 + n;
    }
    if (current.valid) { frames.push_back(std::move(current)); }
    if (ihdr.size() != 13 || out.width <= 0 || out.height <= 0 || out.width > 16384 || out.height > 16384) { return Fail(error, "bad image header"); }
    if (frames.empty()) { return Fail(error, "no frames"); }
    const std::size_t frameBytes = std::size_t(out.width) * std::size_t(out.height) * 4;
    if (frameBytes * frames.size() > maxBytes) { return Fail(error, "the frames would take too much memory"); }
    std::vector<std::uint8_t> canvas(frameBytes, 0), saved;
    for (Pending& f : frames) {
        // the frame as a PNG of its own
        std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
        std::vector<std::uint8_t> h = ihdr;
        h[0] = std::uint8_t(f.c.w >> 24), h[1] = std::uint8_t(f.c.w >> 16), h[2] = std::uint8_t(f.c.w >> 8), h[3] = std::uint8_t(f.c.w);
        h[4] = std::uint8_t(f.c.h >> 24), h[5] = std::uint8_t(f.c.h >> 16), h[6] = std::uint8_t(f.c.h >> 8), h[7] = std::uint8_t(f.c.h);
        Chunk(png, "IHDR", h.data(), h.size());
        png.insert(png.end(), extras.begin(), extras.end());
        Chunk(png, "IDAT", f.data.data(), f.data.size());
        Chunk(png, "IEND", nullptr, 0);
        int w = 0, hh = 0, comp = 0;
        stbi_uc* px = stbi_load_from_memory(png.data(), int(png.size()), &w, &hh, &comp, 4);
        if (!px || std::uint32_t(w) != f.c.w || std::uint32_t(hh) != f.c.h) { if (px) { stbi_image_free(px); } return Fail(error, "a frame does not decode"); }
        if (f.c.dispose == 2) { saved = canvas; } // (previous: restored after this frame is shown)
        for (std::uint32_t y = 0; y < f.c.h; ++y) {
            std::uint8_t* dst = &canvas[((std::size_t(f.c.y) + y) * std::size_t(out.width) + f.c.x) * 4];
            const std::uint8_t* src = px + std::size_t(y) * f.c.w * 4;
            if (f.c.blend == 0) { std::memcpy(dst, src, std::size_t(f.c.w) * 4); continue; } // source: replace
            for (std::uint32_t x = 0; x < f.c.w; ++x, dst += 4, src += 4) { // over: alpha-composite (straight alpha)
                const int a = src[3];
                if (a == 255) { std::memcpy(dst, src, 4); continue; }
                if (a == 0) { continue; }
                const int da = dst[3], under = da * (255 - a); // (alpha of what shows through, x255)
                const int oa255 = a * 255 + under;              // result alpha x255
                for (int k = 0; k < 3; ++k) { dst[k] = std::uint8_t(std::min(255, (src[k] * a * 255 + dst[k] * under + oa255 / 2) / oa255)); }
                dst[3] = std::uint8_t((oa255 + 127) / 255);
            }
        }
        stbi_image_free(px);
        out.frames.push_back({canvas, f.c.delayMs});
        if (f.c.dispose == 1) { // background: the frame's area becomes transparent
            for (std::uint32_t y = 0; y < f.c.h; ++y) { std::memset(&canvas[((std::size_t(f.c.y) + y) * std::size_t(out.width) + f.c.x) * 4], 0, std::size_t(f.c.w) * 4); }
        } else if (f.c.dispose == 2) {
            canvas = std::move(saved);
        }
    }
    return out;
}

std::optional<ImageAnimation> DecodeGifAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) {
    if (file.size() < 6 || std::memcmp(file.data(), "GIF8", 4) != 0) { return Fail(error, "not a GIF"); }
    int* delays = nullptr;
    int w = 0, h = 0, frames = 0, comp = 0;
    stbi_uc* px = stbi_load_gif_from_memory(reinterpret_cast<const stbi_uc*>(file.data()), int(file.size()), &delays, &w, &h, &frames, &comp, 4);
    if (!px || w <= 0 || h <= 0 || frames <= 0) {
        if (px) { stbi_image_free(px); }
        if (delays) { stbi_image_free(delays); }
        return Fail(error, stbi_failure_reason() ? stbi_failure_reason() : "corrupt GIF");
    }
    const std::size_t frameBytes = std::size_t(w) * std::size_t(h) * 4;
    ImageAnimation out;
    if (frameBytes * std::size_t(frames) > maxBytes) { stbi_image_free(px), stbi_image_free(delays); return Fail(error, "the frames would take too much memory"); }
    out.width = w, out.height = h;
    for (int i = 0; i < frames; ++i) {
        const int d = delays ? delays[i] : 100;
        out.frames.push_back({std::vector<std::uint8_t>(px + frameBytes * std::size_t(i), px + frameBytes * std::size_t(i + 1)), d < 20 ? 100 : d}); // (browsers: < 20 ms means 100)
    }
    stbi_image_free(px);
    if (delays) { stbi_image_free(delays); }
    return out;
}

} // namespace macro::media
