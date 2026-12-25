#pragma once
#include "macro/core/render/Texture.hpp"
#include "macro/core/render/IRenderer2D.hpp"

namespace macro::sprites { struct Clip; } // SpriteSheet.hpp
namespace macro::tiles { class Tilemap; struct TileSet; } // Tilemap.hpp

namespace macro {

/// Draws a textured quad at the entity's WorldTransform.
struct Sprite {
    TextureHandle texture{};
    Rect uv{{0, 0}, {1, 1}};
    Vec2 size{1, 1};          ///< metres
    Vec2 pivot{0.5f, 0.5f};
    Color tint = Color::White();
    std::int16_t layer = 0;
    bool visible = true;
};

/// Frame-based sprite animation over a horizontal strip in the sprite's texture.
struct SpriteAnimation {
    std::uint16_t frameCount = 1;
    std::uint16_t currentFrame = 0;
    float frameDuration = 0.1f;
    float timer = 0.0f;
    bool loop = true;
};

/// Plays a clip of atlas frames (any rects, per-frame durations, tags from Aseprite / TexturePacker JSON or cut from
/// a sheet: SpriteSheet.hpp) on the entity's Sprite. Trimmed frames keep their place: with baseSize set, the sprite's
/// size and pivot follow each frame so the character does not jitter. Components are plain data: the clip is owned
/// elsewhere (the SheetData you loaded) and must outlive the entities that play it.
struct SpriteClip {
    const sprites::Clip* clip = nullptr;
    double time = 0.0;          ///< seconds into the clip
    float speed = 1.0f;
    bool loop = true;
    bool playing = true;
    Vec2 baseSize{0, 0};        ///< metres of an untrimmed frame (0: leave Sprite::size alone)
    Vec2 basePivot{0.5f, 0.5f}; ///< pivot within the untrimmed frame (0,0 = bottom-left, like Sprite::pivot)
    std::uint32_t frame = 0;    ///< (output) the frame shown
};

/// Draws one layer of a tilemap (its visible chunks, cached meshes) each frame. The map and tile set are owned
/// elsewhere and must outlive the entity; the entity's position is ignored (the map has its own origin).
struct TilemapLayer {
    tiles::Tilemap* map = nullptr;
    const tiles::TileSet* tileSet = nullptr; ///< null: the map's own tileSet
    int layer = 0;
    std::int16_t drawLayer = 0;              ///< sorting against sprites (Sprite::layer)
    bool visible = true;
};

/// Marks the entity whose camera is used for rendering; position follows the entity.
struct CameraComponent {
    Camera2D camera{};
    bool active = true;
};

} // namespace macro
