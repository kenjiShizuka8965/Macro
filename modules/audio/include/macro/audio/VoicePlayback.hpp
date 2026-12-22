// Plays live voices (voice chat speakers, one id each) through the audio module: each id gets its own ring buffer,
// IAudioStreams stream and an entity with an AudioEmitter, made on its first samples. Feed it already-placed stereo
// (dsp::Panner2D, net::ChatRoom::ReadAudio) or mono, every frame.
//
//   VoicePlayback voices(*streams, world, 2);
//   for (auto s : room.Speakers()) { n = room.ReadAudio(s, buf); voices.Feed(s, {buf.data(), n}); }
//   on leave: voices.Remove(id);
#pragma once
#include <map>
#include <memory>
#include <span>
#include "macro/audio/AudioComponents.hpp"
#include "macro/core/audio/RingBuffer.hpp"

namespace macro {

class VoicePlayback {
public:
    VoicePlayback(IAudioStreams& streams, World& world, int channels = 2, int sampleRate = 48000)
        : m_streams(streams), m_world(world), m_channels(channels), m_rate(sampleRate) {}
    ~VoicePlayback() { while (!m_voices.empty()) { Remove(m_voices.begin()->first); } }
    VoicePlayback(const VoicePlayback&) = delete;
    VoicePlayback& operator=(const VoicePlayback&) = delete;

    /// Queues samples (interleaved, `channels` per frame) for `id`; returns how many fitted (about 1 s is kept).
    std::size_t Feed(std::uint32_t id, std::span<const float> samples) {
        Voice& v = m_voices[id];
        if (!v.ring) {
            v.ring = std::make_shared<AudioRingBuffer>(std::size_t(m_rate * m_channels));
            v.stream = m_streams.Create(v.ring, m_channels, m_rate);
            v.entity = m_world.Create();
            AudioEmitter e;
            e.stream = v.stream, e.playing = true;
            m_world.Add<AudioEmitter>(v.entity, e);
        }
        return v.ring->Write(samples);
    }
    /// Per-person volume (0..1+; applied by the audio module to that voice).
    void SetVolume(std::uint32_t id, float volume) {
        if (const auto it = m_voices.find(id); it != m_voices.end()) {
            if (AudioEmitter* e = m_world.Get<AudioEmitter>(it->second.entity)) { e->volume = volume; }
        }
    }
    void Remove(std::uint32_t id) {
        const auto it = m_voices.find(id);
        if (it == m_voices.end()) { return; }
        m_world.Destroy(it->second.entity); // (the audio module stops voices whose entity is gone)
        m_streams.Destroy(it->second.stream);
        m_voices.erase(it);
    }
    std::size_t Count() const noexcept { return m_voices.size(); }

private:
    struct Voice { std::shared_ptr<AudioRingBuffer> ring; std::uint32_t stream = 0; Entity entity{}; };
    IAudioStreams& m_streams;
    World& m_world;
    int m_channels, m_rate;
    std::map<std::uint32_t, Voice> m_voices;
};

} // namespace macro
