#pragma once
// Spatial audio subsystem interface (implemented by modules/spatial_audio). Separate from the audio backend: the
// backend (miniaudio, Web Audio, a console API) decodes, mixes and outputs; deciding how loud, where and how muffled a
// sound is depends on the world (entities, listeners, walls, speed), so it lives beside the ECS. The spatial module
// reads SpatialEmitter / SpatialListener and the AudioVoiceLink the audio module keeps, and writes one VoiceMix per
// voice through IVoiceMixer (AudioMix.hpp). Not adding the module leaves the audio module's simple 2D panning.
//
// Stages, each replaceable: attenuation model -> occlusion query -> panner (stereo / binaural) -> Doppler -> air
// absorption. Positions: Transform3D when the entity has one (y up, -z forward), else WorldTransform (2D, z = 0).

#include <cstdint>
#include <memory>

#include "macro/core/AudioMix.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/NonCopyable.hpp"
#include "macro/core/audio/Dsp.hpp"

namespace macro {
namespace dsp { class AcousticScene; }

/// Component: how space affects an entity's sound (its voice comes from the audio module).
struct SpatialEmitter {
    float minDistance = 2.0f;  ///< full volume inside this radius (metres)
    float maxDistance = 15.0f; ///< audible range: silent from here (fades out over its last 40%); ~15 m = a voice outdoors
    float rolloff = 1.0f;
    dsp::DistanceModel model = dsp::DistanceModel::Inverse;
    float dopplerScale = 1.0f; ///< 0 = no Doppler
    float spread = 0.0f;       ///< 0 = point source .. 1 = fills the stereo field
    bool occludable = true;
    bool airAbsorption = true;
    // runtime (the module's): last position for the velocity
    Vec3 lastPosition{};
    bool hasLast = false;
};

/// Component: a listener. Split screen has one per local player; each voice is mixed from the listener that hears
/// it loudest (no double sounds).
struct SpatialListener {
    std::uint8_t player = 0;
    float gain = 1.0f;
    bool active = true;
    bool binaural = false; ///< headphones / VR: azimuth + elevation for an HRTF renderer instead of a pan
    Vec3 lastPosition{};
    bool hasLast = false;
};

/// Component: a room with its own reverb (hall, cave, bathroom), a box of `halfExtents` around the entity's position.
/// The listener's room drives the environment reverb, cross-faded over `blendDistance` at the edges; the highest
/// priority wins where rooms overlap.
struct ReverbZone {
    Vec3 halfExtents{5, 3, 5};
    float blendDistance = 2.0f;
    int priority = 0;
    dsp::Reverb::Params reverb{0.85f, 0.4f, 0.35f, 1.0f, 1.0f, 20.0f};
};

/// World resource written by the spatial module each frame: the environment player 0's listener is in. The audio
/// module applies it (IAudioDevice::SetEnvironmentReverb).
struct AudioEnvironment {
    dsp::Reverb::Params reverb{};
    float amount = 0.0f; ///< 0 = outdoors / no zone .. 1 = fully inside a zone
};

/// Distance -> gain.
class IAttenuationModel : public NonCopyable {
public:
    virtual ~IAttenuationModel() = default;
    virtual float Gain(float distance, const SpatialEmitter& emitter) const = 0;
};

/// 0 (clear) .. 1 (fully blocked) between a listener and an emitter, usually a physics ray cast supplied by the
/// composition root or the game (so this subsystem does not depend on physics).
class IOcclusionQuery : public NonCopyable {
public:
    virtual ~IOcclusionQuery() = default;
    virtual float Occlusion(Vec3 listener, Vec3 emitter) const = 0;
};

/// Direction -> placement. `local`: the emitter in the listener's frame (+x right, +y forward, +z up).
class IPanner : public NonCopyable {
public:
    virtual ~IPanner() = default;
    virtual void Pan(Vec3 local, float spread, VoiceMix& mix) const = 0;
};

class ISpatialAudio : public NonCopyable {
public:
    virtual ~ISpatialAudio() = default;
    virtual void SetAttenuationModel(std::unique_ptr<IAttenuationModel> model) = 0; ///< null = the emitter's own model
    virtual void SetPanner(std::unique_ptr<IPanner> panner) = 0;
    virtual void SetOcclusionQuery(const IOcclusionQuery* query) = 0; ///< nullptr = no occlusion
    virtual void SetSpeedOfSound(float metresPerSecond) = 0;          ///< Doppler (343 by default)
    /// Ray-traced acoustics from level geometry (audio/Acoustics.hpp): occlusion when no query is set, and the
    /// environment reverb estimated around player 0's listener wherever no ReverbZone applies. nullptr = off.
    virtual void SetAcoustics(const dsp::AcousticScene* scene) { (void)scene; }
    /// Reads emitters and listeners, writes one VoiceMix per playing voice. The module runs it every frame.
    virtual void Update(World& world, float deltaTime) = 0;
};

} // namespace macro
