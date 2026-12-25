#pragma once
// The seam between "what a voice should sound like" (spatial audio, an engine feature) and "how
// voices are mixed" (the audio backend). It lives in core so the spatial-audio module and the audio
// module can both use it without depending on each other (NFR-01). The audio module provides IVoiceMixer as a
// service; while an ISpatialAudio service exists, its emitters take their mix from it.
#include <array>
#include <cstdint>
#include <span>
#include "macro/core/NonCopyable.hpp"

namespace macro {

/// One early reflection of a voice: a delayed, quieter, panned copy (the image-source paths of the acoustics).
struct ReflectionTap {
    float delayMs = 0;  ///< after the direct sound
    float gain = 0;     ///< relative to the direct sound
    float pan = 0;      ///< -1 left .. 1 right
};

/// Per-voice parameters set every frame by whoever spatialises the voice.
struct VoiceMix {
    float gain = 1.0f;        ///< linear, after distance attenuation and occlusion
    float pan = 0.0f;         ///< -1 left .. 1 right (stereo); ignored by an HRTF renderer
    float pitch = 1.0f;       ///< playback-rate factor (Doppler is applied here)
    float lowPassHz = 22050.0f; ///< occlusion / distance air absorption
    float azimuth = 0.0f, elevation = 0.0f; ///< radians, 0 = ahead, + = right / up: for binaural (HRTF) rendering
    bool binaural = false;    ///< render with azimuth/elevation (headphones, VR) instead of pan
    std::uint8_t reflectionCount = 0;           ///< early reflections in use (0: none)
    std::array<ReflectionTap, 4> reflections{}; ///< strongest first
};

/// Component kept by the audio module on every entity whose sound is playing: which voice it is, so the spatial
/// module can address it without knowing the audio module's own components.
struct AudioVoiceLink {
    std::uint32_t voice = 0;
};

/// A 3D position: 2D games leave z = 0, so the same interfaces serve a later 3D renderer.
struct Position3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

class IVoiceMixer : public NonCopyable {
public:
    virtual ~IVoiceMixer() = default;
    virtual void SetVoiceMix(std::uint32_t voice, const VoiceMix& mix) = 0;
    virtual bool IsVoiceActive(std::uint32_t voice) const = 0;
    virtual float SampleRate() const = 0;
};

/// A DSP node on a bus (reverb, compressor, EQ), run by the backend on its audio thread.
class IAudioEffect : public NonCopyable {
public:
    virtual ~IAudioEffect() = default;
    virtual void Prepare(float sampleRate, std::uint32_t channels) = 0;
    /// In place on interleaved frames. Must not allocate or lock (real-time thread).
    virtual void Process(std::span<float> interleaved, std::uint32_t channels) = 0;
};

} // namespace macro
