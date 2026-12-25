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
    // Environment per listener: its reverb zone (highest priority, weight from how deep inside), else the room
    // estimated from the geometry around it (re-cast when it moved 0.5 m or every 0.5 s; 64 rays, glided over ~0.3 s).
    // One output has one reverb: listeners are blended by how loud the voices they mixed were last frame.
    ++m_frame;
    const float k = 1.0f - std::exp(-deltaTime / 0.3f);
    AudioEnvironment environment;
    float weightSum = 0;
    for (const Listener& l : listeners) {
        ListenerRoom& lr = m_rooms[std::min<std::size_t>(l.player, m_rooms.size() - 1)];
        lr.energy = lr.nextEnergy, lr.nextEnergy = 0;
        AudioEnvironment mine;
        int bestPriority = -2147483647;
        world.Each<ReverbZone>([&](Entity e, ReverbZone& z) {
            Vec3 center;
            Quat unused;
            if (!Pose(world, e, center, unused)) { return; }
            const Vec3 d = l.position - center;
            const Vec3 out{std::max(std::fabs(d.x) - z.halfExtents.x, 0.0f), std::max(std::fabs(d.y) - z.halfExtents.y, 0.0f), std::max(std::fabs(d.z) - z.halfExtents.z, 0.0f)};
            const float weight = std::clamp(1.0f - out.Length() / std::max(z.blendDistance, 1e-3f), 0.0f, 1.0f);
            if (weight > 0 && (z.priority > bestPriority || (z.priority == bestPriority && weight > mine.amount))) { bestPriority = z.priority, mine = {z.reverb, weight}; }
        });
        if (mine.amount <= 0.0f && m_acoustics) {
            lr.age = m_roomAge > 1e8f ? 1e9f : lr.age + deltaTime;
            if ((l.position - lr.at).Length() > 0.5f || lr.age > 0.5f) {
                const auto est = m_acoustics->EstimateRoom(l.position);
                lr.target = {est.reverb, est.amount}, lr.at = l.position, lr.age = 0;
            }
            auto glide = [k](float& a, float b) { a += (b - a) * k; };
            glide(lr.room.amount, lr.target.amount), glide(lr.room.reverb.roomSize, lr.target.reverb.roomSize);
            glide(lr.room.reverb.damping, lr.target.reverb.damping), glide(lr.room.reverb.preDelayMs, lr.target.reverb.preDelayMs);
            lr.room.reverb.wet = lr.target.reverb.wet, lr.room.reverb.dry = lr.target.reverb.dry, lr.room.reverb.width = lr.target.reverb.width;
            mine = lr.room;
        }
        const float w = listeners.size() == 1 ? 1.0f : lr.energy + 1e-4f; // (no history yet: equal shares)
        environment.amount += mine.amount * w, environment.reverb.roomSize += mine.reverb.roomSize * w, environment.reverb.damping += mine.reverb.damping * w;
        environment.reverb.preDelayMs += mine.reverb.preDelayMs * w, environment.reverb.wet += mine.reverb.wet * w, environment.reverb.dry += mine.reverb.dry * w;
        environment.reverb.width += mine.reverb.width * w;
        weightSum += w;
    }
    m_roomAge = 0;
    if (weightSum > 0) {
        const float inv = 1.0f / weightSum;
        environment.amount *= inv, environment.reverb.roomSize *= inv, environment.reverb.damping *= inv, environment.reverb.preDelayMs *= inv;
        environment.reverb.wet *= inv, environment.reverb.dry *= inv, environment.reverb.width *= inv;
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
        const Listener* bestListener = nullptr;
        best.gain = 0;
        bool any = false;
        for (const Listener& l : listeners) {
            const Vec3 toSource = p - l.position;
            const float distance = toSource.Length();
            VoiceMix mix;
            mix.gain = l.gain * m_attenuation->Gain(distance, em);
            if (occlusion && em.occludable) {
                // walls: the energy their materials let through (Transmission), never below the leak round them,
                // and muffled (1 kHz fully blocked)
                const float o = std::clamp(occlusion->Occlusion(l.position, p), 0.0f, 1.0f);
                mix.gain *= std::max(1.0f - o, occlusionLeak);
                mix.lowPassHz = std::min(mix.lowPassHz, 20000.0f * std::pow(0.05f, o));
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
            if (!any || mix.gain > best.gain) { best = mix, any = true, bestListener = &l; }
        }
        if (bestListener) { m_rooms[std::min<std::size_t>(bestListener->player, m_rooms.size() - 1)].nextEnergy += best.gain * best.gain; }
        // early reflections (image sources off the acoustic scene) for the listener that hears it, every 0.1 s
        if (bestListener && earlyReflections && m_acoustics && em.occludable) {
            Reflections& r = m_reflections[e.Packed()];
            r.seen = m_frame, r.age += deltaTime;
            if (r.age >= 0.1f) {
                std::array<dsp::AcousticScene::Reflection, 4> found{};
                const std::size_t n = m_acoustics->EarlyReflections(bestListener->position, p, found, 32);
                const Vec3 right = bestListener->rotation.Rotate({1, 0, 0});
                r.count = std::uint8_t(n), r.age = 0;
                for (std::size_t i = 0; i < n; ++i) { r.taps[i] = {found[i].delay * 1000.0f, std::clamp(found[i].gain, 0.0f, 1.0f), std::clamp(Dot(found[i].direction, right), -1.0f, 1.0f) * 0.85f}; }
            }
            best.reflectionCount = r.count, best.reflections = r.taps;
        }
        if (!any) { best = VoiceMix{}; } // no listener: plain, unpanned
        m_mixer->SetVoiceMix(link.voice, best);
    });
    if ((m_frame & 255) == 0) { std::erase_if(m_reflections, [&](const auto& kv) { return m_frame - kv.second.seen > 600; }); } // (gone emitters)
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
