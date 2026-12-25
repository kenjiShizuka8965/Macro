#include "macro/core/media/SpriteSheet.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "macro/core/Json.hpp"

namespace macro::sprites {
namespace {

std::uint8_t Alpha(const ImageRgba8& im, int x, int y) { return im.rgba[(std::size_t(y) * std::size_t(im.width) + std::size_t(x)) * 4 + 3]; }
bool Intersects(const PixelRect& a, const PixelRect& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}
bool Contains(const PixelRect& outer, const PixelRect& inner) {
    return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.width <= outer.x + outer.width && inner.y + inner.height <= outer.y + outer.height;
}
PixelRect Union(const PixelRect& a, const PixelRect& b) {
    const int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    return {x0, y0, std::max(a.x + a.width, b.x + b.width) - x0, std::max(a.y + a.height, b.y + b.height) - y0};
}
/// Reading order: rows of boxes that overlap vertically, top to bottom; each row left to right.
void SortReadingOrder(std::vector<PixelRect>& boxes) {
    std::sort(boxes.begin(), boxes.end(), [](const PixelRect& a, const PixelRect& b) { return a.y < b.y || (a.y == b.y && a.x < b.x); });
    std::size_t i = 0;
    while (i < boxes.size()) {
        std::size_t j = i + 1;
        int rowBottom = boxes[i].y + boxes[i].height;
        while (j < boxes.size() && boxes[j].y + boxes[j].height / 2 < rowBottom) { // (its middle is level with the row)
            rowBottom = std::max(rowBottom, boxes[j].y + boxes[j].height);
            ++j;
        }
        std::sort(boxes.begin() + std::ptrdiff_t(i), boxes.begin() + std::ptrdiff_t(j), [](const PixelRect& a, const PixelRect& b) { return a.x < b.x; });
        i = j;
    }
}
int NextPow2(int v) { int p = 1; while (p < v) { p <<= 1; } return p; }

} // namespace

std::vector<PixelRect> CutGrid(const ImageRgba8& sheet, const GridOptions& o) {
    std::vector<PixelRect> cells;
    if (o.cellWidth <= 0 || o.cellHeight <= 0) { return cells; }
    for (int y = o.marginY; y + o.cellHeight <= sheet.height; y += o.cellHeight + o.spacingY) {
        for (int x = o.marginX; x + o.cellWidth <= sheet.width; x += o.cellWidth + o.spacingX) {
            const PixelRect cell{x, y, o.cellWidth, o.cellHeight};
            if (o.skipEmpty) {
                bool any = false;
                for (int yy = y; yy < y + o.cellHeight && !any; ++yy) { for (int xx = x; xx < x + o.cellWidth; ++xx) { if (Alpha(sheet, xx, yy)) { any = true; break; } } }
                if (!any) { continue; }
            }
            cells.push_back(cell);
        }
    }
    return cells;
}

std::vector<PixelRect> CutIslands(const ImageRgba8& sheet, const IslandOptions& o) {
    std::vector<PixelRect> boxes;
    const int w = sheet.width, h = sheet.height;
    if (w <= 0 || h <= 0) { return boxes; }
    std::vector<std::uint8_t> seen(std::size_t(w) * std::size_t(h), 0);
    std::vector<int> stack;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t at = std::size_t(y) * std::size_t(w) + std::size_t(x);
            if (seen[at] || Alpha(sheet, x, y) <= o.alphaThreshold) { continue; }
            // flood fill (8-connected) with an explicit stack
            int x0 = x, y0 = y, x1 = x, y1 = y;
            seen[at] = 1;
            stack.push_back(int(at));
            while (!stack.empty()) {
                const int p = stack.back();
                stack.pop_back();
                const int px = p % w, py = p / w;
                x0 = std::min(x0, px), x1 = std::max(x1, px), y0 = std::min(y0, py), y1 = std::max(y1, py);
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = px + dx, ny = py + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) { continue; }
                        const std::size_t n = std::size_t(ny) * std::size_t(w) + std::size_t(nx);
                        if (!seen[n] && Alpha(sheet, nx, ny) > o.alphaThreshold) { seen[n] = 1, stack.push_back(int(n)); }
                    }
                }
            }
            boxes.push_back({x0, y0, x1 - x0 + 1, y1 - y0 + 1});
        }
    }
    // merge boxes that come within mergeDistance of each other (repeat: a merge can bring another box in range)
    const int d = std::max(o.mergeDistance, 0);
    for (bool merged = true; merged;) {
        merged = false;
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            const PixelRect& a = boxes[i];
            for (std::size_t j = i + 1; j < boxes.size(); ++j) {
                const PixelRect& b = boxes[j]; // (gap = empty pixels between them; merge when gap <= d on both axes)
                if (b.x <= a.x + a.width + d && a.x <= b.x + b.width + d && b.y <= a.y + a.height + d && a.y <= b.y + b.height + d) {
                    boxes[i] = Union(boxes[i], boxes[j]);
                    boxes.erase(boxes.begin() + std::ptrdiff_t(j));
                    merged = true;
                    break;
                }
            }
            if (merged) { break; }
        }
    }
    boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [&](const PixelRect& b) { return b.width * b.height < o.minArea; }), boxes.end());
    SortReadingOrder(boxes);
    return boxes;
}

GridGuess GuessGrid(const ImageRgba8& sheet) {
    // runs of non-empty columns / rows; a grid of n runs has cells of size / n when every run sits inside one cell
    auto guess = [&](int length, auto empty) {
        std::vector<std::pair<int, int>> runs;
        for (int i = 0; i < length;) {
            if (empty(i)) { ++i; continue; }
            const int start = i;
            while (i < length && !empty(i)) { ++i; }
            runs.push_back({start, i});
        }
        if (runs.size() < 2 || length % int(runs.size()) != 0) { return std::pair{0, 0}; }
        const int cell = length / int(runs.size());
        for (std::size_t k = 0; k < runs.size(); ++k) {
            if (runs[k].first < int(k) * cell || runs[k].second > int(k + 1) * cell) { return std::pair{0, 0}; }
        }
        return std::pair{cell, int(runs.size())};
    };
    auto columnEmpty = [&](int x) { for (int y = 0; y < sheet.height; ++y) { if (Alpha(sheet, x, y)) { return false; } } return true; };
    auto rowEmpty = [&](int y) { for (int x = 0; x < sheet.width; ++x) { if (Alpha(sheet, x, y)) { return false; } } return true; };
    auto [cw, cols] = guess(sheet.width, columnEmpty);
    auto [ch, rows] = guess(sheet.height, rowEmpty);
    if (sheet.height > 0 && cw && !ch) { ch = sheet.height, rows = 1; } // (a single strip)
    if (sheet.width > 0 && ch && !cw) { cw = sheet.width, cols = 1; }
    return {cw, ch, cols, rows};
}

// --- packing --------------------------------------------------------------------------------------------------------
void RectPacker::Reset(int width, int height) {
    m_width = width, m_height = height, m_used = 0;
    m_free.assign(1, PixelRect{0, 0, width, height});
}

std::optional<PixelRect> RectPacker::Insert(int width, int height) {
    if (width <= 0 || height <= 0) { return PixelRect{0, 0, 0, 0}; }
    int bestShort = 1 << 30, bestLong = 1 << 30;
    PixelRect best{};
    bool found = false;
    for (const PixelRect& f : m_free) {
        if (f.width < width || f.height < height) { continue; }
        const int lw = f.width - width, lh = f.height - height;
        const int s = std::min(lw, lh), l = std::max(lw, lh);
        if (s < bestShort || (s == bestShort && l < bestLong)) { bestShort = s, bestLong = l, best = {f.x, f.y, width, height}, found = true; }
    }
    if (!found) { return std::nullopt; }
    Split(best);
    Prune();
    m_used += (long long)width * height;
    return best;
}

void RectPacker::Split(const PixelRect& u) {
    std::vector<PixelRect> next;
    next.reserve(m_free.size() + 4);
    for (const PixelRect& f : m_free) {
        if (!Intersects(f, u)) { next.push_back(f); continue; }
        if (u.x > f.x) { next.push_back({f.x, f.y, u.x - f.x, f.height}); }
        if (u.x + u.width < f.x + f.width) { next.push_back({u.x + u.width, f.y, f.x + f.width - (u.x + u.width), f.height}); }
        if (u.y > f.y) { next.push_back({f.x, f.y, f.width, u.y - f.y}); }
        if (u.y + u.height < f.y + f.height) { next.push_back({f.x, u.y + u.height, f.width, f.y + f.height - (u.y + u.height)}); }
    }
    m_free.swap(next);
}

void RectPacker::Prune() {
    for (std::size_t i = 0; i < m_free.size(); ++i) {
        for (std::size_t j = i + 1; j < m_free.size();) {
            if (Contains(m_free[j], m_free[i])) { m_free.erase(m_free.begin() + std::ptrdiff_t(i)); --i; break; }
            if (Contains(m_free[i], m_free[j])) { m_free.erase(m_free.begin() + std::ptrdiff_t(j)); continue; }
            ++j;
        }
    }
}

float RectPacker::Occupancy() const { return m_width > 0 && m_height > 0 ? float(double(m_used) / (double(m_width) * double(m_height))) : 0.0f; }

Atlas BuildAtlas(const std::vector<ImageRgba8>& images, const AtlasOptions& o) {
    Atlas atlas;
    atlas.frames.resize(images.size());
    struct Item { std::size_t index; PixelRect trim; int slotW, slotH; };
    std::vector<Item> items;
    long long area = 0;
    const int e = std::max(o.extrude, 0), pad = std::max(o.padding, 0);
    for (std::size_t i = 0; i < images.size(); ++i) {
        const ImageRgba8& im = images[i];
        PixelRect trim{0, 0, im.width, im.height};
        if (o.trim) { trim = image::OpaqueBounds(im); }
        AtlasFrame& f = atlas.frames[i];
        f.sourceWidth = im.width, f.sourceHeight = im.height, f.offsetX = trim.x, f.offsetY = trim.y;
        if (trim.width <= 0 || trim.height <= 0) { continue; } // (fully transparent: an empty frame)
        items.push_back({i, trim, trim.width + 2 * e + pad, trim.height + 2 * e + pad});
        area += (long long)items.back().slotW * items.back().slotH;
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return std::max(a.slotW, a.slotH) > std::max(b.slotW, b.slotH); });
    int maxSlotW = 1, maxSlotH = 1;
    for (const Item& it : items) { maxSlotW = std::max(maxSlotW, it.slotW), maxSlotH = std::max(maxSlotH, it.slotH); }
    // sizes to try: from the area estimate upwards (power-of-two steps, or 1/8 steps), wider before taller
    int w = std::max(maxSlotW, int(std::ceil(std::sqrt(double(area))))), h = std::max(maxSlotH, w / 2);
    if (o.powerOfTwo) { w = NextPow2(w), h = NextPow2(h); }
    std::vector<PixelRect> placed(items.size());
    bool ok = false;
    for (int attempt = 0; attempt < 64 && w <= o.maxSize && h <= o.maxSize; ++attempt) {
        RectPacker packer(w, h);
        ok = true;
        for (std::size_t k = 0; k < items.size() && ok; ++k) {
            const auto r = packer.Insert(items[k].slotW, items[k].slotH);
            if (r) { placed[k] = *r; } else { ok = false; }
        }
        if (ok) { break; }
        const bool growW = w <= h;
        if (o.powerOfTwo) { (growW ? w : h) *= 2; } else { int& s = growW ? w : h; s += std::max(1, s / 8); }
    }
    if (!ok) { // pack what fits into the largest atlas allowed
        w = h = o.maxSize;
        RectPacker packer(w, h);
        for (std::size_t k = 0; k < items.size(); ++k) {
            const auto r = packer.Insert(items[k].slotW, items[k].slotH);
            placed[k] = r ? *r : PixelRect{-1, -1, 0, 0};
        }
        atlas.complete = false;
    }
    if (!o.powerOfTwo && ok) { // crop to what was used
        int uw = 1, uh = 1;
        for (const PixelRect& p : placed) { uw = std::max(uw, p.x + p.width), uh = std::max(uh, p.y + p.height); }
        w = std::min(w, uw), h = std::min(h, uh);
    }
    atlas.image.width = w, atlas.image.height = h;
    atlas.image.rgba.assign(std::size_t(w) * std::size_t(h) * 4, 0);
    for (std::size_t k = 0; k < items.size(); ++k) {
        if (placed[k].x < 0) { continue; }
        const Item& it = items[k];
        const ImageRgba8& src = images[it.index];
        const int dx = placed[k].x + e, dy = placed[k].y + e;
        // pixels plus `e` rings of their own edge (clamped reads)
        for (int y = -e; y < it.trim.height + e; ++y) {
            const int sy = it.trim.y + std::clamp(y, 0, it.trim.height - 1);
            for (int x = -e; x < it.trim.width + e; ++x) {
                const int sx = it.trim.x + std::clamp(x, 0, it.trim.width - 1);
                std::memcpy(&atlas.image.rgba[(std::size_t(dy + y) * std::size_t(w) + std::size_t(dx + x)) * 4], &src.rgba[(std::size_t(sy) * std::size_t(src.width) + std::size_t(sx)) * 4], 4);
            }
        }
        AtlasFrame& f = atlas.frames[it.index];
        f.rect = {dx, dy, it.trim.width, it.trim.height};
        f.uv = Rect{{float(dx) / float(w), float(dy) / float(h)}, {float(dx + it.trim.width) / float(w), float(dy + it.trim.height) / float(h)}};
    }
    return atlas;
}

// --- clips ----------------------------------------------------------------------------------------------------------
float Clip::Length() const {
    float t = 0.0f;
    for (const ClipFrame& f : frames) { t += f.duration; }
    return t;
}

std::size_t Clip::FrameAt(double time, bool loop) const {
    const std::size_t n = frames.size();
    if (n <= 1) { return 0; }
    // the order frames are shown in one cycle
    auto at = [&](std::size_t k) -> std::size_t {
        switch (direction) {
        case PlayDirection::Reverse: return n - 1 - k;
        case PlayDirection::PingPong: return k < n ? k : 2 * n - 2 - k;
        case PlayDirection::Forward: break;
        }
        return k;
    };
    const std::size_t steps = direction == PlayDirection::PingPong ? 2 * n - 2 : n;
    double cycle = 0.0;
    for (std::size_t k = 0; k < steps; ++k) { cycle += std::max(frames[at(k)].duration, 0.0f); }
    if (!(cycle > 0.0)) { return at(0); }
    if (!(time >= 0.0)) { time = 0.0; }
    if (loop) { time = std::fmod(time, cycle); }
    else if (time >= cycle) { return at(steps - 1); }
    for (std::size_t k = 0; k < steps; ++k) {
        time -= std::max(frames[at(k)].duration, 0.0f);
        if (time < 0.0) { return at(k); }
    }
    return at(steps - 1);
}

const Clip* SheetData::Find(std::string_view name) const {
    for (const Clip& c : clips) { if (c.name == name) { return &c; } }
    return nullptr;
}

std::optional<SheetData> ParseSheetJson(std::string_view text, std::string* error) {
    auto fail = [&](std::string m) -> std::optional<SheetData> { if (error) { *error = std::move(m); } return std::nullopt; };
    std::string err;
    const Json doc = Json::Parse(text, &err);
    if (!doc.IsObject()) { return fail(err.empty() ? "not a JSON object" : err); }
    const Json& meta = doc["meta"];
    SheetData sheet;
    sheet.width = meta["size"]["w"].Int(0), sheet.height = meta["size"]["h"].Int(0);
    sheet.imageName = std::string(meta["image"].String(""));
    if (sheet.width <= 0 || sheet.height <= 0) { return fail("meta.size missing"); }
    auto addFrame = [&](const std::string& name, const Json& f) -> bool {
        if (f["rotated"].Bool(false)) { return false; }
        const Json& r = f["frame"];
        const float x = r["x"].Float(), y = r["y"].Float(), w = r["w"].Float(), h = r["h"].Float();
        const float sw = f["sourceSize"]["w"].Float(w), sh = f["sourceSize"]["h"].Float(h);
        const Json& ss = f["spriteSourceSize"];
        ClipFrame cf;
        cf.uv = Rect{{x / float(sheet.width), y / float(sheet.height)}, {(x + w) / float(sheet.width), (y + h) / float(sheet.height)}};
        cf.duration = std::max(f["duration"].Float(100.0f), 0.0f) / 1000.0f;
        cf.size = {sw > 0 ? w / sw : 1.0f, sh > 0 ? h / sh : 1.0f};
        cf.offset = {sw > 0 ? ss["x"].Float() / sw : 0.0f, sh > 0 ? ss["y"].Float() / sh : 0.0f};
        sheet.frames.push_back(cf);
        sheet.frameNames.push_back(name);
        return true;
    };
    const Json& frames = doc["frames"];
    if (frames.IsObject()) {
        for (const auto& [name, f] : frames.Members()) { if (!addFrame(name, f)) { return fail("rotated frames are not supported (turn rotation off in the exporter)"); } }
    } else if (frames.IsArray()) {
        for (const Json& f : frames.Items()) { if (!addFrame(std::string(f["filename"].String("")), f)) { return fail("rotated frames are not supported (turn rotation off in the exporter)"); } }
    } else {
        return fail("no frames");
    }
    for (const Json& tag : meta["frameTags"].Items()) {
        Clip c;
        c.name = std::string(tag["name"].String(""));
        const std::string_view dir = tag["direction"].String("forward");
        c.direction = dir == "reverse" ? PlayDirection::Reverse : (dir == "pingpong" || dir == "pingpong_reverse") ? PlayDirection::PingPong : PlayDirection::Forward;
        const std::size_t from = tag["from"].Unsigned(0), to = tag["to"].Unsigned(0);
        for (std::size_t i = from; i <= to && i < sheet.frames.size(); ++i) { c.frames.push_back(sheet.frames[i]); }
        if (!c.frames.empty()) { sheet.clips.push_back(std::move(c)); }
    }
    if (sheet.clips.empty() && !sheet.frames.empty()) { sheet.clips.push_back({"default", sheet.frames, PlayDirection::Forward}); }
    return sheet;
}

Clip MakeClip(std::string name, const std::vector<PixelRect>& cells, int sheetWidth, int sheetHeight, float frameSeconds) {
    Clip c;
    c.name = std::move(name);
    int maxW = 1, maxH = 1;
    for (const PixelRect& r : cells) { maxW = std::max(maxW, r.width), maxH = std::max(maxH, r.height); }
    for (const PixelRect& r : cells) {
        ClipFrame f;
        f.uv = Rect{{float(r.x) / float(sheetWidth), float(r.y) / float(sheetHeight)}, {float(r.x + r.width) / float(sheetWidth), float(r.y + r.height) / float(sheetHeight)}};
        f.duration = frameSeconds;
        f.size = {float(r.width) / float(maxW), float(r.height) / float(maxH)};
        f.offset = {(1.0f - f.size.x) * 0.5f, 1.0f - f.size.y}; // islands of different sizes: centred, standing on the bottom
        c.frames.push_back(f);
    }
    return c;
}

} // namespace macro::sprites
