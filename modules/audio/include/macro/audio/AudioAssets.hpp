#pragma once
#include <memory>
#include "macro/audio/IAudioDevice.hpp"
#include "macro/core/Assets.hpp"

namespace macro {

/// Asset wrapper for sound effects (wav/ogg/mp3/flac). Missing files fall back to a generated beep.
struct SoundClip {
    std::shared_ptr<ISoundEffect> effect;
    bool isFallback = false;
};
/// Asset wrapper for streamed music.
struct MusicClip {
    std::shared_ptr<IMusicTrack> track;
    bool isFallback = false;
};

using SoundHandle = AssetHandle<SoundClip>;
using MusicHandle = AssetHandle<MusicClip>;

} // namespace macro
