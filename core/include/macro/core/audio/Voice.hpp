// Voice chat building blocks over any codec in IMediaCodecs (Opus): a sender (frames, voice activity, encode) and a
// receiver (per-speaker jitter buffers, a bounded pool of decoders, loss recovery). Transport-free: the game moves
// the packets (unreliable channel) and plays each speaker's output (spatialised, mixed).
//
//   VoiceSender tx(codecs, desc);  tx.Push(micSamples);  while (auto p = tx.Next()) send(p->bytes, p->seq, p->timestamp);
//   VoiceReceiver rx(codecs, desc, /*decoders*/ 128);
//   on a packet:  rx.OnPacket(speaker, seq, timestamp, bytes, nowMs);
//   each frame:   rx.Update(nowMs);  for (auto s : rx.Speakers()) rx.Read(s, out) -> into that speaker's audio stream
//
// Decoders keep per-stream state (prediction, concealment), so every *active* speaker needs its own; the pool holds
// at most `maxDecoders` (each ~20-30 KB for Opus) and lends one to a speaker on its first packet, takes it back
// after `idleMs` of silence, and when all are lent reuses the one of a speaker who went quiet longest ago (reset
// first) - never one of someone talking now: a speaker beyond the limit is not heard until a decoder frees up. Decoding runs only
// for speakers actually talking (the sender gates silence), so 128 decoders mean 128 simultaneous talkers at most.
// Jitter buffer: packets are played out in sequence after a delay that adapts to the measured jitter (2 frames
// minimum); a missing packet is rebuilt from the next one's in-band recovery data (FEC) when it is already here,
// else concealed by the decoder; a speaker who stops (or whose packets stop) fades out after a few frames.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

struct VoicePacket {
    std::uint16_t seq = 0;          ///< +1 per frame sent
    std::uint32_t timestamp = 0;    ///< in samples (frames skipped in silence advance it too)
    std::vector<std::byte> bytes;
};

class VoiceSender {
public:
    VoiceSender(const IMediaCodecs& codecs, VoiceCodecDesc desc, std::string codec = "opus");
    bool Ok() const { return m_encoder != nullptr; }
    void Push(std::span<const float> samples);  ///< microphone samples (desc.channels interleaved, desc.sampleRate)
    std::optional<VoicePacket> Next();          ///< the next encoded frame (silence: skipped unless push-to-talk)
    bool pushToTalk = false;                    ///< send everything (true) or only frames with voice (false)
    float vadThresholdDb = -45;                 ///< frame energy that counts as voice (with a 300 ms hang-over)
    bool Talking() const { return m_hang > 0; }
    int FrameSamples() const { return m_frame; }

private:
    std::unique_ptr<IVoiceEncoder> m_encoder;
    VoiceCodecDesc m_desc;
    int m_frame = 0, m_hang = 0;
    std::deque<float> m_pending;
    std::uint16_t m_seq = 0;
    std::uint32_t m_timestamp = 0;
};

class VoiceReceiver {
public:
    struct Stats { int decodersInUse = 0, decodersTotal = 0, speakers = 0; std::uint64_t decoded = 0, concealed = 0, recovered = 0, late = 0, stolen = 0, unheard = 0; };
    VoiceReceiver(const IMediaCodecs& codecs, VoiceCodecDesc desc, int maxDecoders = 128, double idleMs = 2000, std::string codec = "opus");
    void OnPacket(std::uint32_t speaker, std::uint16_t seq, std::uint32_t timestamp, std::span<const std::byte> bytes, double nowMs);
    /// Plays out due frames (call often: each frame decodes as its time comes).
    void Update(double nowMs);
    /// Speakers with audio to read (talking now, or fading out).
    std::vector<std::uint32_t> Speakers() const;
    /// Takes up to out.size() samples of `speaker`'s decoded audio.
    std::size_t Read(std::uint32_t speaker, std::span<float> out);
    void Forget(std::uint32_t speaker); ///< (left the room)
    const Stats& GetStats() const { return m_stats; }
    double JitterMs(std::uint32_t speaker) const;

private:
    struct Speaker {
        std::map<std::uint16_t, std::vector<std::byte>> buffer; ///< packets waiting, by seq (wrap-aware compare)
        std::uint16_t nextSeq = 0;
        bool playing = false, started = false;
        double playAt = 0, lastPacketAt = 0, lastArrival = 0, jitter = 0, transitAvg = 0;
        int missing = 0;           ///< consecutive frames with nothing (stops playout after a few)
        int decoder = -1;          ///< index into the pool
        std::deque<float> out;     ///< decoded, waiting to be read
    };
    int Lend(std::uint32_t speaker, double nowMs);
    void PlayFrame(std::uint32_t id, Speaker& s);
    std::vector<std::unique_ptr<IVoiceDecoder>> m_pool;
    std::vector<std::int64_t> m_owner;          ///< pool index -> speaker (-1 free)
    std::map<std::uint32_t, Speaker> m_speakers;
    const IMediaCodecs& m_codecs;
    VoiceCodecDesc m_desc;
    std::string m_codec;
    int m_maxDecoders, m_frame;
    double m_idleMs, m_frameMs;
    std::vector<float> m_scratch;
    Stats m_stats;
};

/// Places a mono voice in stereo by where its speaker stands relative to the listener on a 2D plane (voice chat
/// rooms, top-down games): equal-power panning by the sideways offset, a softened inverse-square distance gain
/// (no blow-up close by), and a one-pole low-pass that takes the highs off far voices. One per speaker (it keeps
/// the filter's state between calls).
struct VoicePan2D {
    float panMetres = 4.0f;  ///< sideways offset that pans fully (to maxPan)
    float maxPan = 0.85f;    ///< some always reaches the far ear
    float rolloff = 0.15f;   ///< gain = 1 / (1 + rolloff * d^2)
    float filterState = 0.0f;
    /// Appends interleaved L, R for `mono` (48 kHz) to `stereo`. dx: + = to the listener's right; metres.
    void Process(std::span<const float> mono, float dx, float dy, std::vector<float>& stereo, float sampleRate = 48000.0f);
};

} // namespace macro
