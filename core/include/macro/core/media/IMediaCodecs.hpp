#pragma once
// Media encoding / decoding as one shared service (the media module provides it; render, models, tools use it), so
// codec libraries live in one place and can be swapped: the system's codecs first, built-in ones (stb, miniaudio's
// decoders) as the fallback.
//
//   IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>();
//   if (auto image = codecs->DecodeImage(bytes)) { ...image->width, image->rgba... }
//   ByteBuffer png = codecs->EncodeImage(image, "png");
#include <cstdint>
#include <memory>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/render/RenderTypes.hpp"

#include "macro/core/FileSystem.hpp" // ByteBuffer

namespace macro {

/// 8-bit RGBA pixels, rows top to bottom.
struct ImageRgba8 {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

/// A block-compressed texture with its whole mip chain: BC7 blocks (4 words each) of level 0, then each smaller level
/// down to 1x1 (gfx::CompressedWords words in all) - what Format::BC7 textures upload as they are.
struct ImageBc7 {
    int width = 0, height = 0;
    std::vector<std::uint32_t> words;
};

/// Linear RGBA float pixels (HDR), rows top to bottom.
struct ImageRgbaF {
    int width = 0, height = 0;
    std::vector<float> rgba;
};

/// An animated image (GIF, APNG, animated WebP): every frame already composited onto the whole canvas (disposal and
/// blending done), so a player only swaps whole frames.
struct ImageAnimation {
    int width = 0, height = 0;
    struct Frame {
        std::vector<std::uint8_t> rgba; ///< width * height * 4
        int durationMs = 100;
    };
    std::vector<Frame> frames;
    int loops = 0; ///< times to play, 0 = forever
    int TotalMs() const { int t = 0; for (const Frame& f : frames) { t += f.durationMs; } return t; }
    /// The frame shown `ms` after the start (looping as `loops` says; the last frame stays once they are done).
    std::size_t FrameAt(double ms) const {
        const int total = TotalMs();
        if (frames.size() < 2 || total <= 0) { return 0; }
        if (loops > 0 && ms >= double(total) * loops) { return frames.size() - 1; }
        double t = ms - double(total) * double(static_cast<long long>(ms / total));
        for (std::size_t i = 0; i < frames.size(); ++i) { if (t < frames[i].durationMs) { return i; } t -= frames[i].durationMs; }
        return frames.size() - 1;
    }
};

/// Decoded audio: float samples, interleaved by channel, at the file's own rate.
struct AudioPcm {
    int sampleRate = 0, channels = 0;
    std::vector<float> samples;
    std::size_t Frames() const { return channels > 0 ? samples.size() / std::size_t(channels) : 0; }
};

/// Audio decoded as it is read (music): float samples, interleaved, at the file's own rate. Not thread-safe: one
/// reader (the audio thread) at a time.
class IAudioStream {
public:
    virtual ~IAudioStream() = default;
    virtual int SampleRate() const = 0;
    virtual int Channels() const = 0;
    /// Length in frames; 0 when unknown (some MP3s).
    virtual std::uint64_t Frames() const = 0;
    /// Up to `frames` frames into `out` (frames x channels floats). Returns the frames read; 0 = the end.
    virtual std::size_t Read(float* out, std::size_t frames) = 0;
    /// To a frame (0 = the start: looping). False when the stream cannot seek there.
    virtual bool Seek(std::uint64_t frame) = 0;
};

/// A decoded video frame on the CPU (straight RGBA8; colour matrix and range already applied). The zero-copy GPU
/// path (NV12 / P010 planes sampled by gfx) comes later behind the same stream (docs/research/HardwareVideo.md).
struct VideoFrame {
    int width = 0, height = 0;
    std::int64_t ptsUs = 0;           ///< presentation time
    PixelFormat format = PixelFormat::RGBA8; ///< RGBA8, or NV12 as decoded (8-bit 4:2:0: no CPU colour conversion)
    bool bt709 = true, fullRange = false;    ///< NV12 colour (matrix, levels)
    std::vector<std::uint8_t> pixels; ///< RGBA8 rows, or NV12 (RenderTypes.hpp: luma plane then Cb Cr pairs)
};

/// A video track decoded as it is read, frames in presentation order. Not thread-safe: one reader at a time.
class IVideoStream {
public:
    virtual ~IVideoStream() = default;
    virtual int Width() const = 0;
    virtual int Height() const = 0;
    virtual std::int64_t DurationUs() const = 0;
    virtual std::string Codec() const = 0;      ///< "h264", "hevc", "av1", "vp9"
    virtual std::string Decoder() const = 0;    ///< who decodes it ("ffmpeg (system)", "VideoToolbox", "Media Foundation"...)
    /// The next frame; false at the end (or on an error: Error()).
    virtual bool Next(VideoFrame& out) = 0;
    /// To the sync frame at or before `us`; Next() then continues from there.
    virtual bool Seek(std::int64_t us) = 0;
    virtual std::string Error() const { return {}; }
};

/// Real-time voice (and low-latency music) codecs work on packets, not files: voice chat, radios, streamed music.
/// Each stream needs its own encoder / decoder - they keep state between packets (prediction, loss concealment) -
/// so a game keeps one decoder per active remote speaker (core/audio/VoicePool.hpp manages a bounded set).
struct VoiceCodecDesc {
    int sampleRate = 48000;    ///< 8000, 12000, 16000, 24000 or 48000 (Opus)
    int channels = 1;
    int frameMs = 20;          ///< 10, 20, 40 or 60 (Opus also 2.5 / 5): smaller = less latency, more overhead
    int bitrate = 24000;       ///< bits per second (Opus voice: 12k-32k is typical)
    bool music = false;        ///< tuned for music rather than speech
    bool dtx = false;          ///< silence: tiny packets (or none) while nobody talks
    int expectedLossPercent = 5; ///< adds in-band recovery data for the previous frame (FEC) when > 0
};

class IVoiceEncoder {
public:
    virtual ~IVoiceEncoder() = default;
    /// One frame (desc.sampleRate * frameMs / 1000 samples per channel, interleaved) -> a packet; returns its size
    /// (0: nothing worth sending, e.g. silence with dtx; < 0: error).
    virtual int Encode(const float* pcm, std::span<std::byte> out) = 0;
    virtual void SetBitrate(int bitsPerSecond) = 0;
    virtual void SetExpectedLoss(int percent) = 0;
    virtual int FrameSamples() const = 0;
};

class IVoiceDecoder {
public:
    virtual ~IVoiceDecoder() = default;
    /// A packet -> samples per channel written to `pcm` (interleaved; room for `maxFrames`). An empty packet means
    /// it was lost: the decoder conceals the gap. With `fromNext`, `packet` is the packet *after* the lost one and the
    /// lost frame is rebuilt from its recovery data (FEC) when the encoder put some in.
    virtual int Decode(std::span<const std::byte> packet, float* pcm, int maxFrames, bool fromNext = false) = 0;
    virtual void Reset() = 0; ///< forget the stream (a decoder reused for another speaker)
};

class IMediaCodecs {
public:
    virtual ~IMediaCodecs() = default;
    /// File extensions DecodeImage understands (lower case, no dot): "png", "jpg", ...
    virtual std::vector<std::string> ImageFormats() const = 0;
    /// Any supported image file -> RGBA8. nullopt (and `error`) for corrupt, unsupported or oversized (> 16384 px) files.
    virtual std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error = nullptr) const = 0;
    /// An animated image -> its frames (a still image gives one frame). nullopt (and `error`) when the file cannot be
    /// read or the frames would take more than `maxBytes` of memory. Default: the still image as one frame.
    /// HDR decode to linear floats: Radiance .hdr (and whatever HDR formats the platform reads) keep their range;
    /// other pictures are decoded as usual and made linear from sRGB.
    virtual std::optional<ImageRgbaF> DecodeImageHdr(std::span<const std::byte> file, std::string* error = nullptr) const {
        auto image = DecodeImage(file, error);
        if (!image) { return std::nullopt; }
        float table[256];
        for (int i = 0; i < 256; ++i) { const float c = float(i) / 255.0f; table[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
        ImageRgbaF out{image->width, image->height, std::vector<float>(image->rgba.size())};
        for (std::size_t i = 0; i < out.rgba.size(); ++i) { out.rgba[i] = i % 4 == 3 ? float(image->rgba[i]) / 255.0f : table[image->rgba[i]]; }
        return out;
    }
    virtual std::optional<ImageAnimation> DecodeAnimation(std::span<const std::byte> file, std::string* error = nullptr, std::size_t maxBytes = 256u << 20) const {
        (void)maxBytes;
        auto still = DecodeImage(file, error);
        if (!still) { return std::nullopt; }
        ImageAnimation a;
        a.width = still->width, a.height = still->height;
        a.frames.push_back({std::move(still->rgba), 0});
        return a;
    }
    /// RGBA8 -> a file in `format` ("png"). Empty on failure.
    virtual ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const = 0;
    /// Unpacks `data` stored as `container`: "gzip", "zlib" or "deflate" (raw). nullopt (and `error`) when corrupt,
    /// unsupported, or the result would exceed `maxSize` bytes. Default: unsupported.
    virtual std::optional<ByteBuffer> Decompress(std::span<const std::byte> data, std::string_view container, std::size_t maxSize,
                                                 std::string* error = nullptr) const {
        (void)data, (void)container, (void)maxSize;
        if (error) { *error = "this media backend cannot decompress"; }
        return std::nullopt;
    }
    /// File extensions DecodeAudio understands: "wav", "flac", "mp3", ...
    virtual std::vector<std::string> AudioFormats() const { return {}; }
    /// A whole audio file -> PCM (sound effects; music streams). nullopt (and `error`) when corrupt or unsupported, or
    /// longer than `maxSeconds`. Default: unsupported.
    virtual std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error = nullptr, double maxSeconds = 600.0) const {
        (void)file, (void)maxSeconds;
        if (error) { *error = "this media backend cannot decode audio"; }
        return std::nullopt;
    }
    /// An audio file decoded as it is read (music). The stream keeps `file` alive. Null (and `error`) when the file is
    /// not one this backend reads. Default: unsupported.
    virtual std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error = nullptr) const {
        (void)file;
        if (error) { *error = "this media backend cannot stream audio"; }
        return nullptr;
    }
    /// Voice / real-time codecs available ("opus"). Default: none.
    virtual std::vector<std::string> VoiceCodecs() const { return {}; }
    virtual std::unique_ptr<IVoiceEncoder> CreateVoiceEncoder(std::string_view codec, const VoiceCodecDesc& desc) const { (void)codec, (void)desc; return nullptr; }
    virtual std::unique_ptr<IVoiceDecoder> CreateVoiceDecoder(std::string_view codec, const VoiceCodecDesc& desc) const { (void)codec, (void)desc; return nullptr; }
    /// The first video track of a file (MP4 / MOV; WebM later). The stream keeps `file` alive. Default: unsupported.
    virtual std::unique_ptr<IVideoStream> OpenVideo(std::shared_ptr<const ByteBuffer> file, std::string* error = nullptr) const {
        (void)file;
        if (error) { *error = "this media backend cannot decode video"; }
        return nullptr;
    }
    /// A decode that finishes later (IMediaCodecs::StartDecodeAnimation): poll Done() once a frame, then Take().
    class AsyncImageDecode {
    public:
        virtual ~AsyncImageDecode() = default;
        virtual bool Done() const = 0;
        /// The frames (a still image: one), or nullopt and `error`. Call once, after Done().
        virtual std::optional<ImageAnimation> Take(std::string* error = nullptr) = 0;
    };
    /// Starts decoding `file` without blocking, for backends that can only decode asynchronously (the browser's
    /// ImageDecoder: WebP / AVIF on the web). Null: this backend decodes synchronously (DecodeAnimation, on a job).
    virtual std::unique_ptr<AsyncImageDecode> StartDecodeAnimation(std::span<const std::byte> file, std::size_t maxBytes = 256u << 20) const {
        (void)file, (void)maxBytes;
        return nullptr;
    }
    /// A GPU-compressed texture file (KTX2 / Basis Universal) transcoded straight to BC7 with every mip level, for
    /// devices that sample BC7 (IRenderDevice::SupportsBC7): no RGBA8 step, a quarter of the memory. nullopt for
    /// other files (decode those with DecodeImage) or where this backend cannot. Default: nullopt.
    virtual std::optional<ImageBc7> DecodeImageBc7(std::span<const std::byte> file, std::string* error = nullptr) const {
        (void)file;
        if (error) { *error = "no BC7 transcoding here"; }
        return std::nullopt;
    }
};

} // namespace macro
