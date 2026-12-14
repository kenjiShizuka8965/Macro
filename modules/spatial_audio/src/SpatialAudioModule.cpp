#include "macro/core/audio/Acoustics.hpp"
#include "macro/spatial_audio/SpatialAudioModule.hpp"

#include <cmath>

#include "macro/core/Components.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"

namespace macro {

namespace {

/// An entity's position and orientation: Transform3D (3D) or WorldTransform (2D in the x/y plane, z = 0).
bool Pose(World& world, Entity e, Vec3& position, Quat& rotation) {
    if (const Transform3D* t = world.Get<Transform3D>(e)) { position = t->position, rotation = t->rotation; return true; }
    if (const WorldTransform* w = world.Get<WorldTransform>(e)) { position = {w->value.position.x, w->value.position.y, 0}, rotation = {}; return true; }
    return false;
}

} // namespace

void StereoPanner::Pan(Vec3 local, float spread, VoiceMix& mix) const {
    const float horizontal = std::sqrt(local.x * local.x + local.y * local.y);
    const float distance = std::sqrt(horizontal * horizontal + local.z * local.z);
    if (distance < 1e-4f) { mix.pan = 0, mix.azimuth = 0, mix.elevation = 0; return; }
    mix.azimuth = std::atan2(local.x, local.y), mix.elevation = std::atan2(local.z, horizontal);
    // sin(azimuth) is the left/right component: behind sounds like in front, as with any stereo pair.
    // At most 0.85: the far ear still gets ~-19 dB (sound reaches it round the head). Full silence on one side feels
    // unnatural on headphones - like a pressure / ringing in the silent ear.
    mix.pan = std::clamp(local.x / distance, -1.0f, 1.0f) * (1.0f - std::clamp(spread, 0.0f, 1.0f)) * 0.85f;
}

SpatialAudio::SpatialAudio(IVoiceMixer& mixer) : m_mixer(&mixer), m_attenuation(std::make_unique<EmitterDistanceAttenuation>()), m_panner(std::make_unique<StereoPanner>()) {}

void SpatialAudio::Update(World& world, float deltaTime) {
    struct Listener { Vec3 position, velocity; Quat rotation; float gain; bool binaural; std::uint8_t player; };
    std::vector<Listener> listeners;
    world.Each<SpatialListener>([&](Entity e, SpatialListener& l) {
        Vec3 p;
        Quat q;
        if (!l.active || !Pose(world, e, p, q)) { return; }
        const Vec3 v = l.hasLast && deltaTime > 0 ? (p - l.lastPosition) * (1.0f / deltaTime) : Vec3{};
        l.lastPosition = p, l.hasLast = true;
        listeners.push_back({p, v, q, l.gain, l.binaural, l.player});
    });
    // Environment: player 0's (the lowest player's) reverb zone - highest priority, weight from how deep inside.
    AudioEnvironment environment;
    if (!listeners.empty()) {
        const Listener* first = &listeners.front();
        for (const Listener& l : listeners) { if (l.player < first->player) { first = &l; } }
        const Vec3 at = first->position;
        int bestPriority = -2147483647;
        world.Each<ReverbZone>([&](Entity e, ReverbZone& z) {
            Vec3 center;
            Quat unused;
            if (!Pose(world, e, center, unused)) { return; }
            const Vec3 d = at - center;
            // Distance outside the box (0 inside), then a linear fade over blendDistance.
            const Vec3 out{std::max(std::fabs(d.x) - z.halfExtents.x, 0.0f), std::max(std::fabs(d.y) - z.halfExtents.y, 0.0f), std::max(std::fabs(d.z) - z.halfExtents.z, 0.0f)};
            const float weight = std::clamp(1.0f - out.Length() / std::max(z.blendDistance, 1e-3f), 0.0f, 1.0f);
            if (weight > 0 && (z.priority > bestPriority || (z.priority == bestPriority && weight > environment.amount))) {
                bestPriority = z.priority, environment = {z.reverb, weight};
            }
        });
    }
    if (environment.amount <= 0.0f && m_acoustics && !listeners.empty()) {
        // No reverb zone here: estimate the room from the geometry around player 0 (re-cast when they moved 0.5 m
        // or every 0.5 s; 64 rays), and glide towards it over ~0.3 s so walking through a door does not jump.
        const Listener* first = &listeners.front();
        for (const Listener& l : listeners) { if (l.player < first->player) { first = &l; } }
        m_roomAge += deltaTime;
        if ((first->position - m_roomAt).Length() > 0.5f || m_roomAge > 0.5f) {
            const auto est = m_acoustics->EstimateRoom(first->position);
            m_roomTarget = {est.reverb, est.amount}, m_roomAt = first->position, m_roomAge = 0;
        }
        const float k = 1.0f - std::exp(-deltaTime / 0.3f);
        auto glide = [k](float& a, float b) { a += (b - a) * k; };
        glide(m_room.amount, m_roomTarget.amount), glide(m_room.reverb.roomSize, m_roomTarget.reverb.roomSize);
        glide(m_room.reverb.damping, m_roomTarget.reverb.damping), glide(m_room.reverb.preDelayMs, m_roomTarget.reverb.preDelayMs);
        m_room.reverb.wet = m_roomTarget.reverb.wet, m_room.reverb.dry = m_roomTarget.reverb.dry, m_room.reverb.width = m_roomTarget.reverb.width;
        environment = m_room;
    }
    world.SetResource(environment);
    const IOcclusionQuery* occlusion = m_occlusion ? m_occlusion : static_cast<const IOcclusionQuery*>(m_acoustics);
    world.Each<SpatialEmitter, AudioVoiceLink>([&](Entity e, SpatialEmitter& em, AudioVoiceLink& link) {
        Vec3 p;
        Quat q;
        if (!Pose(world, e, p, q)) { return; }
        const Vec3 velocity = em.hasLast && deltaTime > 0 ? (p - em.lastPosition) * (1.0f / deltaTime) : Vec3{};
        em.lastPosition = p, em.hasLast = true;
        if (link.voice == 0 || !m_mixer->IsVoiceActive(link.voice)) { return; }
        // The listener that hears this voice loudest mixes it (split screen: no double sounds).
        VoiceMix best;
        best.gain = 0;
        bool any = false;
        for (const Listener& l : listeners) {
            const Vec3 toSource = p - l.position;
            const float distance = toSource.Length();
            VoiceMix mix;
            mix.gain = l.gain * m_attenuation->Gain(distance, em);
            if (occlusion && em.occludable) {
                const float o = std::clamp(occlusion->Occlusion(l.position, p), 0.0f, 1.0f);
                mix.gain *= 1.0f - 0.7f * o;                      // walls: quieter...
                mix.lowPassHz = std::min(mix.lowPassHz, 20000.0f * std::pow(0.05f, o)); // ...and muffled (1 kHz fully blocked)
            }
            if (em.airAbsorption) { mix.lowPassHz = std::min(mix.lowPassHz, dsp::AirAbsorptionCutoff(distance)); }
            // Listener frame: right, forward, up from its rotation (engine axes: +x right, -z forward, +y up).
            const Vec3 right = l.rotation.Rotate({1, 0, 0}), forward = l.rotation.Rotate({0, 0, -1}), up = l.rotation.Rotate({0, 1, 0});
            m_panner->Pan({Dot(toSource, right), Dot(toSource, forward), Dot(toSource, up)}, em.spread, mix);
            mix.binaural = l.binaural;
            if (em.dopplerScale > 0 && distance > 1e-3f) {
                const Vec3 dir = toSource * (1.0f / distance); // listener -> source
                const float listenerTowards = Dot(l.velocity, dir) * em.dopplerScale, sourceTowards = -Dot(velocity, dir) * em.dopplerScale;
                mix.pitch = dsp::DopplerFactor(listenerTowards, sourceTowards, m_speedOfSound);
            }
            if (!any || mix.gain > best.gain) { best = mix, any = true; }
        }
        if (!any) { best = VoiceMix{}; } // no listener: plain, unpanned
        m_mixer->SetVoiceMix(link.voice, best);
    });
}

bool SpatialAudioModule::Initialize(EngineContext& ctx) {
    IVoiceMixer* mixer = ctx.services->Get<IVoiceMixer>();
    if (!mixer) {
        ctx.log->Warn("Spatial audio", "no IVoiceMixer service (add the audio module first): spatial audio is off");
        return true;
    }
    m_spatial = std::make_unique<SpatialAudio>(*mixer);
    ctx.services->Provide<ISpatialAudio>(m_spatial.get(), ctx.owner);
    SpatialAudio* spatial = m_spatial.get();
    // After gameplay moved things (Update), before the audio module applies the mixes (its late Update).
    ctx.scheduler->Add("SpatialAudio.Update", Phase::Update, [spatial](World& w, const FrameTime& t) { spatial->Update(w, t.deltaTime); }, ctx.owner, 40000);
    return true;
}

void SpatialAudioModule::Shutdown(EngineContext& ctx) {
    if (m_spatial) { ctx.services->Revoke<ISpatialAudio>(); }
    m_spatial.reset();
}

} // namespace macro
