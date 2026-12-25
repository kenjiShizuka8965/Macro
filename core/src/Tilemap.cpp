#include "macro/core/Tilemap.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/render/IRenderer2D.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Format.hpp"

namespace macro::tiles {
namespace {

int FloorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
int Mod(int a, int b) { const int m = a % b; return m < 0 ? m + b : m; }
constexpr float kSkin = 1e-4f; // keeps a box that rests on a surface from counting the tiles it touches

const std::array<std::uint8_t, 47>& BlobTable() {
    static const std::array<std::uint8_t, 47> table = [] {
        std::array<std::uint8_t, 47> t{};
        int n = 0;
        for (int m = 0; m < 256; ++m) { if (ReduceBlobMask(std::uint8_t(m)) == m) { t[std::size_t(n++)] = std::uint8_t(m); } }
        return t;
    }();
    return table;
}

} // namespace

// --- tile sets ------------------------------------------------------------------------------------------------------
TileSet TileSet::Grid(TextureId texture, int textureWidth, int textureHeight, int tileWidth, int tileHeight, int margin, int spacing) {
    TileSet s;
    s.texture = texture, s.textureWidth = textureWidth, s.textureHeight = textureHeight;
    s.tileWidth = tileWidth, s.tileHeight = tileHeight, s.margin = margin, s.spacing = spacing;
    s.columns = std::max(1, (textureWidth - 2 * margin + spacing) / std::max(1, tileWidth + spacing));
    return s;
}

Rect TileSet::Uv(TileId tile) const {
    if (!tile || textureWidth <= 0 || textureHeight <= 0) { return {}; }
    const int index = tile - 1, col = index % std::max(columns, 1), row = index / std::max(columns, 1);
    const float x = float(margin + col * (tileWidth + spacing)) + inset, y = float(margin + row * (tileHeight + spacing)) + inset;
    const float w = float(tileWidth) - 2.0f * inset, h = float(tileHeight) - 2.0f * inset;
    return Rect{{x / float(textureWidth), y / float(textureHeight)}, {(x + w) / float(textureWidth), (y + h) / float(textureHeight)}};
}

void TileSet::SetFlags(TileId tile, std::uint8_t value) {
    if (!tile) { return; }
    if (flags.size() < tile) { flags.resize(tile, 0); }
    flags[tile - 1u] = value;
}

bool TileSet::IsAnimated(TileId tile) const {
    for (const TileAnimation& a : animations) { if (a.tile == tile && !a.frames.empty()) { return true; } }
    return false;
}

TileId TileSet::Animated(TileId tile, double time) const {
    for (const TileAnimation& a : animations) {
        if (a.tile != tile || a.frames.empty()) { continue; }
        auto duration = [&](std::size_t i) { return double(std::max(a.durations.empty() ? 0.1f : a.durations[std::min(i, a.durations.size() - 1)], 1e-3f)); };
        double cycle = 0.0;
        for (std::size_t i = 0; i < a.frames.size(); ++i) { cycle += duration(i); }
        double t = std::fmod(std::max(time, 0.0), cycle);
        for (std::size_t i = 0; i < a.frames.size(); ++i) {
            t -= duration(i);
            if (t < 0.0) { return a.frames[i]; }
        }
        return a.frames.back();
    }
    return tile;
}

// --- autotiling -----------------------------------------------------------------------------------------------------
std::uint8_t ReduceBlobMask(std::uint8_t m) {
    const bool n = m & 1, e = m & 4, s = m & 16, w = m & 64;
    std::uint8_t r = std::uint8_t(m & (1 | 4 | 16 | 64));
    if (n && e && (m & 2)) { r |= 2; }
    if (s && e && (m & 8)) { r |= 8; }
    if (s && w && (m & 32)) { r |= 32; }
    if (n && w && (m & 128)) { r |= 128; }
    return r;
}

int BlobIndex(std::uint8_t mask) {
    const auto& t = BlobTable();
    const std::uint8_t r = ReduceBlobMask(mask);
    return int(std::lower_bound(t.begin(), t.end(), r) - t.begin());
}

std::span<const std::uint8_t> BlobMasks() { return BlobTable(); }

Terrain Terrain::Blob47(std::uint8_t id, TileId first) {
    Terrain t;
    t.id = id;
    for (int m = 0; m < 256; ++m) { t.tileForMask[std::size_t(m)] = TileId(first + BlobIndex(std::uint8_t(m))); }
    return t;
}

Terrain Terrain::Edge16(std::uint8_t id, TileId first) {
    Terrain t;
    t.id = id;
    for (int m = 0; m < 256; ++m) {
        const int e = ((m & 1) ? 1 : 0) | ((m & 4) ? 2 : 0) | ((m & 16) ? 4 : 0) | ((m & 64) ? 8 : 0);
        t.tileForMask[std::size_t(m)] = TileId(first + e);
    }
    return t;
}

// --- the map --------------------------------------------------------------------------------------------------------
Tilemap::Tilemap(int layers) : m_layers(std::max(layers, 1)) {}

Tilemap::Chunk* Tilemap::Find(int cx, int cy) {
    const auto it = m_chunks.find(Key(cx, cy));
    return it == m_chunks.end() ? nullptr : &it->second;
}
const Tilemap::Chunk* Tilemap::Find(int cx, int cy) const {
    const auto it = m_chunks.find(Key(cx, cy));
    return it == m_chunks.end() ? nullptr : &it->second;
}

Cell Tilemap::Get(int x, int y, int layer) const {
    if (layer < 0 || layer >= m_layers) { return {}; }
    const Chunk* c = Find(FloorDiv(x, kChunkSize), FloorDiv(y, kChunkSize));
    if (!c) { return {}; }
    return c->cells[std::size_t(layer) * kChunkSize * kChunkSize + std::size_t(Mod(y, kChunkSize)) * kChunkSize + std::size_t(Mod(x, kChunkSize))];
}

void Tilemap::Set(int x, int y, Cell cell, int layer) {
    if (layer < 0 || layer >= m_layers) { return; }
    const int cx = FloorDiv(x, kChunkSize), cy = FloorDiv(y, kChunkSize);
    Chunk* c = Find(cx, cy);
    const bool empty = cell.tile == 0 && cell.terrain == 0;
    if (!c) {
        if (empty) { return; }
        Chunk fresh;
        fresh.cells.assign(std::size_t(m_layers) * kChunkSize * kChunkSize, Cell{});
        fresh.mesh.resize(std::size_t(m_layers)), fresh.dirty.assign(std::size_t(m_layers), 1), fresh.animated.assign(std::size_t(m_layers), 0);
        fresh.builtFor.assign(std::size_t(m_layers), -1.0);
        c = &m_chunks.emplace(Key(cx, cy), std::move(fresh)).first->second;
    }
    Cell& slot = c->cells[std::size_t(layer) * kChunkSize * kChunkSize + std::size_t(Mod(y, kChunkSize)) * kChunkSize + std::size_t(Mod(x, kChunkSize))];
    if (slot == cell) { return; }
    const bool wasEmpty = slot.tile == 0 && slot.terrain == 0;
    slot = cell;
    c->dirty[std::size_t(layer)] = 1;
    c->used += (wasEmpty ? 1 : 0) - (empty ? 1 : 0);
    if (c->used == 0) { m_chunks.erase(Key(cx, cy)); }
}

void Tilemap::Fill(int x, int y, int width, int height, Cell cell, int layer) {
    for (int yy = y; yy < y + height; ++yy) { for (int xx = x; xx < x + width; ++xx) { Set(xx, yy, cell, layer); } }
}

void Tilemap::Clear(int layer) {
    if (layer < 0) { m_chunks.clear(); return; }
    std::vector<std::uint64_t> keys;
    for (auto& [key, c] : m_chunks) { (void)c; keys.push_back(key); }
    for (std::uint64_t key : keys) {
        const int cx = int(std::int32_t(key >> 32)), cy = int(std::int32_t(key & 0xffffffffu));
        for (int y = 0; y < kChunkSize; ++y) { for (int x = 0; x < kChunkSize; ++x) { Set(cx * kChunkSize + x, cy * kChunkSize + y, Cell{}, layer); } }
    }
}

TileRect Tilemap::Bounds() const {
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (const auto& [key, c] : m_chunks) {
        const int cx = int(std::int32_t(key >> 32)), cy = int(std::int32_t(key & 0xffffffffu));
        for (int l = 0; l < m_layers; ++l) {
            for (int i = 0; i < kChunkSize * kChunkSize; ++i) {
                const Cell& cell = c.cells[std::size_t(l) * kChunkSize * kChunkSize + std::size_t(i)];
                if (cell.tile == 0 && cell.terrain == 0) { continue; }
                const int x = cx * kChunkSize + i % kChunkSize, y = cy * kChunkSize + i / kChunkSize;
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
        }
    }
    if (x1 < x0) { return {}; }
    return {x0, y0, x1 - x0 + 1, y1 - y0 + 1};
}

void Tilemap::AddTerrain(const Terrain& terrain) {
    for (Terrain& t : m_terrains) { if (t.id == terrain.id) { t = terrain; return; } }
    m_terrains.push_back(terrain);
}

void Tilemap::Retile(int x, int y, int layer) {
    Cell cell = Get(x, y, layer);
    if (!cell.terrain) { return; }
    const Terrain* terrain = nullptr;
    for (const Terrain& t : m_terrains) { if (t.id == cell.terrain) { terrain = &t; break; } }
    if (!terrain) { return; }
    static constexpr int kDx[8] = {0, 1, 1, 1, 0, -1, -1, -1}, kDy[8] = {1, 1, 0, -1, -1, -1, 0, 1}; // N NE E SE S SW W NW
    std::uint8_t mask = 0;
    for (int i = 0; i < 8; ++i) { if (Get(x + kDx[i], y + kDy[i], layer).terrain == cell.terrain) { mask |= std::uint8_t(1 << i); } }
    cell.tile = terrain->tileForMask[mask];
    if (mask == 255 && !terrain->variants.empty()) { // a stable pick per position (repainting does not reshuffle)
        std::uint32_t h = std::uint32_t(x) * 73856093u ^ std::uint32_t(y) * 19349663u;
        h ^= h >> 13, h *= 0x5bd1e995u, h ^= h >> 15;
        const std::size_t pick = h % (terrain->variants.size() + 1);
        if (pick > 0) { cell.tile = terrain->variants[pick - 1]; }
    }
    Set(x, y, cell, layer);
}

void Tilemap::PaintTerrain(int x, int y, const Terrain& terrain, int layer) {
    AddTerrain(terrain);
    Cell cell = Get(x, y, layer);
    cell.terrain = terrain.id, cell.flags = 0;
    if (!cell.tile) { cell.tile = terrain.tileForMask[0]; }
    Set(x, y, cell, layer);
    for (int dy = -1; dy <= 1; ++dy) { for (int dx = -1; dx <= 1; ++dx) { Retile(x + dx, y + dy, layer); } }
}

void Tilemap::EraseTerrain(int x, int y, int layer) {
    Set(x, y, Cell{}, layer);
    for (int dy = -1; dy <= 1; ++dy) { for (int dx = -1; dx <= 1; ++dx) { if (dx || dy) { Retile(x + dx, y + dy, layer); } } }
}

void Tilemap::WorldToTile(Vec2 world, int& x, int& y) const {
    x = int(std::floor((world.x - origin.x) / tileSize)), y = int(std::floor((world.y - origin.y) / tileSize));
}

// --- collision ------------------------------------------------------------------------------------------------------
std::uint8_t Tilemap::FlagsAt(int x, int y) const {
    if (!tileSet) { return 0; }
    if (collisionLayer >= 0) { return tileSet->Flags(Get(x, y, collisionLayer).tile); }
    std::uint8_t f = 0;
    for (int l = 0; l < m_layers; ++l) { f |= tileSet->Flags(Get(x, y, l).tile); }
    return f;
}

std::vector<TileRect> Tilemap::SolidRects(const TileRect& region, std::uint8_t mask) const {
    std::vector<TileRect> out;
    if (region.width <= 0 || region.height <= 0) { return out; }
    std::vector<std::uint8_t> solid(std::size_t(region.width) * std::size_t(region.height));
    for (int y = 0; y < region.height; ++y) {
        for (int x = 0; x < region.width; ++x) { solid[std::size_t(y) * std::size_t(region.width) + std::size_t(x)] = (FlagsAt(region.x + x, region.y + y) & mask) ? 1 : 0; }
    }
    auto at = [&](int x, int y) -> std::uint8_t& { return solid[std::size_t(y) * std::size_t(region.width) + std::size_t(x)]; };
    for (int y = 0; y < region.height; ++y) {
        for (int x = 0; x < region.width; ++x) {
            if (at(x, y) != 1) { continue; }
            int w = 1;
            while (x + w < region.width && at(x + w, y) == 1) { ++w; }
            int h = 1;
            for (bool grow = true; grow && y + h < region.height; ) {
                for (int i = 0; i < w; ++i) { if (at(x + i, y + h) != 1) { grow = false; break; } }
                if (grow) { ++h; }
            }
            for (int yy = y; yy < y + h; ++yy) { for (int xx = x; xx < x + w; ++xx) { at(xx, yy) = 2; } }
            out.push_back({region.x + x, region.y + y, w, h});
        }
    }
    return out;
}

Tilemap::Hit Tilemap::Raycast(Vec2 from, Vec2 direction, float maxDistance, std::uint8_t mask) const {
    Hit hit;
    const float len = std::sqrt(direction.x * direction.x + direction.y * direction.y);
    if (!(len > 0.0f) || !(maxDistance > 0.0f)) { return hit; }
    const Vec2 d{direction.x / len, direction.y / len};
    const Vec2 p{(from.x - origin.x) / tileSize, (from.y - origin.y) / tileSize}; // in tiles
    int x = int(std::floor(p.x)), y = int(std::floor(p.y));
    const int stepX = d.x > 0 ? 1 : -1, stepY = d.y > 0 ? 1 : -1;
    const float inf = 1e30f;
    const float deltaX = d.x != 0.0f ? std::fabs(1.0f / d.x) : inf, deltaY = d.y != 0.0f ? std::fabs(1.0f / d.y) : inf;
    float tMaxX = d.x != 0.0f ? (d.x > 0 ? (float(x + 1) - p.x) : (p.x - float(x))) * deltaX : inf;
    float tMaxY = d.y != 0.0f ? (d.y > 0 ? (float(y + 1) - p.y) : (p.y - float(y))) * deltaY : inf;
    const float limit = maxDistance / tileSize;
    float t = 0.0f;
    Vec2 normal{0, 0};
    for (int steps = 0; steps < 1 << 20; ++steps) {
        if (FlagsAt(x, y) & mask) {
            hit.hit = true, hit.tileX = x, hit.tileY = y, hit.distance = t * tileSize, hit.normal = normal;
            hit.point = Vec2{from.x + d.x * hit.distance, from.y + d.y * hit.distance};
            return hit;
        }
        if (tMaxX < tMaxY) { t = tMaxX, tMaxX += deltaX, x += stepX, normal = {float(-stepX), 0}; }
        else { t = tMaxY, tMaxY += deltaY, y += stepY, normal = {0, float(-stepY)}; }
        if (t > limit) { break; }
    }
    return hit;
}

Tilemap::Move Tilemap::MoveBox(Vec2 centre, Vec2 half, Vec2 delta, bool dropThrough) const {
    Move m;
    m.position = centre;
    auto tileOf = [&](float world, float originAxis) { return int(std::floor((world - originAxis) / tileSize)); };
    // x: sweep the leading edge across columns, rows the box spans (minus a skin)
    if (delta.x != 0.0f) {
        const int y0 = tileOf(m.position.y - half.y + kSkin, origin.y), y1 = tileOf(m.position.y + half.y - kSkin, origin.y);
        const float edge = m.position.x + (delta.x > 0 ? half.x : -half.x);
        const float target = edge + delta.x;
        float allowed = delta.x;
        const int c0 = tileOf(delta.x > 0 ? edge - kSkin : edge + kSkin, origin.x) + (delta.x > 0 ? 1 : -1);
        const int c1 = tileOf(delta.x > 0 ? target : target, origin.x);
        for (int c = c0; delta.x > 0 ? c <= c1 : c >= c1; c += delta.x > 0 ? 1 : -1) {
            bool blocked = false;
            for (int r = y0; r <= y1 && !blocked; ++r) { blocked = IsSolid(c, r); }
            if (blocked) {
                const float face = origin.x + float(delta.x > 0 ? c : c + 1) * tileSize;
                allowed = face - edge, m.hitX = true;
                break;
            }
        }
        m.position.x += allowed;
    }
    if (delta.y != 0.0f) {
        const int x0 = tileOf(m.position.x - half.x + kSkin, origin.x), x1 = tileOf(m.position.x + half.x - kSkin, origin.x);
        const float edge = m.position.y + (delta.y > 0 ? half.y : -half.y);
        const float target = edge + delta.y;
        float allowed = delta.y;
        const int r0 = tileOf(delta.y > 0 ? edge - kSkin : edge + kSkin, origin.y) + (delta.y > 0 ? 1 : -1);
        const int r1 = tileOf(target, origin.y);
        for (int r = r0; delta.y > 0 ? r <= r1 : r >= r1; r += delta.y > 0 ? 1 : -1) {
            bool blocked = false;
            const float top = origin.y + float(r + 1) * tileSize;
            for (int c = x0; c <= x1 && !blocked; ++c) {
                const std::uint8_t f = FlagsAt(c, r);
                blocked = (f & Solid) || (delta.y < 0 && (f & OneWay) && !dropThrough && edge >= top - kSkin);
            }
            if (blocked) {
                const float face = delta.y > 0 ? origin.y + float(r) * tileSize : top;
                allowed = face - edge, m.hitY = true;
                (delta.y > 0 ? m.onCeiling : m.onGround) = true;
                break;
            }
        }
        m.position.y += allowed;
    }
    return m;
}

// --- rendering ------------------------------------------------------------------------------------------------------
void Tilemap::BuildMesh(Chunk& chunk, int cx, int cy, int layer, double time, const TileSet& set) {
    std::vector<Vertex2D>& mesh = chunk.mesh[std::size_t(layer)];
    mesh.clear();
    bool animated = false;
    const Cell* cells = &chunk.cells[std::size_t(layer) * kChunkSize * kChunkSize];
    for (int i = 0; i < kChunkSize * kChunkSize; ++i) {
        const Cell& cell = cells[i];
        if (!cell.tile) { continue; }
        TileId id = cell.tile;
        if (!set.animations.empty() && set.IsAnimated(id)) { animated = true, id = set.Animated(id, time); }
        const Rect uv = set.Uv(id);
        const Vec2 p = TileToWorld(cx * kChunkSize + i % kChunkSize, cy * kChunkSize + i / kChunkSize);
        // corners bottom-left, bottom-right, top-right, top-left; texture rows run top-down
        Vec2 tc[4] = {{uv.min.x, uv.max.y}, {uv.max.x, uv.max.y}, {uv.max.x, uv.min.y}, {uv.min.x, uv.min.y}};
        if (cell.flags & Transpose) { std::swap(tc[0], tc[2]); } // (Tiled's diagonal flip: the image's x and y swap)
        if (cell.flags & FlipX) { std::swap(tc[0], tc[1]), std::swap(tc[2], tc[3]); }
        if (cell.flags & FlipY) { std::swap(tc[0], tc[3]), std::swap(tc[1], tc[2]); }
        const Vec2 pos[4] = {p, {p.x + tileSize, p.y}, {p.x + tileSize, p.y + tileSize}, {p.x, p.y + tileSize}};
        for (int k = 0; k < 4; ++k) { mesh.push_back(Vertex2D{pos[k], tc[k], 0xFFFFFFFFu}); }
    }
    chunk.animated[std::size_t(layer)] = animated ? 1 : 0;
    chunk.dirty[std::size_t(layer)] = 0;
    chunk.builtFor[std::size_t(layer)] = std::floor(time * 60.0);
}

std::span<const Vertex2D> Tilemap::ChunkMesh(int chunkX, int chunkY, int layer, double time, const TileSet& set) {
    Chunk* c = Find(chunkX, chunkY);
    if (!c || layer < 0 || layer >= m_layers) { return {}; }
    const std::size_t l = std::size_t(layer);
    if (c->dirty[l] || (c->animated[l] && c->builtFor[l] != std::floor(time * 60.0))) { BuildMesh(*c, chunkX, chunkY, layer, time, set); }
    return c->mesh[l];
}

void Tilemap::Draw(IRenderer2D& renderer, const Rect& visible, double time, int layer, std::int16_t drawLayer, const TileSet* set) {
    if (!set) { set = tileSet; }
    if (!set || layer < 0 || layer >= m_layers) { return; }
    const float chunkMetres = float(kChunkSize) * tileSize;
    const int cx0 = int(std::floor((visible.min.x - origin.x) / chunkMetres)), cx1 = int(std::floor((visible.max.x - origin.x) / chunkMetres));
    const int cy0 = int(std::floor((visible.min.y - origin.y) / chunkMetres)), cy1 = int(std::floor((visible.max.y - origin.y) / chunkMetres));
    auto drawChunk = [&](int cx, int cy) {
        const std::span<const Vertex2D> mesh = ChunkMesh(cx, cy, layer, time, *set);
        if (mesh.empty()) { return; }
        const std::size_t quads = mesh.size() / 4;
        while (m_indices.size() < quads * 6) {
            const std::uint32_t b = std::uint32_t(m_indices.size() / 6 * 4);
            m_indices.insert(m_indices.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
        }
        renderer.DrawMesh(mesh, std::span<const std::uint32_t>(m_indices.data(), quads * 6), set->texture, drawLayer);
    };
    // few chunks on screen: look each up; a huge view over a small map: walk the map instead
    if ((long long)(cx1 - cx0 + 1) * (long long)(cy1 - cy0 + 1) <= (long long)m_chunks.size() * 2) {
        for (int cy = cy0; cy <= cy1; ++cy) { for (int cx = cx0; cx <= cx1; ++cx) { drawChunk(cx, cy); } }
    } else {
        std::vector<std::pair<int, int>> visibleChunks;
        for (const auto& [key, c] : m_chunks) {
            (void)c;
            const int cx = int(std::int32_t(key >> 32)), cy = int(std::int32_t(key & 0xffffffffu));
            if (cx >= cx0 && cx <= cx1 && cy >= cy0 && cy <= cy1) { visibleChunks.push_back({cy, cx}); }
        }
        std::sort(visibleChunks.begin(), visibleChunks.end()); // (stable order: draws do not shuffle between frames)
        for (const auto& [cy, cx] : visibleChunks) { drawChunk(cx, cy); }
    }
}

// --- Tiled JSON ---------------------------------------------------------------------------------------------------
namespace {

constexpr int kCoordLimit = 1 << 24; // tile coordinates from a file (no int overflow in x + offset)
constexpr std::uint32_t kTiledFlipX = 0x80000000u, kTiledFlipY = 0x40000000u, kTiledDiagonal = 0x20000000u, kTiledHex = 0x10000000u;

std::optional<std::vector<std::uint32_t>> TiledData(const Json& layer, std::size_t count, std::string* why) {
    const Json& data = layer["data"];
    std::vector<std::uint32_t> gids;
    if (data.IsArray()) {
        for (const Json& g : data.Items()) { gids.push_back(std::uint32_t(std::min<std::size_t>(g.Unsigned(0), 0xffffffffu))); }
    } else if (data.IsString()) {
        if (!layer["compression"].String("").empty()) { *why = "compressed layer data (" + std::string(layer["compression"].String("")) + "): save the map with CSV or uncompressed base64 layers"; return std::nullopt; }
        static constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<std::uint8_t> bytes;
        std::uint32_t acc = 0;
        int bits = 0;
        for (char ch : data.String()) {
            const std::size_t v = kAlphabet.find(ch);
            if (v == std::string_view::npos) { continue; } // (padding, whitespace)
            acc = (acc << 6) | std::uint32_t(v), bits += 6;
            if (bits >= 8) { bits -= 8, bytes.push_back(std::uint8_t(acc >> bits)); }
        }
        for (std::size_t i = 0; i + 3 < bytes.size(); i += 4) { gids.push_back(std::uint32_t(bytes[i]) | (std::uint32_t(bytes[i + 1]) << 8) | (std::uint32_t(bytes[i + 2]) << 16) | (std::uint32_t(bytes[i + 3]) << 24)); }
    }
    if (gids.size() != count) { *why = "layer data has " + std::to_string(gids.size()) + " tiles, expected " + std::to_string(count); return std::nullopt; }
    return gids;
}

} // namespace

std::optional<TiledMap> LoadTiledJson(std::string_view text, std::string* error, std::string_view externalTileset) {
    auto fail = [&](std::string m) -> std::optional<TiledMap> { if (error) { *error = std::move(m); } return std::nullopt; };
    std::string err;
    const Json doc = Json::Parse(text, &err);
    if (!doc.IsObject()) { return fail(err.empty() ? "not a Tiled map" : err); }
    if (doc["orientation"].String("orthogonal") != "orthogonal") { return fail("only orthogonal maps are supported"); }
    const int mapHeight = std::clamp(doc["height"].Int(0), 0, kCoordLimit);
    TiledMap out;
    // the tile set: embedded, or the external .tsj text the caller read
    const Json& sets = doc["tilesets"];
    if (sets.Size() == 0) { return fail("the map has no tile set"); }
    if (sets.Size() > 1) { return fail("the map uses " + std::to_string(sets.Size()) + " tile sets; merge them into one"); }
    const int firstGid = sets[0]["firstgid"].Int(1);
    Json external;
    const Json* ts = &sets[0];
    if (ts->Has("source")) {
        if (externalTileset.empty()) { return fail("external tile set " + std::string((*ts)["source"].String("")) + ": pass its text"); }
        external = Json::Parse(externalTileset, &err);
        if (!external.IsObject()) { return fail("tile set: " + err); }
        ts = &external;
    }
    TileSet& set = out.tileSet;
    set.tileWidth = (*ts)["tilewidth"].Int(doc["tilewidth"].Int(16)), set.tileHeight = (*ts)["tileheight"].Int(doc["tileheight"].Int(16));
    set.margin = (*ts)["margin"].Int(0), set.spacing = (*ts)["spacing"].Int(0);
    set.textureWidth = (*ts)["imagewidth"].Int(0), set.textureHeight = (*ts)["imageheight"].Int(0);
    set.columns = std::max(1, (*ts)["columns"].Int(1));
    out.image = std::string((*ts)["image"].String(""));
    for (const Json& tile : (*ts)["tiles"].Items()) {
        const TileId id = TileId(tile["id"].Int(0) + 1);
        std::uint8_t flags = 0;
        for (const Json& prop : tile["properties"].Items()) {
            const std::string_view name = prop["name"].String("");
            if (!prop["value"].Bool(false)) { continue; }
            flags |= name == "solid" ? Solid : name == "oneway" ? OneWay : name == "hazard" ? Hazard : name == "ladder" ? Ladder : name == "water" ? Water : 0;
        }
        if (flags) { set.SetFlags(id, flags); }
        if (tile["animation"].Size()) {
            TileAnimation a;
            a.tile = id;
            for (const Json& f : tile["animation"].Items()) { a.frames.push_back(TileId(f["tileid"].Int(0) + 1)), a.durations.push_back(f["duration"].Float(100.0f) / 1000.0f); }
            set.animations.push_back(std::move(a));
        }
    }
    // tile layers (groups flattened in order; object / image layers skipped)
    std::vector<const Json*> layers;
    auto collect = [&](auto&& self, const Json& list) -> void {
        for (const Json& l : list.Items()) {
            const std::string_view type = l["type"].String("");
            if (type == "tilelayer") { layers.push_back(&l); } else if (type == "group") { self(self, l["layers"]); }
        }
    };
    collect(collect, doc["layers"]);
    if (layers.empty()) { return fail("no tile layers"); }
    out.map = Tilemap(int(layers.size()));
    out.map.tileSet = nullptr;
    auto place = [&](int layer, int x0, int y0, int w, std::span<const std::uint32_t> gids) {
        for (std::size_t i = 0; i < gids.size(); ++i) {
            const std::uint32_t g = gids[i];
            const std::uint32_t id = g & ~(kTiledFlipX | kTiledFlipY | kTiledDiagonal | kTiledHex);
            if (id < std::uint32_t(firstGid)) { continue; }
            Cell c;
            c.tile = TileId(std::min<std::uint32_t>(id - std::uint32_t(firstGid) + 1, 0xffffu));
            c.flags = std::uint8_t(((g & kTiledFlipX) ? FlipX : 0) | ((g & kTiledFlipY) ? FlipY : 0) | ((g & kTiledDiagonal) ? Transpose : 0));
            const int tx = x0 + int(i) % w, ty = y0 + int(i) / w; // Tiled: y down
            out.map.Set(tx, mapHeight - 1 - ty, c, layer);
        }
    };
    for (std::size_t li = 0; li < layers.size(); ++li) {
        const Json& l = *layers[li];
        out.layerNames.push_back(std::string(l["name"].String("")));
        std::string why;
        if (l.Has("chunks")) { // infinite maps
            for (const Json& ch : l["chunks"].Items()) {
                const int w = ch["width"].Int(0), h = ch["height"].Int(0);
                if (w <= 0 || h <= 0) { continue; }
                const auto gids = TiledData(ch, std::size_t(w) * std::size_t(h), &why);
                if (!gids) { return fail(std::string(l["name"].String("")) + ": " + why); }
                place(int(li), std::clamp(ch["x"].Int(0), -kCoordLimit, kCoordLimit), std::clamp(ch["y"].Int(0), -kCoordLimit, kCoordLimit), w, *gids);
            }
        } else {
            const int w = l["width"].Int(doc["width"].Int(0)), h = l["height"].Int(mapHeight);
            if (w <= 0 || h <= 0) { continue; }
            const auto gids = TiledData(l, std::size_t(w) * std::size_t(h), &why);
            if (!gids) { return fail(std::string(l["name"].String("")) + ": " + why); }
            place(int(li), std::clamp(l["x"].Int(0), -kCoordLimit, kCoordLimit), std::clamp(l["y"].Int(0), -kCoordLimit, kCoordLimit), w, *gids);
        }
    }
    // our own round-trip offset
    int ox = 0, oy = 0;
    for (const Json& prop : doc["properties"].Items()) {
        if (prop["name"].String("") == "macroOffsetX") { ox = std::clamp(prop["value"].Int(0), -kCoordLimit, kCoordLimit); }
        if (prop["name"].String("") == "macroOffsetY") { oy = std::clamp(prop["value"].Int(0), -kCoordLimit, kCoordLimit); }
    }
    if (ox || oy) {
        Tilemap moved(out.map.LayerCount());
        const TileRect b = out.map.Bounds();
        for (int l = 0; l < out.map.LayerCount(); ++l) {
            for (int y = b.y; y < b.y + b.height; ++y) { for (int x = b.x; x < b.x + b.width; ++x) { moved.Set(x + ox, y + oy, out.map.Get(x, y, l), l); } }
        }
        out.map = std::move(moved);
    }
    return out;
}

std::string SaveTiledJson(const Tilemap& map, const TileSet& set, std::string_view image, std::span<const std::string> layerNames) {
    TileRect b = map.Bounds();
    if (b.width == 0) { b = {0, 0, 1, 1}; }
    auto escape = [](std::string_view s) { std::string o; for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; } o += c; } return o; };
    std::string out = "{\"type\":\"map\",\"version\":\"1.10\",\"orientation\":\"orthogonal\",\"renderorder\":\"right-down\",\"infinite\":false,";
    out += Format("\"width\":{},\"height\":{},\"tilewidth\":{},\"tileheight\":{},", b.width, b.height, set.tileWidth, set.tileHeight);
    out += Format("\"properties\":[{{\"name\":\"macroOffsetX\",\"type\":\"int\",\"value\":{}}},{{\"name\":\"macroOffsetY\",\"type\":\"int\",\"value\":{}}}],", b.x, b.y);
    out += "\"layers\":[";
    for (int l = 0; l < map.LayerCount(); ++l) {
        const std::string name = l < int(layerNames.size()) ? layerNames[std::size_t(l)] : "Layer " + std::to_string(l + 1);
        out += Format("{}{{\"type\":\"tilelayer\",\"id\":{},\"name\":\"{}\",\"x\":0,\"y\":0,\"width\":{},\"height\":{},\"opacity\":1,\"visible\":true,\"data\":[", l ? "," : "", l + 1, escape(name), b.width, b.height);
        for (int ty = 0; ty < b.height; ++ty) {
            const int y = b.y + b.height - 1 - ty;
            for (int x = b.x; x < b.x + b.width; ++x) {
                const Cell c = map.Get(x, y, l);
                std::uint32_t g = c.tile ? std::uint32_t(c.tile) : 0u;
                if (g) { g |= ((c.flags & FlipX) ? kTiledFlipX : 0u) | ((c.flags & FlipY) ? kTiledFlipY : 0u) | ((c.flags & Transpose) ? kTiledDiagonal : 0u); }
                out += (ty || x != b.x) ? "," : "";
                out += std::to_string(g);
            }
        }
        out += "]}";
    }
    const int tileCount = set.columns * std::max(1, (set.textureHeight - 2 * set.margin + set.spacing) / std::max(1, set.tileHeight + set.spacing));
    out += Format("],\"nextlayerid\":{},\"nextobjectid\":1,\"tilesets\":[{{\"firstgid\":1,\"name\":\"tiles\",\"image\":\"{}\",\"imagewidth\":{},\"imageheight\":{},", map.LayerCount() + 1, escape(image), set.textureWidth, set.textureHeight);
    out += Format("\"tilewidth\":{},\"tileheight\":{},\"margin\":{},\"spacing\":{},\"columns\":{},\"tilecount\":{},\"tiles\":[", set.tileWidth, set.tileHeight, set.margin, set.spacing, set.columns, tileCount);
    std::vector<TileId> ids;
    for (TileId id = 1; id <= set.flags.size(); ++id) { if (set.Flags(id)) { ids.push_back(id); } }
    for (const TileAnimation& a : set.animations) { if (!a.frames.empty()) { ids.push_back(a.tile); } }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (std::size_t k = 0; k < ids.size(); ++k) {
        const TileId id = ids[k];
        out += Format("{}{{\"id\":{}", k ? "," : "", id - 1);
        if (const std::uint8_t f = set.Flags(id)) {
            out += ",\"properties\":[";
            bool firstProp = true;
            static constexpr std::pair<std::uint8_t, const char*> kNames[] = {{Solid, "solid"}, {OneWay, "oneway"}, {Hazard, "hazard"}, {Ladder, "ladder"}, {Water, "water"}};
            for (const auto& [bit, name] : kNames) {
                if (!(f & bit)) { continue; }
                out += Format("{}{{\"name\":\"{}\",\"type\":\"bool\",\"value\":true}}", firstProp ? "" : ",", name);
                firstProp = false;
            }
            out += "]";
        }
        for (const TileAnimation& a : set.animations) {
            if (a.tile != id || a.frames.empty()) { continue; }
            out += ",\"animation\":[";
            for (std::size_t i = 0; i < a.frames.size(); ++i) {
                const float d = a.durations.empty() ? 0.1f : a.durations[std::min(i, a.durations.size() - 1)];
                out += Format("{}{{\"tileid\":{},\"duration\":{}}}", i ? "," : "", a.frames[i] - 1, int(std::lround(d * 1000.0f)));
            }
            out += "]";
            break;
        }
        out += "}";
    }
    out += "]}]}";
    return out;
}

} // namespace macro::tiles
