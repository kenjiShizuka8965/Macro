#pragma once
// Spatial audio module: implements ISpatialAudio (core/audio/ISpatialAudio.hpp) and provides it as a service. Add it
// after the audio module in apps that want distance models, Doppler, occlusion, air absorption, 3D panning or
// binaural (VR / headphones) placement; without it the audio module pans 2D sounds itself.

#include <array>
#include <memory>
#include <unordered_map>

#include "macro/core/Module.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"

namespace macro {

/// Uses the emitter's own distance model (SpatialEmitter::model / rolloff / distances).
class EmitterDistanceAttenuation final : public IAttenuationModel {
public:
    float Gain(float distance, const SpatialEmitter& e) const override { return dsp::DistanceGain(e.model, distance, e.minDistance, e.maxDistance, e.rolloff); }
};

/// Equal-power stereo panning from the left/right angle (front and back sound the same, as in any stereo panner);
/// `spread` narrows the pan towards the centre. Also fills azimuth/elevation for binaural renderers.
class StereoPanner final : public IPanner {
public:
    void Pan(Vec3 local, float spread, VoiceMix& mix) const override;
};

class SpatialAudio final : public ISpatialAudio {
public:
    explicit SpatialAudio(IVoiceMixer& mixer);
    void SetAttenuationModel(std::unique_ptr<IAttenuationModel> model) override { m_attenuation = std::move(model); }
    void SetPanner(std::unique_ptr<IPanner> panner) override { m_panner = std::move(panner); }
    void SetOcclusionQuery(const IOcclusionQuery* query) override { m_occlusion = query; }
    void SetSpeedOfSound(float metresPerSecond) override { m_speedOfSound = metresPerSecond; }
    void SetAcoustics(const dsp::AcousticScene* scene) override { m_acoustics = scene, m_roomAge = 1e9f; }
    void Update(World& world, float deltaTime) override;

private:
    IVoiceMixer* m_mixer;
    std::unique_ptr<IAttenuationModel> m_attenuation;
    std::unique_ptr<IPanner> m_panner;
    const IOcclusionQuery* m_occlusion = nullptr;
    float m_speedOfSound = 343.0f;
    const dsp::AcousticScene* m_acoustics = nullptr;
    /// Per listener (by player): its room (smoothed estimate, last estimate, where / when it was cast) and how loud
    /// the voices it mixed were last frame - the reverb follows the listeners that hear the most.
    struct ListenerRoom { AudioEnvironment room, target; Vec3 at{1e9f, 1e9f, 1e9f}; float age = 1e9f, energy = 0, nextEnergy = 0; };
    std::array<ListenerRoom, 8> m_rooms{};
    float m_roomAge = 1e9f; ///< (SetAcoustics: re-cast every room now)
    /// Early reflections per emitter (entity): refreshed every 0.1 s for the listener that hears it best.
    struct Reflections { float age = 1e9f; std::uint8_t count = 0; std::array<ReflectionTap, 4> taps{}; std::uint32_t seen = 0; };
    std::unordered_map<std::uint64_t, Reflections> m_reflections;
    std::uint32_t m_frame = 0;
public:
    /// Gain a fully blocked source keeps (sound bending round the wall: until diffraction is modelled).
    float occlusionLeak = 0.2f;
    bool earlyReflections = true; ///< image-source reflections from the acoustic scene
};

class SpatialAudioModule final : public IModule {
public:
    std::string_view Name() const override { return "Spatial audio"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    ISpatialAudio* Get() { return m_spatial.get(); }

private:
    std::unique_ptr<SpatialAudio> m_spatial;
};

} // namespace macro
