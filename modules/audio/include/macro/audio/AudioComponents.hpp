#pragma once
// Audio components and events. Gameplay code triggers sounds by *publishing events*; the audio
// module is the only subscriber, so gameplay never calls the audio backend directly.
#include "macro/audio/AudioAssets.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/Math.hpp"

namespace macro {

/// Positional sound source attached to an entity (panning/attenuation relative to the listener).
struct AudioEmitter {
    SoundHandle clip{};
    float volume = 1.0f;
    float pitch = 1.0f;
    float range = 40.0f;      ///< metres until silent
    bool loop = false;
    bool playing = false;     ///< set true to start; the module clears it for one-shots when done
    VoiceHandle voice{};      ///< runtime, owned by the audio module
};

/// The entity that "hears" (usually the camera target). At most one active.
struct AudioListener {
    bool active = true;
};

struct PlaySoundEvent {
    SoundHandle clip{};
    Vec2 position{};
    bool positional = false;
    float volume = 1.0f;
    float pitch = 1.0f;
    AudioBus bus = AudioBus::Sfx;
};
struct PlayMusicEvent {
    MusicHandle music{};
    float fadeInSeconds = 1.0f;
    bool loop = true;
};
struct StopMusicEvent {
    float fadeOutSeconds = 1.0f;
};
struct SetBusVolumeEvent {
    AudioBus bus = AudioBus::Master;
    float volume = 1.0f;
};

} // namespace macro
