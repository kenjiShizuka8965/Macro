#pragma once
#include "macro/core/render/Texture.hpp"
#include "macro/core/render/IRenderer2D.hpp"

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

/// Marks the entity whose camera is used for rendering; position follows the entity.
struct CameraComponent {
    Camera2D camera{};
    bool active = true;
};

} // namespace macro
