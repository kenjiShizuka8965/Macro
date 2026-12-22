// <audio> for UI documents (and the soundtrack of <video>): streams the file through IMediaCodecs::OpenAudio into a
// ring buffer that a live voice on the device plays. The main thread keeps about a quarter second decoded ahead, so
// the audio thread never decodes. Attributes: bus="music|sfx|ui|voice" (default music), loop, muted, volume.
#include "macro/audio/AudioModule.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/audio/RingBuffer.hpp"

namespace macro {
namespace {

class AudioEmbed final : public IEmbed {
public:
    AudioEmbed(std::unique_ptr<IAudioStream> stream, IAudioDevice* device, AudioBus bus)
        : m_stream(std::move(stream)), m_device(device), m_bus(bus) {
        m_inChannels = std::max(1, m_stream->Channels());
        m_channels = std::min(m_inChannels, 2);
        m_rate = std::max(1, m_stream->SampleRate());
        std::size_t want = std::size_t(m_rate) * std::size_t(m_channels) / 2, cap = 1; // (half a second of room)
        while (cap < want) { cap <<= 1; }
        m_ring = std::make_shared<AudioRingBuffer>(cap);
    }
    ~AudioEmbed() override { StopVoice(); }

    void Update(const EmbedRequest& req, EmbedFrame& out) override {
        if (req.seekTo >= 0) {
            const std::uint64_t frame = std::uint64_t(req.seekTo * double(m_rate));
            m_stream->Seek(frame), m_ring->Clear(), m_eof = false;
            m_written = frame;
        }
        const bool play = req.playing && req.active;
        if (play && !m_voice.IsValid() && !(m_eof && m_ring->Available() == 0)) {
            PlayParams p;
            p.bus = m_bus, p.volume = req.muted ? 0.0f : req.volume, p.pitch = std::max(0.01f, req.rate);
            m_voice = m_device->PlayStream(m_ring, m_channels, m_rate, p);
        }
        if (!play) { StopVoice(); }
        if (m_voice.IsValid()) { m_device->SetVoiceParams(m_voice, req.muted ? 0.0f : req.volume, 0.0f, std::max(0.01f, req.rate)); }
        if (play) { Fill(req.loop); }
        const std::uint64_t buffered = m_ring->Available() / std::size_t(m_channels);
        const double frames = double(m_written >= buffered ? m_written - buffered : 0);
        const std::uint64_t total = m_stream->Frames();
        out.duration = total > 0 ? double(total) / m_rate : -1;
        out.time = out.duration > 0 ? std::fmod(frames / m_rate, out.duration + 1e-9) : frames / m_rate;
        out.ended = m_eof && buffered == 0 && !req.loop;
        out.ready = true;
        out.clock = m_voice.IsValid() && buffered > 0; // (the device is consuming: a clock video can follow)
        if (out.ended) { StopVoice(); }
    }

private:
    void Fill(bool loop) {
        const std::size_t ahead = std::size_t(m_rate / 4) * std::size_t(m_channels); // (a quarter second)
        std::vector<float>& in = m_scratch;
        int guard = 0;
        while (m_ring->Available() < ahead && !m_eof && guard++ < 64) {
            const std::size_t room = (std::min(ahead, m_ring->Capacity()) - m_ring->Available()) / std::size_t(m_channels);
            const std::size_t frames = std::min<std::size_t>(room, 4096);
            if (frames == 0) { break; }
            in.resize(frames * std::size_t(m_inChannels));
            const std::size_t got = m_stream->Read(in.data(), frames);
            if (got == 0) {
                if (loop && m_stream->Seek(0)) { continue; }
                m_eof = true;
                break;
            }
            if (m_inChannels != m_channels) { // more than stereo: front left / right only
                for (std::size_t f = 0; f < got; ++f) { in[f * 2] = in[f * std::size_t(m_inChannels)], in[f * 2 + 1] = in[f * std::size_t(m_inChannels) + 1]; }
            }
            m_ring->Write(std::span<const float>(in.data(), got * std::size_t(m_channels)));
            m_written += got;
        }
    }
    void StopVoice() {
        if (m_voice.IsValid() && m_device) { m_device->Stop(m_voice); }
        m_voice = {};
    }
    std::unique_ptr<IAudioStream> m_stream;
    IAudioDevice* m_device;
    AudioBus m_bus;
    std::shared_ptr<AudioRingBuffer> m_ring;
    std::vector<float> m_scratch;
    VoiceHandle m_voice{};
    int m_inChannels = 1, m_channels = 1, m_rate = 48000;
    std::uint64_t m_written = 0;
    bool m_eof = false;
};

} // namespace

std::unique_ptr<IEmbed> AudioEmbedFactory::Create(const EmbedRequest& req) {
    const IMediaCodecs* codecs = m_services ? m_services->Get<IMediaCodecs>() : nullptr;
    if (!m_device || !m_files || !codecs || req.src.empty()) { return nullptr; }
    auto bytes = m_files->ReadBytes(Uri(req.src));
    if (!bytes) { return nullptr; }
    auto stream = codecs->OpenAudio(std::make_shared<const ByteBuffer>(std::move(*bytes)));
    if (!stream) { return nullptr; }
    const std::string_view busName = req.Attribute("bus");
    const AudioBus bus = busName == "sfx" || busName == "voice" ? AudioBus::Sfx : busName == "ui" ? AudioBus::Ui : AudioBus::Music;
    return std::make_unique<AudioEmbed>(std::move(stream), m_device, bus);
}

} // namespace macro
