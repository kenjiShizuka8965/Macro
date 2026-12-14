#pragma once
#include "macro/core/Assets.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro {

/// Texture asset (what AssetManager::Load<Texture>("game://...png") returns).
struct Texture {
    TextureId id{};
    int width = 0;
    int height = 0;
    bool isFallback = false;
};

using TextureHandle = AssetHandle<Texture>;

} // namespace macro
