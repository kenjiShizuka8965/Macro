#pragma once
// Spatial audio module: implements ISpatialAudio (core/audio/ISpatialAudio.hpp) and provides it as a service. Add it
// after the audio module in apps that want distance models, Doppler, occlusion, air absorption, 3D panning or
// binaural (VR / headphones) placement; without it the audio module pans 2D sounds itself.

#include <memory>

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
    AudioEnvironment m_room;      ///< smoothed estimate
    AudioEnvironment m_roomTarget; ///< last estimate
    Vec3 m_roomAt{1e9f, 1e9f, 1e9f};
    float m_roomAge = 1e9f;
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
