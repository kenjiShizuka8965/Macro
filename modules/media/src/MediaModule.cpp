#include "macro/media/MediaModule.hpp"

#include "macro/core/Services.hpp"
#include "macro/core/Settings.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "PlatformCodecs.hpp"
#include "miniaudio.h"     // decoders only (the library is built once, in the audio module's vendor lib)
#include "stb_image.h"     // declarations only: the implementation is stb_media_impl.c
#include "stb_image_write.h"
#include "tinyexr.h"       // (its implementation: tinyexr_unit.cpp)
#define QOI_NO_STDIO
#include "Ktx2.hpp"
#include "Animation.hpp"
#include "macro/core/Svg.hpp"
#include "Tiff.hpp"
#include "qoi.h"           // declarations only: built in stb_media_impl.c
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c" // declarations only (STB_VORBIS_HEADER_ONLY): built in stb_media_impl.c

namespace macro {
namespace {

/// stb backend: decodes PNG, JPEG, BMP, TGA, GIF (first frame), PSD, HDR (tone-clamped), PIC and PNM; encodes PNG,
/// JPEG (quality 90), BMP and TGA.
class StbMediaCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {"png", "jpg", "jpeg", "bmp", "tga", "gif", "psd", "hdr", "pic", "pnm", "ppm", "pgm", "qoi", "ktx2", "tiff", "tif", "svg", "exr"}; }

    std::optional<ImageBc7> DecodeImageBc7(std::span<const std::byte> file, std::string* error) const override {
        if (file.size() >= 12 && std::memcmp(file.data(), "\xABKTX 20", 7) == 0) { return DecodeKtx2Bc7(file, error); }
        if (error) { *error = "not a KTX2 / Basis file"; }
        return std::nullopt;
    }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        auto fail = [&](const char* why) -> std::optional<ImageRgba8> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (file.empty() || file.size() > std::size_t(INT32_MAX)) { return fail("empty or too large"); }
        if (file.size() >= 4 && std::memcmp(file.data(), "\x76\x2f\x31\x01", 4) == 0) { // OpenEXR as 8-bit: clamped, to sRGB
            const auto hdr = DecodeImageHdr(file, error);
            if (!hdr) { return std::nullopt; }
            ImageRgba8 out{hdr->width, hdr->height, std::vector<std::uint8_t>(hdr->rgba.size())};
            for (std::size_t i = 0; i < out.rgba.size(); ++i) {
                const float v = std::clamp(hdr->rgba[i], 0.0f, 1.0f);
                out.rgba[i] = std::uint8_t(std::lround((i % 4 == 3 ? v : (v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f)) * 255.0f));
            }
            return out;
        }
        if (file.size() >= 12 && std::memcmp(file.data(), "\xABKTX 20", 7) == 0) { return DecodeKtx2(file, error); } // KTX2 / Basis (Ktx2.cpp)
        if (file.size() >= 8 && (std::memcmp(file.data(), "II*", 3) == 0 || std::memcmp(file.data(), "MM\0*", 4) == 0)) { return DecodeTiff(file, error); } // (Tiff.cpp)
        { // SVG (core/Svg): text with an <svg> element - rasterised at twice its intrinsic size (crisp on high-DPI screens)
            std::size_t i = 0;
            if (file.size() >= 3 && std::memcmp(file.data(), "\xEF\xBB\xBF", 3) == 0) { i = 3; } // (UTF-8 byte order mark)
            while (i < file.size() && std::isspace(int(file[i]))) { ++i; }
            const std::string_view head(reinterpret_cast<const char*>(file.data()) + i, std::min<std::size_t>(file.size() - i, 4096));
            if (head.rfind("<?xml", 0) == 0 || head.rfind("<svg", 0) == 0 || head.rfind("<!--", 0) == 0) {
                const std::string_view text(reinterpret_cast<const char*>(file.data()), file.size());
                if (text.find("<svg") != std::string_view::npos) {
                    const SvgImage svg = ParseSvg(text);
                    if (!svg.error.empty()) { return fail("not an SVG image"); }
                    const float scale = std::min(2.0f, 2048.0f / std::max({svg.width, svg.height, 1.0f}));
                    ImageRgba8 out;
                    out.width = std::max(1, int(std::lround(svg.width * scale))), out.height = std::max(1, int(std::lround(svg.height * scale)));
                    out.rgba = RasterizeSvg(svg, out.width, out.height);
                    return out;
                }
            }
        }
        if (file.size() >= 4 && std::memcmp(file.data(), "qoif", 4) == 0) { // QOI (qoi.h)
            qoi_desc d{};
            void* px = qoi_decode(file.data(), int(file.size()), &d, 4);
            if (!px) { return fail("corrupt QOI image"); }
            if (d.width == 0 || d.height == 0 || d.width > 16384 || d.height > 16384) { std::free(px); return fail("image larger than 16384 pixels"); }
            ImageRgba8 out;
            out.width = int(d.width), out.height = int(d.height);
            out.rgba.assign(static_cast<std::uint8_t*>(px), static_cast<std::uint8_t*>(px) + std::size_t(d.width) * d.height * 4);
            std::free(px);
            return out;
        }
        int w = 0, h = 0, n = 0;
        unsigned char* pixels = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(file.data()), int(file.size()), &w, &h, &n, 4);
        if (!pixels) { return fail(stbi_failure_reason() ? stbi_failure_reason() : "cannot decode"); }
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { // larger than any GPU accepts (and a sign of a hostile file)
            stbi_image_free(pixels);
            return fail("image larger than 16384 pixels");
        }
        ImageRgba8 out;
        out.width = w, out.height = h;
        out.rgba.assign(pixels, pixels + std::size_t(w) * std::size_t(h) * 4);
        stbi_image_free(pixels);
        return out;
    }

    std::optional<ImageRgbaF> DecodeImageHdr(std::span<const std::byte> file, std::string* error) const override {
        const auto* bytes = reinterpret_cast<const unsigned char*>(file.data());
        if (file.size() > 0 && file.size() < 0x7fffffffu && stbi_is_hdr_from_memory(bytes, int(file.size()))) { // Radiance RGBE
            int w = 0, h = 0, n = 0;
            float* px = stbi_loadf_from_memory(bytes, int(file.size()), &w, &h, &n, 4);
            if (!px) {
                if (error) { *error = stbi_failure_reason(); }
                return std::nullopt;
            }
            ImageRgbaF out{w, h, std::vector<float>(px, px + std::size_t(w) * std::size_t(h) * 4)};
            stbi_image_free(px);
            return out;
        }
        if (file.size() >= 4 && std::memcmp(file.data(), "\x76\x2f\x31\x01", 4) == 0) { // OpenEXR (tinyexr): RGBA, linear
            float* px = nullptr;
            int w = 0, h = 0;
            const char* why = nullptr;
            if (LoadEXRFromMemory(&px, &w, &h, bytes, file.size(), &why) != TINYEXR_SUCCESS || !px) {
                if (error) { *error = why ? why : "cannot decode this OpenEXR file"; }
                if (why) { FreeEXRErrorMessage(why); }
                return std::nullopt;
            }
            ImageRgbaF out{w, h, std::vector<float>(px, px + std::size_t(w) * std::size_t(h) * 4)};
            std::free(px);
            return out;
        }
        return IMediaCodecs::DecodeImageHdr(file, error);
    }
    std::optional<ImageAnimation> DecodeAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) const override {
        if (file.size() >= 4 && std::memcmp(file.data(), "GIF8", 4) == 0) { return media::DecodeGifAnimation(file, error, maxBytes); }
        if (media::IsApng(file)) { return media::DecodeApng(file, error, maxBytes); }
        return IMediaCodecs::DecodeAnimation(file, error, maxBytes); // (a still image: one frame)
    }

    ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const override {
        ByteBuffer out;
        if (image.width <= 0 || image.height <= 0 || image.rgba.size() < std::size_t(image.width) * std::size_t(image.height) * 4) { return out; }
        auto sink = [](void* context, void* data, int size) {
            auto* o = static_cast<ByteBuffer*>(context);
            const auto* b = static_cast<const std::byte*>(data);
            o->insert(o->end(), b, b + size);
        };
        const int w = image.width, h = image.height;
        const void* px = image.rgba.data();
        int ok = 0;
        if (format == "png") { ok = stbi_write_png_to_func(sink, &out, w, h, 4, px, w * 4); }
        else if (format == "jpg" || format == "jpeg") { ok = stbi_write_jpg_to_func(sink, &out, w, h, 4, px, 90); }
        else if (format == "bmp") { ok = stbi_write_bmp_to_func(sink, &out, w, h, 4, px); }
        else if (format == "tga") { ok = stbi_write_tga_to_func(sink, &out, w, h, 4, px); }
        else if (format == "qoi") {
            const qoi_desc d{unsigned(w), unsigned(h), 4, QOI_SRGB};
            int len = 0;
            if (void* q = qoi_encode(px, &d, &len)) {
                out.assign(static_cast<const std::byte*>(q), static_cast<const std::byte*>(q) + len);
                std::free(q);
                ok = 1;
            }
        }
        if (!ok) { out.clear(); }
        return out;
    }

    /// stb_image's inflater (the one PNG uses). gzip: the member header is skipped here (RFC 1952), the trailer CRC
    /// is not checked; only the first member is read.
    std::optional<ByteBuffer> Decompress(std::span<const std::byte> data, std::string_view container, std::size_t maxSize, std::string* error) const override {
        auto fail = [&](const char* why) -> std::optional<ByteBuffer> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (data.size() > std::size_t(INT32_MAX)) { return fail("compressed data larger than 2 GB"); }
        std::size_t start = 0;
        int header = 0;
        if (container == "gzip") {
            const auto b = [&](std::size_t i) { return i < data.size() ? std::uint8_t(data[i]) : std::uint8_t(0); };
            if (data.size() < 18 || b(0) != 0x1f || b(1) != 0x8b || b(2) != 8) { return fail("not a gzip (deflate) stream"); }
            const std::uint8_t flags = b(3);
            start = 10;
            if (flags & 4) { start += 2 + std::size_t(b(start) | b(start + 1) << 8); } // FEXTRA
            for (int field : {8, 16}) {                                               // FNAME, FCOMMENT: zero-terminated
                if (flags & field) {
                    while (start < data.size() && b(start) != 0) { ++start; }
                    ++start;
                }
            }
            if (flags & 2) { start += 2; } // FHCRC
            if (start >= data.size()) { return fail("gzip header truncated"); }
        } else if (container == "zlib") {
            header = 1;
        } else if (container != "deflate") {
            return fail("unknown compression container");
        }
        int length = 0;
        char* raw = stbi_zlib_decode_malloc_guesssize_headerflag(reinterpret_cast<const char*>(data.data() + start), int(data.size() - start),
                                                                  int(std::min<std::size_t>(data.size() * 4, 1u << 30)), &length, header);
        if (!raw) { return fail(stbi_failure_reason() ? stbi_failure_reason() : "corrupt compressed data"); }
        if (std::size_t(length) > maxSize) {
            stbi_image_free(raw);
            return fail("decompressed data larger than allowed");
        }
        ByteBuffer out(reinterpret_cast<const std::byte*>(raw), reinterpret_cast<const std::byte*>(raw) + length);
        stbi_image_free(raw);
        return out;
    }
};

/// WAV / FLAC / MP3 decoded as read (miniaudio's ma_decoder over the bytes).
class MiniaudioStream final : public IAudioStream {
public:
    static std::unique_ptr<IAudioStream> Open(std::shared_ptr<const ByteBuffer> file) {
        auto s = std::unique_ptr<MiniaudioStream>(new MiniaudioStream());
        s->m_file = std::move(file);
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
        if (!s->m_file || ma_decoder_init_memory(s->m_file->data(), s->m_file->size(), &cfg, &s->m_decoder) != MA_SUCCESS) { return nullptr; }
        s->m_open = true;
        if (s->m_decoder.outputChannels < 1 || s->m_decoder.outputChannels > 8 || s->m_decoder.outputSampleRate < 1) { return nullptr; }
        ma_uint64 length = 0;
        if (ma_decoder_get_length_in_pcm_frames(&s->m_decoder, &length) == MA_SUCCESS) { s->m_frames = length; }
        return s;
    }
    ~MiniaudioStream() override { if (m_open) { ma_decoder_uninit(&m_decoder); } }
    int SampleRate() const override { return int(m_decoder.outputSampleRate); }
    int Channels() const override { return int(m_decoder.outputChannels); }
    std::uint64_t Frames() const override { return m_frames; }
    std::size_t Read(float* out, std::size_t frames) override {
        ma_uint64 read = 0;
        if (ma_decoder_read_pcm_frames(&m_decoder, out, frames, &read) != MA_SUCCESS) { return std::size_t(read); }
        return std::size_t(read);
    }
    bool Seek(std::uint64_t frame) override { return ma_decoder_seek_to_pcm_frame(&m_decoder, frame) == MA_SUCCESS; }

private:
    MiniaudioStream() = default;
    std::shared_ptr<const ByteBuffer> m_file;
    ma_decoder m_decoder{};
    bool m_open = false;
    std::uint64_t m_frames = 0;
};

/// Ogg Vorbis decoded as read (stb_vorbis over the bytes).
class VorbisStream final : public IAudioStream {
public:
    static std::unique_ptr<IAudioStream> Open(std::shared_ptr<const ByteBuffer> file) {
        if (!file || file->size() > std::size_t(INT32_MAX)) { return nullptr; }
        int err = 0;
        stb_vorbis* v = stb_vorbis_open_memory(reinterpret_cast<const unsigned char*>(file->data()), int(file->size()), &err, nullptr);
        if (!v) { return nullptr; }
        auto s = std::unique_ptr<VorbisStream>(new VorbisStream());
        s->m_file = std::move(file), s->m_v = v;
        const stb_vorbis_info info = stb_vorbis_get_info(v);
        s->m_rate = int(info.sample_rate), s->m_channels = info.channels;
        s->m_frames = stb_vorbis_stream_length_in_samples(v);
        if (s->m_channels < 1 || s->m_channels > 8 || s->m_rate < 1) { return nullptr; }
        return s;
    }
    ~VorbisStream() override { if (m_v) { stb_vorbis_close(m_v); } }
    int SampleRate() const override { return m_rate; }
    int Channels() const override { return m_channels; }
    std::uint64_t Frames() const override { return m_frames; }
    std::size_t Read(float* out, std::size_t frames) override {
        std::size_t done = 0;
        while (done < frames) {
            const int n = stb_vorbis_get_samples_float_interleaved(m_v, m_channels, out + done * std::size_t(m_channels),
                                                                     int(std::min<std::size_t>(frames - done, 1u << 20) * std::size_t(m_channels)));
            if (n <= 0) { break; }
            done += std::size_t(n);
        }
        return done;
    }
    bool Seek(std::uint64_t frame) override { return stb_vorbis_seek(m_v, unsigned(frame)) != 0; }

private:
    VorbisStream() = default;
    std::shared_ptr<const ByteBuffer> m_file;
    stb_vorbis* m_v = nullptr;
    int m_rate = 0, m_channels = 0;
    std::uint64_t m_frames = 0;
};

/// miniaudio's decoders (dr_wav, dr_flac, dr_mp3 inside it): WAV, FLAC, MP3 -> float PCM at the file's own rate;
/// stb_vorbis for Ogg Vorbis (Ogg Opus is not read).
class MiniaudioCodecs final : public IMediaCodecs {
    static std::optional<AudioPcm> DecodeVorbis(std::span<const std::byte> file, std::string* error, double maxSeconds) {
        auto fail = [&](const char* why) -> std::optional<AudioPcm> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (file.size() > std::size_t(INT32_MAX)) { return fail("too large"); }
        int err = 0;
        stb_vorbis* v = stb_vorbis_open_memory(reinterpret_cast<const unsigned char*>(file.data()), int(file.size()), &err, nullptr);
        if (!v) { return fail("not an Ogg Vorbis stream (Ogg Opus is not supported)"); }
        const stb_vorbis_info info = stb_vorbis_get_info(v);
        AudioPcm pcm;
        pcm.sampleRate = int(info.sample_rate), pcm.channels = info.channels;
        if (pcm.channels < 1 || pcm.channels > 8 || pcm.sampleRate < 1) {
            stb_vorbis_close(v);
            return fail("unsupported channel count or sample rate");
        }
        const std::size_t maxFrames = std::size_t(maxSeconds * pcm.sampleRate);
        float chunk[4096];
        for (;;) {
            const int frames = stb_vorbis_get_samples_float_interleaved(v, pcm.channels, chunk, int(sizeof(chunk) / sizeof(float)));
            if (frames <= 0) { break; }
            pcm.samples.insert(pcm.samples.end(), chunk, chunk + std::size_t(frames) * std::size_t(pcm.channels));
            if (pcm.Frames() > maxFrames) {
                stb_vorbis_close(v);
                return fail("longer than allowed");
            }
        }
        stb_vorbis_close(v);
        if (pcm.samples.empty()) { return fail("no audio in the file"); }
        return pcm;
    }

public:
    std::vector<std::string> ImageFormats() const override { return {}; }
    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte>, std::string* error) const override {
        if (error) { *error = "not an image decoder"; }
        return std::nullopt;
    }
    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }
    std::vector<std::string> AudioFormats() const override { return {"wav", "flac", "mp3", "ogg"}; }

    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        const bool ogg = file && file->size() >= 4 && std::memcmp(file->data(), "OggS", 4) == 0;
        auto s = ogg ? VorbisStream::Open(std::move(file)) : MiniaudioStream::Open(std::move(file));
        if (!s && error) { *error = ogg ? "not an Ogg Vorbis stream (Ogg Opus is not supported)" : "not a WAV, FLAC or MP3 file"; }
        return s;
    }

    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        auto fail = [&](const char* why) -> std::optional<AudioPcm> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (file.size() >= 4 && std::memcmp(file.data(), "OggS", 4) == 0) { return DecodeVorbis(file, error, maxSeconds); }
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0); // the file's channels and rate
        ma_decoder decoder;
        if (file.empty() || ma_decoder_init_memory(file.data(), file.size(), &cfg, &decoder) != MA_SUCCESS) { return fail("not a WAV, FLAC or MP3 file"); }
        AudioPcm pcm;
        pcm.sampleRate = int(decoder.outputSampleRate), pcm.channels = int(decoder.outputChannels);
        if (pcm.channels < 1 || pcm.channels > 8 || pcm.sampleRate < 1) {
            ma_decoder_uninit(&decoder);
            return fail("unsupported channel count or sample rate");
        }
        const std::uint64_t maxFrames = std::uint64_t(maxSeconds * pcm.sampleRate);
        float chunk[4096];
        const ma_uint64 chunkFrames = sizeof(chunk) / sizeof(float) / ma_uint64(pcm.channels);
        for (;;) { // read to the end (MP3's length is not always known up front)
            ma_uint64 read = 0;
            if (ma_decoder_read_pcm_frames(&decoder, chunk, chunkFrames, &read) != MA_SUCCESS || read == 0) { break; }
            pcm.samples.insert(pcm.samples.end(), chunk, chunk + read * ma_uint64(pcm.channels));
            if (pcm.Frames() > maxFrames) {
                ma_decoder_uninit(&decoder);
                return fail("longer than allowed");
            }
        }
        ma_decoder_uninit(&decoder);
        if (pcm.samples.empty()) { return fail("no audio in the file"); }
        return pcm;
    }
};

/// The codecs as layers, the system's first: a file goes to the first layer that lists its format (sniffed from its
/// bytes; unknown formats try every layer, the built-in ones first). The system layer lists only what the built-in decoders cannot read (WebP,
/// HEIC, AVIF, JPEG XL, ...): for PNG / JPEG / ... the built-in ones are exact (ImageIO un-premultiplies alpha).
class LayeredMediaCodecs final : public IMediaCodecs {
public:
    explicit LayeredMediaCodecs(std::vector<std::unique_ptr<IMediaCodecs>> layers) : m_layers(std::move(layers)) {
        for (const auto& l : m_layers) { m_formats.push_back(l->ImageFormats()); }
    }

    std::vector<std::string> ImageFormats() const override {
        std::vector<std::string> all;
        for (const auto& f : m_formats) {
            for (const std::string& x : f) { if (std::find(all.begin(), all.end(), x) == all.end()) { all.push_back(x); } }
        }
        return all;
    }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        const std::string format = SniffImageFormat(file);
        std::string last = format.empty() ? "unknown image format" : "no decoder for ." + format + " on this system";
        for (std::size_t k = 0; k < m_layers.size(); ++k) {
            // Unknown formats (TGA has no signature) try the built-in layers first: they are exact.
            const std::size_t i = format.empty() ? m_layers.size() - 1 - k : k;
            const auto& f = m_formats[i];
            if (!format.empty() && std::find(f.begin(), f.end(), format) == f.end()) { continue; }
            if (auto image = m_layers[i]->DecodeImage(file, &last)) { return image; }
        }
        if (error) { *error = last; }
        return std::nullopt;
    }

    std::optional<ImageBc7> DecodeImageBc7(std::span<const std::byte> file, std::string* error) const override {
        std::string last = "no BC7 transcoding for this file";
        for (const auto& layer : m_layers) { if (auto image = layer->DecodeImageBc7(file, &last)) { return image; } }
        if (error) { *error = last; }
        return std::nullopt;
    }

    std::unique_ptr<AsyncImageDecode> StartDecodeAnimation(std::span<const std::byte> file, std::size_t maxBytes) const override {
        const std::string format = SniffImageFormat(file);
        for (std::size_t i = 0; i < m_layers.size(); ++i) { // (the first layer that lists the format and decodes asynchronously)
            const auto& f = m_formats[i];
            if (!format.empty() && std::find(f.begin(), f.end(), format) == f.end()) { continue; }
            if (auto d = m_layers[i]->StartDecodeAnimation(file, maxBytes)) { return d; }
        }
        return nullptr;
    }

    std::optional<ImageRgbaF> DecodeImageHdr(std::span<const std::byte> file, std::string* error) const override {
        const bool radiance = file.size() >= 2 && file[0] == std::byte('#') && file[1] == std::byte('?');
        const bool exr = file.size() >= 4 && std::memcmp(file.data(), "\x76\x2f\x31\x01", 4) == 0;
        if (radiance || exr) { // float formats: the layer that reads them as floats (the built-in one), not 8-bit
            std::string last;
            for (auto it = m_layers.rbegin(); it != m_layers.rend(); ++it) { if (auto image = (*it)->DecodeImageHdr(file, &last)) { return image; } }
            if (error) { *error = last.empty() ? std::string("cannot decode this HDR image") : last; }
            return std::nullopt;
        }
        return IMediaCodecs::DecodeImageHdr(file, error); // (DecodeImage through the layers, made linear)
    }
    std::optional<ImageAnimation> DecodeAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) const override {
        const std::string format = SniffImageFormat(file);
        std::string last = format.empty() ? "unknown image format" : "no decoder for ." + format + " on this system";
        for (std::size_t k = 0; k < m_layers.size(); ++k) { // (the same order as DecodeImage)
            const std::size_t i = format.empty() ? m_layers.size() - 1 - k : k;
            const auto& f = m_formats[i];
            if (!format.empty() && std::find(f.begin(), f.end(), format) == f.end()) { continue; }
            if (auto a = m_layers[i]->DecodeAnimation(file, &last, maxBytes)) { return a; }
        }
        if (error) { *error = last; }
        return std::nullopt;
    }

    ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const override {
        for (const auto& l : m_layers) {
            if (ByteBuffer out = l->EncodeImage(image, format); !out.empty()) { return out; }
        }
        return {};
    }

    std::vector<std::string> VoiceCodecs() const override {
        std::vector<std::string> all;
        for (const auto& l : m_layers) { for (const std::string& x : l->VoiceCodecs()) { if (std::find(all.begin(), all.end(), x) == all.end()) { all.push_back(x); } } }
        return all;
    }
    std::unique_ptr<IVoiceEncoder> CreateVoiceEncoder(std::string_view codec, const VoiceCodecDesc& desc) const override {
        for (const auto& l : m_layers) { if (auto e = l->CreateVoiceEncoder(codec, desc)) { return e; } }
        return nullptr;
    }
    std::unique_ptr<IVoiceDecoder> CreateVoiceDecoder(std::string_view codec, const VoiceCodecDesc& desc) const override {
        for (const auto& l : m_layers) { if (auto d = l->CreateVoiceDecoder(codec, desc)) { return d; } }
        return nullptr;
    }

    std::vector<std::string> AudioFormats() const override {
        std::vector<std::string> all;
        for (const auto& l : m_layers) {
            for (const std::string& x : l->AudioFormats()) { if (std::find(all.begin(), all.end(), x) == all.end()) { all.push_back(x); } }
        }
        return all;
    }

    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        // As images: the first layer that lists the sniffed format (unknown formats: every layer, built-in first).
        const std::string format = SniffAudioFormat(file);
        std::string last = format.empty() ? "unknown audio format" : "no decoder for ." + format + " on this system";
        for (std::size_t k = 0; k < m_layers.size(); ++k) {
            const auto& l = m_layers[format.empty() ? m_layers.size() - 1 - k : k];
            const std::vector<std::string> formats = l->AudioFormats();
            if (formats.empty() || (!format.empty() && std::find(formats.begin(), formats.end(), format) == formats.end())) { continue; }
            if (auto pcm = l->DecodeAudio(file, &last, maxSeconds)) { return pcm; }
        }
        if (error) { *error = last; }
        return std::nullopt;
    }

    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        const std::string format = file ? SniffAudioFormat(*file) : std::string();
        std::string last = format.empty() ? "unknown audio format" : "no decoder for ." + format + " on this system";
        for (std::size_t k = 0; k < m_layers.size(); ++k) {
            const auto& l = m_layers[format.empty() ? m_layers.size() - 1 - k : k];
            const std::vector<std::string> formats = l->AudioFormats();
            if (formats.empty() || (!format.empty() && std::find(formats.begin(), formats.end(), format) == formats.end())) { continue; }
            if (auto s = l->OpenAudio(file, &last)) { return s; }
        }
        if (error) { *error = last; }
        return nullptr;
    }

    std::unique_ptr<IVideoStream> OpenVideo(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        std::string last = "no video decoder on this system";
        for (const auto& l : m_layers) {
            std::string why;
            if (auto v = l->OpenVideo(file, &why)) { return v; }
            if (why != "this media backend cannot decode video") { last = why; }
        }
        if (error) { *error = last; }
        return nullptr;
    }

    std::optional<ByteBuffer> Decompress(std::span<const std::byte> data, std::string_view container, std::size_t maxSize, std::string* error) const override {
        std::optional<ByteBuffer> out;
        for (const auto& l : m_layers) {
            if ((out = l->Decompress(data, container, maxSize, error))) { break; }
        }
        return out;
    }

private:
    std::vector<std::unique_ptr<IMediaCodecs>> m_layers;
    std::vector<std::vector<std::string>> m_formats;
};

} // namespace

std::unique_ptr<IMediaCodecs> CreateDefaultMediaCodecs() {
    std::vector<std::unique_ptr<IMediaCodecs>> layers;
    if (auto system = CreatePlatformCodecs()) { layers.push_back(std::move(system)); }
    if (auto libraries = CreateLibraryCodecs()) { layers.push_back(std::move(libraries)); }
    layers.push_back(std::make_unique<StbMediaCodecs>());
    layers.push_back(std::make_unique<MiniaudioCodecs>());
#if defined(MACRO_HAS_OPUS)
    layers.push_back(CreateOpusCodecs());
#endif
    return std::make_unique<LayeredMediaCodecs>(std::move(layers));
}

bool MediaModule::Initialize(EngineContext& ctx) {
    ctx.services->Provide<IMediaCodecs>(m_codecs.get(), ctx.owner);
    if (ctx.settings) {
        ctx.settings->Define({.key = "dev.video.hardwareDecode", .label = "Hardware video decoding", .category = "Developer",
                              .help = "Try the GPU's decoders first (NVDEC, Quick Sync, V4L2); off: software only", .kind = SettingKind::Toggle, .defaultValue = 1});
        SetVideoHardwareDecode(ctx.settings->GetBool("dev.video.hardwareDecode")); // (read when a stream opens: later changes apply to new videos)
        if (ctx.events) {
            m_settingsSubscription = ctx.events->Subscribe<SettingChangedEvent>([settings = ctx.settings](const SettingChangedEvent& e) {
                if (e.key == "dev.video.hardwareDecode") { SetVideoHardwareDecode(settings->GetBool(e.key)); }
            });
        }
    }
    if (ctx.embeds) { // <video> in UI documents
        m_video.m_codecs = m_codecs.get(), m_video.m_files = ctx.files, m_video.m_services = ctx.services, m_video.m_embeds = ctx.embeds, m_video.m_jobs = ctx.jobs;
        ctx.embeds->Register("video", &m_video, ctx.owner);
    }
    return true;
}

void MediaModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IMediaCodecs>();
    if (ctx.events && m_settingsSubscription.IsValid()) { ctx.events->Unsubscribe(m_settingsSubscription), m_settingsSubscription = {}; }
}

} // namespace macro
