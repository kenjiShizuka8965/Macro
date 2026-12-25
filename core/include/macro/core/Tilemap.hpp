#pragma once
// Tilemaps: sparse 32 x 32 chunks of cells over any number of layers, tile sets with per-tile flags and animations,
// autotiling (47-tile blob and 16-tile edge sets), cached per-chunk meshes drawn with one DrawMesh per visible chunk,
// and grid collision (solid rectangle merging for physics, ray casts, a platformer-style box mover with one-way tiles).
//
// Coordinates: tile (x, y) covers [origin + (x, y) * tileSize, origin + (x + 1, y + 1) * tileSize] in the world, y up
// (an editor's y-down rows are flipped on import). Tile ids count from 1; 0 is empty.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/render/RenderIds.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro { class IRenderer2D; }

namespace macro::tiles {

using TileId = std::uint16_t;
inline constexpr int kChunkSize = 32;

enum CellFlags : std::uint8_t { FlipX = 1, FlipY = 2, Transpose = 4 }; ///< Transpose + a flip = a 90-degree turn
struct Cell {
    TileId tile = 0;
    std::uint8_t flags = 0;
    std::uint8_t terrain = 0; ///< autotiling terrain painted here (0 = none)
    bool operator==(const Cell&) const = default;
};

enum TileFlags : std::uint8_t { Solid = 1, OneWay = 2, Hazard = 4, Ladder = 8, Water = 16 };

struct TileAnimation {
    TileId tile = 0;              ///< the id placed in the map
    std::vector<TileId> frames;   ///< ids shown in turn
    std::vector<float> durations; ///< seconds per frame (one value = all frames)
};

struct TileSet {
    TextureId texture{};
    int textureWidth = 0, textureHeight = 0;
    int tileWidth = 16, tileHeight = 16;
    int margin = 0, spacing = 0;
    int columns = 1;
    float inset = 0.0f;                    ///< uv inset in texels (against bleeding on tile sheets without extrusion)
    std::vector<std::uint8_t> flags;       ///< TileFlags per tile (index id - 1); missing = 0
    std::vector<TileAnimation> animations;

    /// A sheet of `columns` x rows tiles: columns from the texture size.
    static TileSet Grid(TextureId texture, int textureWidth, int textureHeight, int tileWidth, int tileHeight, int margin = 0, int spacing = 0);
    Rect Uv(TileId tile) const;
    std::uint8_t Flags(TileId tile) const { return tile && tile <= flags.size() ? flags[tile - 1u] : 0; }
    void SetFlags(TileId tile, std::uint8_t value);
    /// The id to draw for `tile` at `time` (itself when not animated).
    TileId Animated(TileId tile, double time) const;
    bool IsAnimated(TileId tile) const;
};

// --- autotiling -----------------------------------------------------------------------------------------------------
/// Neighbour bits: N=1, NE=2, E=4, SE=8, S=16, SW=32, W=64, NW=128 (N = +y).
/// A blob mask keeps a corner only when both edges beside it are set; 47 such masks exist.
std::uint8_t ReduceBlobMask(std::uint8_t mask);
/// 0..46: the rank of the reduced mask among the 47 (tiles laid out in that order: BlobMasks()).
int BlobIndex(std::uint8_t mask);
std::span<const std::uint8_t> BlobMasks();

struct Terrain {
    std::uint8_t id = 1;
    std::array<TileId, 256> tileForMask{}; ///< the tile for each 8-neighbour mask of same-terrain cells
    std::vector<TileId> variants;          ///< optional: random alternatives for the fully surrounded tile (mask 255)
    /// 47 tiles from `first` in BlobMasks() order.
    static Terrain Blob47(std::uint8_t id, TileId first);
    /// 16 tiles from `first`, indexed by the 4-neighbour mask (N=1, E=2, S=4, W=8).
    static Terrain Edge16(std::uint8_t id, TileId first);
};

// --- the map --------------------------------------------------------------------------------------------------------
struct TileRect { int x = 0, y = 0, width = 0, height = 0; };

class Tilemap {
public:
    explicit Tilemap(int layers = 1);

    Vec2 origin{0, 0};
    float tileSize = 1.0f;   ///< metres per tile
    int collisionLayer = 0;  ///< the layer whose tiles' flags collide (-1: every layer)
    const TileSet* tileSet = nullptr; ///< flags for collision (and the default for Draw)

    int LayerCount() const { return m_layers; }
    Cell Get(int x, int y, int layer = 0) const;
    void Set(int x, int y, Cell cell, int layer = 0);
    void SetTile(int x, int y, TileId tile, int layer = 0) { Set(x, y, Cell{tile, 0, 0}, layer); }
    void Fill(int x, int y, int width, int height, Cell cell, int layer = 0);
    void Clear(int layer = -1);
    /// The used area (tiles), over every layer; empty when nothing is set.
    TileRect Bounds() const;
    std::size_t ChunkCount() const { return m_chunks.size(); }

    /// Paints the terrain at (x, y) and re-picks the tiles of it and its 8 neighbours.
    void PaintTerrain(int x, int y, const Terrain& terrain, int layer = 0);
    void EraseTerrain(int x, int y, int layer = 0);
    void AddTerrain(const Terrain& terrain);

    // world <-> tiles
    Vec2 TileToWorld(int x, int y) const { return origin + Vec2{float(x), float(y)} * tileSize; } ///< bottom-left corner
    void WorldToTile(Vec2 world, int& x, int& y) const;

    // collision (needs tileSet)
    std::uint8_t FlagsAt(int x, int y) const;
    bool IsSolid(int x, int y) const { return (FlagsAt(x, y) & Solid) != 0; }
    /// Solid tiles of the region merged greedily into few rectangles (static colliders for a physics engine).
    std::vector<TileRect> SolidRects(const TileRect& region, std::uint8_t mask = Solid) const;
    struct Hit { bool hit = false; int tileX = 0, tileY = 0; Vec2 point{}, normal{}; float distance = 0.0f; };
    /// First solid tile along the ray (grid traversal), within maxDistance metres.
    Hit Raycast(Vec2 origin, Vec2 direction, float maxDistance, std::uint8_t mask = Solid) const;
    struct Move { Vec2 position{}; bool hitX = false, hitY = false, onGround = false, onCeiling = false; };
    /// Moves an axis-aligned box (centre, half size) by `delta`, x first then y, stopping at solid tiles; one-way tiles
    /// stop it only when falling onto them from above (and not when `dropThrough`).
    Move MoveBox(Vec2 centre, Vec2 halfSize, Vec2 delta, bool dropThrough = false) const;

    // rendering
    /// Draws one layer's visible chunks: one DrawMesh each, meshes cached until a cell in the chunk changes (chunks
    /// with animated tiles rebuild when a frame changes). `visible`: the world rect on screen (camera bounds).
    void Draw(IRenderer2D& renderer, const Rect& visible, double time, int layer = 0, std::int16_t drawLayer = 0, const TileSet* set = nullptr);
    /// The quads Draw submits for a chunk (testing, custom renderers): 4 vertices per tile.
    std::span<const Vertex2D> ChunkMesh(int chunkX, int chunkY, int layer, double time, const TileSet& set);

private:
    struct Chunk {
        std::vector<Cell> cells;                 ///< layers x 32 x 32
        std::vector<std::vector<Vertex2D>> mesh; ///< per layer
        std::vector<std::uint8_t> dirty;         ///< per layer
        std::vector<std::uint8_t> animated;      ///< per layer: has animated tiles
        std::vector<double> builtFor;            ///< per layer: the animation time step the mesh shows
        int used = 0;                            ///< non-empty cells (all layers)
    };
    static std::uint64_t Key(int cx, int cy) { return (std::uint64_t(std::uint32_t(cx)) << 32) | std::uint32_t(cy); }
    Chunk* Find(int cx, int cy);
    const Chunk* Find(int cx, int cy) const;
    void Retile(int x, int y, int layer);
    void BuildMesh(Chunk& chunk, int cx, int cy, int layer, double time, const TileSet& set);

    int m_layers = 1;
    std::unordered_map<std::uint64_t, Chunk> m_chunks;
    std::vector<Terrain> m_terrains;
    std::vector<std::uint32_t> m_indices; ///< shared quad index list for DrawMesh
};

// --- Tiled (mapeditor.org) JSON maps ----------------------------------------------------------------------------------
/// A map from a Tiled .tmj / .json file: orthogonal, finite or infinite, layer data as CSV arrays or uncompressed
/// base64 (compressed layers: an error asking for CSV), flip flags, one tile set (embedded, or external with its
/// .tsj text given). Tile properties solid / oneway / hazard / ladder / water (bool) become TileFlags; tile
/// animations come along. Rows are flipped to y up: Tiled's bottom row is y = 0.
struct TiledMap {
    Tilemap map;
    TileSet tileSet;                    ///< texture left empty: load `image` and set it
    std::string image;                  ///< the tile set's image path, as written in the file
    std::vector<std::string> layerNames; ///< tile layers in file order (= Tilemap layers)
};
std::optional<TiledMap> LoadTiledJson(std::string_view tmj, std::string* error = nullptr, std::string_view externalTileset = {});
/// The map (all layers) as a Tiled JSON map with an embedded tile set: CSV data over the used area; the offset of the
/// used area is kept in map properties so a round trip puts tiles back where they were.
std::string SaveTiledJson(const Tilemap& map, const TileSet& set, std::string_view image, std::span<const std::string> layerNames = {});

} // namespace macro::tiles
