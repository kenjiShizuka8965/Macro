// Opus (vendor/opus, BSD-3-Clause) behind IMediaCodecs' voice interface: the standard codec for voice chat (and
// low-latency music) - 6-510 kbit/s, 2.5-60 ms frames, in-band recovery (FEC) and loss concealment. Built when the
// build option -Dopus is on (default). Each encoder / decoder is one Opus state (~20-30 KB): one per stream.
#include <cstring>
#include <memory>
#include "OggOpus.hpp"
#include "PlatformCodecs.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "opus.h"

namespace macro {
namespace {

bool ValidRate(int r) { return r == 8000 || r == 12000 || r == 16000 || r == 24000 || r == 48000; }

class OpusVoiceEncoder final : public IVoiceEncoder {
public:
    explicit OpusVoiceEncoder(OpusEncoder* e, const VoiceCodecDesc& d) : m_enc(e), m_channels(d.channels), m_frame(d.sampleRate * d.frameMs / 1000) {}
    ~OpusVoiceEncoder() override { opus_encoder_destroy(m_enc); }
    int Encode(const float* pcm, std::span<std::byte> out) override {
        const int n = opus_encode_float(m_enc, pcm, m_frame, reinterpret_cast<unsigned char*>(out.data()), opus_int32(out.size()));
        return n <= 2 && n >= 0 ? 0 : n; // (DTX: 1-2 byte packets mean "silence", not worth sending)
    }
    void SetBitrate(int bps) override { opus_encoder_ctl(m_enc, OPUS_SET_BITRATE(bps)); }
    void SetExpectedLoss(int percent) override {
        opus_encoder_ctl(m_enc, OPUS_SET_PACKET_LOSS_PERC(percent));
        opus_encoder_ctl(m_enc, OPUS_SET_INBAND_FEC(percent > 0 ? 1 : 0));
    }
    int FrameSamples() const override { return m_frame; }

private:
    OpusEncoder* m_enc;
    int m_channels, m_frame;
};

class OpusVoiceDecoder final : public IVoiceDecoder {
public:
    explicit OpusVoiceDecoder(OpusDecoder* d, const VoiceCodecDesc& desc) : m_dec(d), m_frame(desc.sampleRate * desc.frameMs / 1000) {}
    ~OpusVoiceDecoder() override { opus_decoder_destroy(m_dec); }
    int Decode(std::span<const std::byte> packet, float* pcm, int maxFrames, bool fromNext) override {
        if (packet.empty()) { return opus_decode_float(m_dec, nullptr, 0, pcm, std::min(maxFrames, m_frame), 0); } // (lost: conceal)
        // (FEC: decode exactly one frame's worth from the next packet's recovery data)
        return opus_decode_float(m_dec, reinterpret_cast<const unsigned char*>(packet.data()), opus_int32(packet.size()), pcm,
                                 fromNext ? std::min(maxFrames, m_frame) : maxFrames, fromNext ? 1 : 0);
    }
    void Reset() override { opus_decoder_ctl(m_dec, OPUS_RESET_STATE); }

private:
    OpusDecoder* m_dec;
    int m_frame;
};

class OpusCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {}; }
    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte>, std::string* error) const override {
        if (error) { *error = "opus: no images"; }
        return std::nullopt;
    }
    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }
    /// Ogg Opus files (music, voice lines) with the vendored decoder: every platform, the web included.
    std::vector<std::string> AudioFormats() const override { return {"ogg", "opus"}; }
    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        OpusFunctions f;
        f.create = [](std::int32_t rate, int channels, int* err) -> void* { return opus_decoder_create(rate, channels, err); };
        f.destroy = [](void* d) { opus_decoder_destroy(static_cast<OpusDecoder*>(d)); };
        f.decode = [](void* d, const std::uint8_t* data, std::int32_t size, float* pcm, int frames, int fec) {
            return opus_decode_float(static_cast<OpusDecoder*>(d), data, size, pcm, frames, fec);
        };
        return DecodeOggOpus(file, error, maxSeconds, f);
    }
    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        if (!file) { return nullptr; }
        auto pcm = DecodeAudio(*file, error, 1800.0); // (decoded whole: Opus music is small next to its PCM)
        return pcm ? MakePcmStream(std::move(*pcm)) : nullptr;
    }
    std::vector<std::string> VoiceCodecs() const override { return {"opus"}; }
    std::unique_ptr<IVoiceEncoder> CreateVoiceEncoder(std::string_view codec, const VoiceCodecDesc& d) const override {
        if (codec != "opus" || !ValidRate(d.sampleRate) || d.channels < 1 || d.channels > 2) { return nullptr; }
        int err = 0;
        OpusEncoder* e = opus_encoder_create(d.sampleRate, d.channels, d.music ? OPUS_APPLICATION_AUDIO : OPUS_APPLICATION_VOIP, &err);
        if (!e || err != OPUS_OK) { return nullptr; }
        opus_encoder_ctl(e, OPUS_SET_BITRATE(d.bitrate));
        opus_encoder_ctl(e, OPUS_SET_DTX(d.dtx ? 1 : 0));
        opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5)); // (half of the maximum: voice quality barely changes, the CPU cost halves)
        opus_encoder_ctl(e, OPUS_SET_SIGNAL(d.music ? OPUS_SIGNAL_MUSIC : OPUS_SIGNAL_VOICE));
        auto enc = std::make_unique<OpusVoiceEncoder>(e, d);
        enc->SetExpectedLoss(d.expectedLossPercent);
        return enc;
    }
    std::unique_ptr<IVoiceDecoder> CreateVoiceDecoder(std::string_view codec, const VoiceCodecDesc& d) const override {
        if (codec != "opus" || !ValidRate(d.sampleRate) || d.channels < 1 || d.channels > 2) { return nullptr; }
        int err = 0;
        OpusDecoder* dec = opus_decoder_create(d.sampleRate, d.channels, &err);
        if (!dec || err != OPUS_OK) { return nullptr; }
        return std::make_unique<OpusVoiceDecoder>(dec, d);
    }
};

} // namespace

std::unique_ptr<IMediaCodecs> CreateOpusCodecs() { return std::make_unique<OpusCodecs>(); }

} // namespace macro
