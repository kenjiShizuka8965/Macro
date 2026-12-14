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
    /// Live audio instead of `clip` (voice chat, a microphone): an id from IAudioStreams; the game pushes samples
    /// into its ring buffer every frame.
    std::uint32_t stream = 0;
    VoiceHandle voice{};      ///< runtime, owned by the audio module
};

/// The entity that "hears" (usually the camera target). At most one active.
struct AudioListener {
    bool active = true;
};

/// Live audio streams for AudioEmitter::stream (the audio module provides it as a service): register a ring buffer
/// the game fills (voice chat packets, a microphone), get an id to put in an emitter.
class IAudioStreams {
public:
    struct Stream {
        std::shared_ptr<AudioRingBuffer> ring;
        int channels = 1, sampleRate = 48000;
    };
    virtual ~IAudioStreams() = default;
    virtual std::uint32_t Create(std::shared_ptr<AudioRingBuffer> ring, int channels = 1, int sampleRate = 48000) = 0;
    virtual void Destroy(std::uint32_t id) = 0;
    virtual const Stream* Find(std::uint32_t id) const = 0;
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
struct PauseMusicEvent {};  ///< keeps the position; ResumeMusicEvent continues from it
struct ResumeMusicEvent {};
struct SetBusVolumeEvent {
    AudioBus bus = AudioBus::Master;
    float volume = 1.0f;
};

} // namespace macro
