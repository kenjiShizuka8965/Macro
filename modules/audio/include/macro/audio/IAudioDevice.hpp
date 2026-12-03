#pragma once
// Audio module public interfaces. Two pipelines:
//  * SFX   - short clips decoded fully into memory (ISoundEffect), played polyphonically on voices with
//            per-voice volume / pan / pitch.
//  * Music - long tracks streamed & decoded on the fly (IMusicTrack), one active at a time with
//            looping, fade-in/out and pause/resume.
// plus procedural synth voices (ISynthVoice) for generated sounds such as engine noise.
// Backend: MiniaudioDevice (miniaudio); NullAudioDevice for headless runs.
#include <cstdint>
#include <memory>
#include <span>
#include "macro/core/FileSystem.hpp"

namespace macro {

enum class AudioBus : std::uint8_t { Master, Sfx, Music, Ui, Count };

struct VoiceHandle {
    std::uint32_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr bool operator==(const VoiceHandle&) const noexcept = default;
};

struct PlayParams {
    float volume = 1.0f;
    float pan = 0.0f;   ///< -1 left .. +1 right
    float pitch = 1.0f; ///< playback-rate multiplier
    bool loop = false;
    AudioBus bus = AudioBus::Sfx;
};

/// Decoded, in-memory sound effect (immutable; many voices may play it at once).
class ISoundEffect {
public:
    virtual ~ISoundEffect() = default;
    virtual float DurationSeconds() const = 0;
};

/// Streamed music track.
class IMusicTrack {
public:
    virtual ~IMusicTrack() = default;
    virtual float DurationSeconds() const = 0;
};

enum class Waveform : std::uint8_t { Sine, Square, Saw, Triangle, Noise };

/// Two-oscillator synth patch with a one-pole low-pass filter.
struct SynthPatch {
    Waveform oscA = Waveform::Saw;
    Waveform oscB = Waveform::Square;
    float oscBMix = 0.5f;       ///< 0 = only A, 1 = only B
    float oscBRatio = 0.5f;     ///< frequency of B relative to A (0.5 = sub-octave)
    float noiseMix = 0.0f;
    float frequency = 110.0f;   ///< Hz
    float volume = 0.5f;
    float lowPassHz = 2000.0f;
    AudioBus bus = AudioBus::Sfx;
};

/// A continuously running generated voice; parameters can change every frame (smoothed internally).
class ISynthVoice {
public:
    virtual ~ISynthVoice() = default;
    virtual void SetFrequency(float hz) = 0;
    virtual void SetVolume(float volume) = 0;
    virtual void SetPan(float pan) = 0;
    virtual void SetNoiseMix(float mix) = 0;
    virtual void SetLowPass(float hz) = 0;
    virtual void Start() = 0;
    virtual void Stop() = 0;
};

class IAudioDevice {
public:
    virtual ~IAudioDevice() = default;
    virtual bool Initialize() = 0;
    virtual void Shutdown() = 0;

    // --- resources
    virtual std::unique_ptr<ISoundEffect> CreateSoundEffect(const ByteBuffer& encodedFile) = 0;
    virtual std::unique_ptr<ISoundEffect> CreateSoundEffectFromPcm(std::span<const float> interleaved, int channels, int sampleRate) = 0;
    virtual std::unique_ptr<IMusicTrack> CreateMusicTrack(ByteBuffer encodedFile) = 0;
    virtual std::unique_ptr<ISynthVoice> CreateSynthVoice(const SynthPatch& patch) = 0;

    // --- SFX pipeline
    virtual VoiceHandle Play(const ISoundEffect& sound, const PlayParams& params) = 0;
    virtual void Stop(VoiceHandle voice) = 0;
    virtual void SetVoiceParams(VoiceHandle voice, float volume, float pan, float pitch) = 0;
    virtual bool IsPlaying(VoiceHandle voice) const = 0;
    virtual void StopAll() = 0;

    // --- Music pipeline
    virtual void PlayMusic(IMusicTrack& track, float fadeInSeconds, bool loop) = 0;
    virtual void StopMusic(float fadeOutSeconds) = 0;
    virtual void PauseMusic() = 0;
    virtual void ResumeMusic() = 0;

    // --- mixing
    virtual void SetBusVolume(AudioBus bus, float volume) = 0;
    virtual float GetBusVolume(AudioBus bus) const = 0;
    /// Advances fades and recycles finished voices. Called once per frame by the AudioModule.
    virtual void Update(float deltaTime) = 0;
};

std::unique_ptr<IAudioDevice> CreateDefaultAudioDevice();

} // namespace macro
