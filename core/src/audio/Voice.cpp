#include "macro/core/audio/Voice.hpp"
#include <algorithm>
#include <cmath>

namespace macro {
namespace {
bool SeqBefore(std::uint16_t a, std::uint16_t b) { return std::int16_t(a - b) < 0; } // (wraps at 65536)
}

// ------------------------------------------------------------------------------------------------- sender
VoiceSender::VoiceSender(const IMediaCodecs& codecs, VoiceCodecDesc desc, std::string codec) : m_desc(desc) {
    m_encoder = codecs.CreateVoiceEncoder(codec, desc);
    m_frame = desc.sampleRate * desc.frameMs / 1000;
}

void VoiceSender::Push(std::span<const float> samples) { m_pending.insert(m_pending.end(), samples.begin(), samples.end()); }

std::optional<VoicePacket> VoiceSender::Next() {
    const std::size_t need = std::size_t(m_frame * m_desc.channels);
    std::vector<float> frame(need);
    std::vector<std::byte> out(1500);
    while (m_encoder && m_pending.size() >= need) {
        std::copy_n(m_pending.begin(), need, frame.begin());
        m_pending.erase(m_pending.begin(), m_pending.begin() + std::ptrdiff_t(need));
        double energy = 0;
        for (float x : frame) { energy += double(x) * x; }
        const double db = 10 * std::log10(energy / double(need) + 1e-12);
        if (db > vadThresholdDb) { m_hang = std::max(1, 300 / m_desc.frameMs); } else if (m_hang > 0) { --m_hang; }
        const std::uint32_t ts = m_timestamp;
        m_timestamp += std::uint32_t(m_frame);
        if (!pushToTalk && m_hang == 0) { continue; } // (silence: nothing sent; the timestamp still moves)
        const int n = m_encoder->Encode(frame.data(), out);
        if (n <= 0) { continue; }
        out.resize(std::size_t(n));
        return VoicePacket{m_seq++, ts, std::move(out)};
    }
    return std::nullopt;
}

// ------------------------------------------------------------------------------------------------- receiver
VoiceReceiver::VoiceReceiver(const IMediaCodecs& codecs, VoiceCodecDesc desc, int maxDecoders, double idleMs, std::string codec)
    : m_codecs(codecs), m_desc(desc), m_codec(std::move(codec)), m_maxDecoders(std::max(1, maxDecoders)), m_frame(desc.sampleRate * desc.frameMs / 1000),
      m_idleMs(idleMs), m_frameMs(desc.frameMs) {
    m_scratch.resize(std::size_t(m_frame * desc.channels * 6)); // (room for up to 120 ms per packet)
}

int VoiceReceiver::Lend(std::uint32_t speaker, double nowMs) {
    for (std::size_t i = 0; i < m_owner.size(); ++i) { if (m_owner[i] < 0) { m_owner[i] = speaker, m_pool[i]->Reset(); return int(i); } }
    if (int(m_pool.size()) < m_maxDecoders) {
        auto d = m_codecs.CreateVoiceDecoder(m_codec, m_desc);
        if (!d) { return -1; }
        m_pool.push_back(std::move(d)), m_owner.push_back(speaker);
        return int(m_pool.size()) - 1;
    }
    // all lent: take the one whose speaker has been quiet longest - but only if it really went quiet (a few frames
    // without packets); never from someone talking now. Otherwise this speaker is not heard until a decoder frees up.
    std::int64_t victim = -1;
    double oldest = nowMs - 3 * m_frameMs;
    for (const auto& [id, s] : m_speakers) { if (s.decoder >= 0 && id != speaker && s.lastPacketAt < oldest) { oldest = s.lastPacketAt, victim = id; } }
    if (victim < 0) { ++m_stats.unheard; return -1; }
    Speaker& v = m_speakers[std::uint32_t(victim)];
    const int index = v.decoder;
    v.decoder = -1, v.playing = false, v.buffer.clear();
    m_owner[std::size_t(index)] = speaker, m_pool[std::size_t(index)]->Reset();
    ++m_stats.stolen;
    return index;
}

void VoiceReceiver::OnPacket(std::uint32_t speaker, std::uint16_t seq, std::uint32_t timestamp, std::span<const std::byte> bytes, double nowMs) {
    (void)timestamp;
    Speaker& s = m_speakers[speaker];
    // jitter (RFC 3550 style): how irregularly packets arrive compared with their frame spacing
    if (s.lastArrival > 0) {
        const double d = std::fabs((nowMs - s.lastArrival) - m_frameMs);
        s.jitter += (d - s.jitter) / 16;
    }
    s.lastArrival = nowMs, s.lastPacketAt = nowMs;
    if (s.playing && SeqBefore(seq, s.nextSeq)) { ++m_stats.late; return; } // (its time has passed)
    if (s.buffer.size() > 50) { return; }
    s.buffer[seq] = std::vector<std::byte>(bytes.begin(), bytes.end());
    if (!s.playing) { // (re)start: wait for the jitter buffer's delay, then play from the oldest packet
        if (s.decoder < 0) { s.decoder = Lend(speaker, nowMs); }
        if (s.decoder < 0) { s.buffer.clear(); return; } // (no decoder free: not heard for now)
        s.playing = true, s.missing = 0;
        std::uint16_t first = seq;
        for (const auto& [q, b] : s.buffer) { if (SeqBefore(q, first)) { first = q; } }
        s.nextSeq = first;
        s.playAt = nowMs + std::max(2.0 * m_frameMs, 2.5 * s.jitter + m_frameMs);
    }
}

void VoiceReceiver::PlayFrame(std::uint32_t id, Speaker& s) {
    (void)id;
    IVoiceDecoder& dec = *m_pool[std::size_t(s.decoder)];
    int n = 0;
    const auto it = s.buffer.find(s.nextSeq);
    if (it != s.buffer.end()) {
        n = dec.Decode(it->second, m_scratch.data(), int(m_scratch.size()) / m_desc.channels);
        s.buffer.erase(it), s.missing = 0, ++m_stats.decoded;
    } else if (const auto next = s.buffer.find(std::uint16_t(s.nextSeq + 1)); next != s.buffer.end()) {
        n = dec.Decode(next->second, m_scratch.data(), m_frame, true), ++s.missing, ++m_stats.recovered; // (rebuilt from the next packet's FEC)
    } else {
        n = dec.Decode({}, m_scratch.data(), m_frame), ++s.missing, ++m_stats.concealed; // (concealed)
    }
    ++s.nextSeq;
    if (n > 0) {
        // fading out over a run of missing frames (a speaker who stopped): concealment would otherwise drone on
        const float gain = s.missing <= 2 ? 1.0f : std::max(0.0f, 1.0f - float(s.missing - 2) / 3.0f);
        for (int i = 0; i < n * m_desc.channels; ++i) { s.out.push_back(m_scratch[std::size_t(i)] * gain); }
    }
}

void VoiceReceiver::Update(double nowMs) {
    for (auto& [id, s] : m_speakers) {
        while (s.playing && nowMs >= s.playAt) {
            PlayFrame(id, s);
            s.playAt += m_frameMs;
            if (s.missing >= 5 && s.buffer.empty()) { s.playing = false; } // (stopped talking: wait for the next packet)
            if (s.out.size() > std::size_t(m_frame * m_desc.channels * 10)) { // (nobody reads: keep 200 ms at most)
                s.out.erase(s.out.begin(), s.out.begin() + std::ptrdiff_t(s.out.size() - std::size_t(m_frame * m_desc.channels * 10)));
            }
        }
        if (!s.playing && s.decoder >= 0 && nowMs - s.lastPacketAt > m_idleMs) { // quiet for a while: the decoder goes back
            m_owner[std::size_t(s.decoder)] = -1, s.decoder = -1;
        }
    }
    m_stats.decodersTotal = int(m_pool.size());
    m_stats.decodersInUse = int(std::count_if(m_owner.begin(), m_owner.end(), [](std::int64_t o) { return o >= 0; }));
    m_stats.speakers = int(m_speakers.size());
}

std::vector<std::uint32_t> VoiceReceiver::Speakers() const {
    std::vector<std::uint32_t> out;
    for (const auto& [id, s] : m_speakers) { if (s.playing || !s.out.empty()) { out.push_back(id); } }
    return out;
}

std::size_t VoiceReceiver::Read(std::uint32_t speaker, std::span<float> out) {
    const auto it = m_speakers.find(speaker);
    if (it == m_speakers.end()) { return 0; }
    const std::size_t n = std::min(out.size(), it->second.out.size());
    std::copy_n(it->second.out.begin(), n, out.begin());
    it->second.out.erase(it->second.out.begin(), it->second.out.begin() + std::ptrdiff_t(n));
    return n;
}

void VoiceReceiver::Forget(std::uint32_t speaker) {
    const auto it = m_speakers.find(speaker);
    if (it == m_speakers.end()) { return; }
    if (it->second.decoder >= 0) { m_owner[std::size_t(it->second.decoder)] = -1; }
    m_speakers.erase(it);
}

double VoiceReceiver::JitterMs(std::uint32_t speaker) const {
    const auto it = m_speakers.find(speaker);
    return it == m_speakers.end() ? 0 : it->second.jitter;
}

void VoicePan2D::Process(std::span<const float> mono, float dx, float dy, std::vector<float>& stereo, float sampleRate) {
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float pan = std::clamp(dx / panMetres, -maxPan, maxPan);
    const float angle = (pan + 1.0f) * 0.78539816f;                               // equal power: cos / sin over 0..pi/2
    const float gain = 1.0f / (1.0f + rolloff * dist * dist);
    const float cutoff = std::max(1500.0f, 16000.0f / (1.0f + 0.5f * dist));      // 16 kHz close by, 1.5 kHz far away
    const float a = 1.0f - std::exp(-2.0f * 3.14159265f * cutoff / sampleRate);
    const float l = std::cos(angle) * gain, r = std::sin(angle) * gain;
    stereo.reserve(stereo.size() + mono.size() * 2);
    for (const float x : mono) {
        filterState += a * (x - filterState);
        stereo.push_back(filterState * l), stereo.push_back(filterState * r);
    }
}

} // namespace macro
