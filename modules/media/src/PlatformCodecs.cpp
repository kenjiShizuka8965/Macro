// Image decoders the operating system provides (IMediaCodecs layer, MediaModule.cpp puts it before the built-in
// ones): Apple ImageIO (WebP, HEIC / HEIF, AVIF, JPEG XL, TIFF, JPEG 2000, ...), Windows WIC (WebP, HEIF and AVIF
// with the store extensions, TIFF, JPEG XR, ...). Other systems: none (the built-in decoders only).
#include "PlatformCodecs.hpp"

#include <algorithm>

#include "Mp4Demux.hpp"
#include "OggOpus.hpp"

#include <algorithm>
#include <cstring>

#if defined(__APPLE__)
// ImageIO / CoreGraphics / CoreFoundation C API, declared here (no SDK headers needed to build).
extern "C" {
typedef const void* CFTypeRef;
typedef const struct __CFData* CFDataRef;
typedef const struct __CFString* CFStringRef;
typedef const struct __CFDictionary* CFDictionaryRef;
typedef const struct __CFAllocator* CFAllocatorRef;
typedef struct CGImageSource* CGImageSourceRef;
typedef struct CGImage* CGImageRef;
typedef struct CGColorSpace* CGColorSpaceRef;
typedef struct CGContext* CGContextRef;
typedef long CFIndex;
struct CGPoint { double x, y; };
struct CGSize { double width, height; };
struct CGRect { CGPoint origin; CGSize size; };
CFDataRef CFDataCreateWithBytesNoCopy(CFAllocatorRef, const unsigned char*, CFIndex, CFAllocatorRef);
void CFRelease(CFTypeRef);
extern const CFAllocatorRef kCFAllocatorNull;
CGImageSourceRef CGImageSourceCreateWithData(CFDataRef, CFDictionaryRef);
CGImageRef CGImageSourceCreateImageAtIndex(CGImageSourceRef, std::size_t, CFDictionaryRef);
std::size_t CGImageGetWidth(CGImageRef);
std::size_t CGImageGetHeight(CGImageRef);
extern const CFStringRef kCGColorSpaceSRGB;
CGColorSpaceRef CGColorSpaceCreateWithName(CFStringRef);
void CGColorSpaceRelease(CGColorSpaceRef);
CGContextRef CGBitmapContextCreate(void*, std::size_t, std::size_t, std::size_t, std::size_t, CGColorSpaceRef, std::uint32_t);
void CGContextDrawImage(CGContextRef, CGRect, CGImageRef);
void CGContextRelease(CGContextRef);
void CGImageRelease(CGImageRef);
typedef const struct __CFNumber* CFNumberRef;
std::size_t CGImageSourceGetCount(CGImageSourceRef);
CFDictionaryRef CGImageSourceCopyPropertiesAtIndex(CGImageSourceRef, std::size_t, CFDictionaryRef);
const void* CFDictionaryGetValue(CFDictionaryRef, const void*);
unsigned char CFNumberGetValue(CFNumberRef, CFIndex, void*);
CFDictionaryRef CGImageSourceCopyProperties(CGImageSourceRef, CFDictionaryRef);
typedef unsigned long CFTypeID;
CFTypeID CFGetTypeID(CFTypeRef);
CFTypeID CFDictionaryGetTypeID();
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char*, std::uint32_t);
void CFDictionaryApplyFunction(CFDictionaryRef, void (*)(const void*, const void*, void*), void*);
// AudioToolbox: AudioFile with read callbacks (the file in memory), wrapped by ExtAudioFile for decoding to float.
typedef int OSStatus;
typedef struct OpaqueAudioFileID* AudioFileID;
typedef struct OpaqueExtAudioFile* ExtAudioFileRef;
struct AudioStreamBasicDescription {
    double mSampleRate;
    std::uint32_t mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved;
};
struct AudioBuffer { std::uint32_t mNumberChannels, mDataByteSize; void* mData; };
struct AudioBufferList { std::uint32_t mNumberBuffers; AudioBuffer mBuffers[1]; };
typedef OSStatus (*AudioFile_ReadProc)(void*, std::int64_t, std::uint32_t, void*, std::uint32_t*);
typedef OSStatus (*AudioFile_WriteProc)(void*, std::int64_t, std::uint32_t, const void*, std::uint32_t*);
typedef std::int64_t (*AudioFile_GetSizeProc)(void*);
typedef OSStatus (*AudioFile_SetSizeProc)(void*, std::int64_t);
OSStatus AudioFileOpenWithCallbacks(void*, AudioFile_ReadProc, AudioFile_WriteProc, AudioFile_GetSizeProc, AudioFile_SetSizeProc, std::uint32_t, AudioFileID*);
OSStatus AudioFileClose(AudioFileID);
OSStatus ExtAudioFileWrapAudioFileID(AudioFileID, unsigned char, ExtAudioFileRef*);
OSStatus ExtAudioFileGetProperty(ExtAudioFileRef, std::uint32_t, std::uint32_t*, void*);
OSStatus ExtAudioFileSetProperty(ExtAudioFileRef, std::uint32_t, std::uint32_t, const void*);
OSStatus ExtAudioFileRead(ExtAudioFileRef, std::uint32_t*, AudioBufferList*);
OSStatus ExtAudioFileDispose(ExtAudioFileRef);
OSStatus ExtAudioFileSeek(ExtAudioFileRef, std::int64_t);
}
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
extern "C" HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream* stream, IMFByteStream** out); // (mfplat; missing from mingw's mfidl.h)
#endif
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#include <dlfcn.h>
#include <atomic>
#include <mutex>
#include <cstdlib>
#define MACRO_DLOPEN_CODECS 1
#endif

namespace macro {
namespace {

std::optional<ImageRgba8> Fail(std::string* error, const char* why) {
    if (error) { *error = why; }
    return std::nullopt;
}

/// Music from a fully decoded file (system decoders without a streaming path here: Opus, Media Foundation).
class PcmStream final : public IAudioStream {
public:
    explicit PcmStream(AudioPcm pcm) : m_pcm(std::move(pcm)) {}
    int SampleRate() const override { return m_pcm.sampleRate; }
    int Channels() const override { return m_pcm.channels; }
    std::uint64_t Frames() const override { return m_pcm.Frames(); }
    std::size_t Read(float* out, std::size_t frames) override {
        const std::size_t n = std::min(frames, m_pcm.Frames() - std::min<std::size_t>(m_at, m_pcm.Frames()));
        std::memcpy(out, m_pcm.samples.data() + m_at * std::size_t(m_pcm.channels), n * std::size_t(m_pcm.channels) * sizeof(float));
        m_at += n;
        return n;
    }
    bool Seek(std::uint64_t frame) override {
        if (frame > m_pcm.Frames()) { return false; }
        m_at = std::size_t(frame);
        return true;
    }

private:
    AudioPcm m_pcm;
    std::size_t m_at = 0;
};


#if defined(__APPLE__)
class AppleImageCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {"webp", "heic", "heif", "avif", "jxl", "tiff", "tif", "jp2", "exr"}; }

    /// One CGImage -> RGBA8 in sRGB. CoreGraphics draws into premultiplied buffers only: un-premultiplied here (pixels
    /// with alpha 0 keep no colour - fine for what is drawn, unlike the exact built-in decoders).
    static std::optional<ImageRgba8> ToRgba(CGImageRef image) {
        const std::size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
        if (w == 0 || h == 0 || w > 16384 || h > 16384) { return std::nullopt; }
        ImageRgba8 img;
        img.width = int(w), img.height = int(h);
        img.rgba.assign(w * h * 4, 0);
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        constexpr std::uint32_t kPremultipliedLast = 1, kByteOrder32Big = 4u << 12;
        CGContextRef ctx = CGBitmapContextCreate(img.rgba.data(), w, h, 8, w * 4, srgb, kPremultipliedLast | kByteOrder32Big);
        std::optional<ImageRgba8> out;
        if (ctx) {
            CGContextDrawImage(ctx, CGRect{{0, 0}, {double(w), double(h)}}, image);
            CGContextRelease(ctx);
            for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
                const unsigned a = img.rgba[i + 3];
                if (a == 0 || a == 255) { continue; }
                for (int c = 0; c < 3; ++c) { img.rgba[i + std::size_t(c)] = std::uint8_t(std::min(255u, (img.rgba[i + std::size_t(c)] * 255u + a / 2) / a)); }
            }
            out = std::move(img);
        }
        if (srgb) { CGColorSpaceRelease(srgb); }
        return out;
    }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        if (file.empty()) { return Fail(error, "empty"); }
        CFDataRef data = CFDataCreateWithBytesNoCopy(nullptr, reinterpret_cast<const unsigned char*>(file.data()), CFIndex(file.size()), kCFAllocatorNull);
        CGImageSourceRef source = data ? CGImageSourceCreateWithData(data, nullptr) : nullptr;
        CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
        std::optional<ImageRgba8> out;
        if (image) { out = ToRgba(image); CGImageRelease(image); }
        if (source) { CFRelease(source); }
        if (data) { CFRelease(data); }
        if (!out) { return Fail(error, "ImageIO cannot decode it"); }
        return out;
    }

    /// A number under `key` in any dictionary directly inside `props` (the per-format property dictionaries).
    static bool FindNumber(CFDictionaryRef props, const char* key, double& out) {
        struct Search { CFStringRef key; double* out; bool found; } search{CFStringCreateWithCString(nullptr, key, 0x08000100u /* UTF-8 */), &out, false};
        if (!search.key) { return false; }
        CFDictionaryApplyFunction(props, [](const void*, const void* value, void* ctx) {
            auto& s = *static_cast<Search*>(ctx);
            if (s.found || !value || CFGetTypeID(value) != CFDictionaryGetTypeID()) { return; }
            if (const auto n = static_cast<CFNumberRef>(CFDictionaryGetValue(static_cast<CFDictionaryRef>(value), s.key))) { s.found = CFNumberGetValue(n, 13 /* kCFNumberDoubleType */, s.out) != 0; }
        }, &search);
        CFRelease(search.key);
        return search.found;
    }

    /// Animated WebP (and HEICS / AVIF sequences ImageIO reads): one composited image per index, the delay from the
    /// frame's format dictionary.
    std::optional<ImageAnimation> DecodeAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) const override {
        if (file.empty()) { Fail(error, "empty"); return std::nullopt; }
        CFDataRef data = CFDataCreateWithBytesNoCopy(nullptr, reinterpret_cast<const unsigned char*>(file.data()), CFIndex(file.size()), kCFAllocatorNull);
        CGImageSourceRef source = data ? CGImageSourceCreateWithData(data, nullptr) : nullptr;
        const std::size_t count = source ? CGImageSourceGetCount(source) : 0;
        std::optional<ImageAnimation> out;
        if (count > 0) {
            ImageAnimation a;
            for (std::size_t i = 0; i < count; ++i) {
                CGImageRef image = CGImageSourceCreateImageAtIndex(source, i, nullptr);
                std::optional<ImageRgba8> frame = image ? ToRgba(image) : std::nullopt;
                if (image) { CGImageRelease(image); }
                if (!frame || (i > 0 && (frame->width != a.width || frame->height != a.height))) { a.frames.clear(); break; }
                a.width = frame->width, a.height = frame->height;
                if (std::size_t(a.width) * std::size_t(a.height) * 4 * count > maxBytes) { a.frames.clear(); break; }
                double delay = 0.1;
                if (CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(source, i, nullptr)) {
                    // every container (GIF, PNG, WebP, HEICS, AVIS...) names its keys the same: "UnclampedDelayTime", "DelayTime"
                    if (!FindNumber(props, "UnclampedDelayTime", delay) || delay <= 0.0) { FindNumber(props, "DelayTime", delay); }
                    CFRelease(props);
                }
                a.frames.push_back({std::move(frame->rgba), std::max(10, int(delay * 1000.0 + 0.5))});
            }
            if (CFDictionaryRef props = CGImageSourceCopyProperties(source, nullptr)) { // the loop count (file-level properties)
                double loops = 0;
                if (FindNumber(props, "LoopCount", loops)) { a.loops = int(loops); }
                CFRelease(props);
            }
            if (!a.frames.empty()) { out = std::move(a); }
        }
        if (source) { CFRelease(source); }
        if (data) { CFRelease(data); }
        if (!out) { Fail(error, "ImageIO cannot decode it (or it is too large)"); }
        return out;
    }

    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }

    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override;

    // AudioToolbox: AAC / ALAC (.m4a, .mp4, .caf), AIFF, and the rest of what Core Audio reads (MP3, WAV, FLAC too:
    // the built-in layer keeps those, see AudioFormats).
    std::vector<std::string> AudioFormats() const override { return {"m4a", "aac", "caf", "aiff"}; }

    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        auto fail = [&](const char* why) -> std::optional<AudioPcm> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        struct Source { std::span<const std::byte> bytes; } source{file};
        auto read = [](void* c, std::int64_t at, std::uint32_t n, void* out, std::uint32_t* got) -> OSStatus {
            const auto& s = static_cast<Source*>(c)->bytes;
            const std::size_t from = std::size_t(std::max<std::int64_t>(at, 0)), count = from < s.size() ? std::min<std::size_t>(n, s.size() - from) : 0;
            if (count) { std::memcpy(out, s.data() + from, count); }
            *got = std::uint32_t(count);
            return 0;
        };
        auto size = [](void* c) -> std::int64_t { return std::int64_t(static_cast<Source*>(c)->bytes.size()); };
        AudioFileID af = nullptr;
        if (file.empty() || AudioFileOpenWithCallbacks(&source, read, nullptr, size, nullptr, 0, &af) != 0) { return fail("AudioToolbox cannot open it"); }
        ExtAudioFileRef ext = nullptr;
        std::optional<AudioPcm> out;
        if (ExtAudioFileWrapAudioFileID(af, 0, &ext) == 0) {
            constexpr std::uint32_t kFileDataFormat = 0x66666d74, kClientDataFormat = 0x63666d74; // 'ffmt', 'cfmt'
            AudioStreamBasicDescription in{};
            std::uint32_t bytes = sizeof(in);
            if (ExtAudioFileGetProperty(ext, kFileDataFormat, &bytes, &in) == 0 && in.mChannelsPerFrame >= 1 && in.mChannelsPerFrame <= 8 && in.mSampleRate >= 1) {
                const std::uint32_t ch = in.mChannelsPerFrame;
                AudioStreamBasicDescription f32{in.mSampleRate, 0x6c70636d /* 'lpcm' */, 1 /* float */ | 8 /* packed */, 4 * ch, 1, 4 * ch, ch, 32, 0};
                if (ExtAudioFileSetProperty(ext, kClientDataFormat, sizeof(f32), &f32) == 0) {
                    AudioPcm pcm;
                    pcm.sampleRate = int(in.mSampleRate + 0.5), pcm.channels = int(ch);
                    const std::size_t maxFrames = std::size_t(maxSeconds * in.mSampleRate);
                    std::vector<float> chunk(4096 * ch);
                    bool ok = true;
                    for (;;) {
                        std::uint32_t frames = 4096;
                        AudioBufferList list{1, {{ch, std::uint32_t(chunk.size() * 4), chunk.data()}}};
                        if (ExtAudioFileRead(ext, &frames, &list) != 0) { ok = false; break; }
                        if (frames == 0) { break; }
                        pcm.samples.insert(pcm.samples.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(frames * ch));
                        if (pcm.Frames() > maxFrames) { ok = false; break; }
                    }
                    if (ok && !pcm.samples.empty()) { out = std::move(pcm); }
                }
            }
            ExtAudioFileDispose(ext);
        }
        AudioFileClose(af);
        if (!out) { return fail("AudioToolbox cannot decode it"); }
        return out;
    }
};
/// AudioToolbox decoding as read: ExtAudioFile over AudioFile callbacks on the bytes.
class AppleAudioStream final : public IAudioStream {
public:
    static std::unique_ptr<IAudioStream> Open(std::shared_ptr<const ByteBuffer> file) {
        auto s = std::unique_ptr<AppleAudioStream>(new AppleAudioStream());
        s->m_file = std::move(file);
        if (!s->m_file || s->m_file->empty() || AudioFileOpenWithCallbacks(s.get(), ReadProc, nullptr, SizeProc, nullptr, 0, &s->m_af) != 0) { return nullptr; }
        if (ExtAudioFileWrapAudioFileID(s->m_af, 0, &s->m_ext) != 0) { return nullptr; }
        constexpr std::uint32_t kFileDataFormat = 0x66666d74, kClientDataFormat = 0x63666d74, kFileLengthFrames = 0x2366726d; // 'ffmt' 'cfmt' '#frm'
        AudioStreamBasicDescription in{};
        std::uint32_t bytes = sizeof(in);
        if (ExtAudioFileGetProperty(s->m_ext, kFileDataFormat, &bytes, &in) != 0 || in.mChannelsPerFrame < 1 || in.mChannelsPerFrame > 8 || in.mSampleRate < 1) { return nullptr; }
        const std::uint32_t ch = in.mChannelsPerFrame;
        AudioStreamBasicDescription f32{in.mSampleRate, 0x6c70636d, 1 | 8, 4 * ch, 1, 4 * ch, ch, 32, 0};
        if (ExtAudioFileSetProperty(s->m_ext, kClientDataFormat, sizeof(f32), &f32) != 0) { return nullptr; }
        s->m_rate = int(in.mSampleRate + 0.5), s->m_channels = int(ch);
        std::int64_t frames = 0;
        bytes = sizeof(frames);
        if (ExtAudioFileGetProperty(s->m_ext, kFileLengthFrames, &bytes, &frames) == 0 && frames > 0) { s->m_frames = std::uint64_t(frames); }
        return s;
    }
    ~AppleAudioStream() override {
        if (m_ext) { ExtAudioFileDispose(m_ext); }
        if (m_af) { AudioFileClose(m_af); }
    }
    int SampleRate() const override { return m_rate; }
    int Channels() const override { return m_channels; }
    std::uint64_t Frames() const override { return m_frames; }
    std::size_t Read(float* out, std::size_t frames) override {
        std::uint32_t n = std::uint32_t(std::min<std::size_t>(frames, 1u << 20));
        AudioBufferList list{1, {{std::uint32_t(m_channels), n * 4u * std::uint32_t(m_channels), out}}};
        if (ExtAudioFileRead(m_ext, &n, &list) != 0) { return 0; }
        return n;
    }
    bool Seek(std::uint64_t frame) override { return ExtAudioFileSeek(m_ext, std::int64_t(frame)) == 0; }

private:
    AppleAudioStream() = default;
    static OSStatus ReadProc(void* c, std::int64_t at, std::uint32_t n, void* out, std::uint32_t* got) {
        const ByteBuffer& s = *static_cast<AppleAudioStream*>(c)->m_file;
        const std::size_t from = std::size_t(std::max<std::int64_t>(at, 0)), count = from < s.size() ? std::min<std::size_t>(n, s.size() - from) : 0;
        if (count) { std::memcpy(out, s.data() + from, count); }
        *got = std::uint32_t(count);
        return 0;
    }
    static std::int64_t SizeProc(void* c) { return std::int64_t(static_cast<AppleAudioStream*>(c)->m_file->size()); }
    std::shared_ptr<const ByteBuffer> m_file;
    AudioFileID m_af = nullptr;
    ExtAudioFileRef m_ext = nullptr;
    int m_rate = 0, m_channels = 0;
    std::uint64_t m_frames = 0;
};

std::unique_ptr<IAudioStream> AppleImageCodecs::OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const {
    auto s = AppleAudioStream::Open(std::move(file));
    if (!s && error) { *error = "AudioToolbox cannot open it"; }
    return s;
}
#elif defined(_WIN32)
class WicImageCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {"webp", "heic", "heif", "avif", "jxl", "tiff", "tif", "jxr"}; }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        if (file.empty() || file.size() > 0x7fffffffu) { return Fail(error, "empty or too large"); }
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // (S_FALSE / RPC_E_CHANGED_MODE: already set up)
        std::optional<ImageRgba8> out;
        IWICImagingFactory* factory = nullptr;
        IStream* stream = SHCreateMemStream(reinterpret_cast<const BYTE*>(file.data()), UINT(file.size()));
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICBitmapSource* rgba = nullptr;
        if (stream && SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame, &rgba))) { // straight (not premultiplied) RGBA
            UINT w = 0, h = 0;
            rgba->GetSize(&w, &h);
            if (w > 0 && h > 0 && w <= 16384 && h <= 16384) {
                ImageRgba8 img;
                img.width = int(w), img.height = int(h);
                img.rgba.resize(std::size_t(w) * h * 4);
                if (SUCCEEDED(rgba->CopyPixels(nullptr, w * 4, UINT(img.rgba.size()), img.rgba.data()))) { out = std::move(img); }
            }
        }
        if (rgba) { rgba->Release(); }
        if (frame) { frame->Release(); }
        if (decoder) { decoder->Release(); }
        if (factory) { factory->Release(); }
        if (stream) { stream->Release(); }
        if (SUCCEEDED(init)) { CoUninitialize(); }
        if (!out) { return Fail(error, "WIC cannot decode it (a codec extension may be missing)"); }
        return out;
    }

    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }

    // Audio through Media Foundation's Source Reader (AAC / M4A, MP3, WMA, FLAC, ALAC, WAV...), as 32-bit float PCM.
    std::vector<std::string> AudioFormats() const override { return {"m4a", "aac", "mp3", "wav", "flac", "caf", "aiff"}; }

    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        auto fail = [&](const char* why) -> std::optional<AudioPcm> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        if (file.empty() || file.size() > 0x7fffffffu) { return fail("empty or too large"); }
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        std::optional<AudioPcm> out;
        IStream* stream = SHCreateMemStream(reinterpret_cast<const BYTE*>(file.data()), UINT(file.size()));
        IMFByteStream* bytes = nullptr;
        IMFSourceReader* reader = nullptr;
        IMFMediaType* want = nullptr;
        IMFMediaType* got = nullptr;
        if (started && stream && SUCCEEDED(MFCreateMFByteStreamOnStream(stream, &bytes)) && SUCCEEDED(MFCreateSourceReaderFromByteStream(bytes, nullptr, &reader)) &&
            SUCCEEDED(MFCreateMediaType(&want)) && SUCCEEDED(want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) && SUCCEEDED(want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float)) &&
            SUCCEEDED(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE)) &&
            SUCCEEDED(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE)) &&
            SUCCEEDED(reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, want)) &&
            SUCCEEDED(reader->GetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &got))) {
            UINT32 channels = 0, rate = 0;
            got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
            got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
            if (channels >= 1 && channels <= 8 && rate >= 8000 && rate <= 384000) {
                AudioPcm pcm;
                pcm.channels = int(channels), pcm.sampleRate = int(rate);
                const std::size_t maxSamples = std::size_t(std::max(maxSeconds, 0.0) * rate) * channels;
                for (;;) {
                    DWORD flags = 0;
                    IMFSample* sample = nullptr;
                    if (FAILED(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, nullptr, &flags, nullptr, &sample))) { break; }
                    if (sample) {
                        IMFMediaBuffer* buffer = nullptr;
                        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer))) {
                            BYTE* data = nullptr;
                            DWORD length = 0;
                            if (SUCCEEDED(buffer->Lock(&data, nullptr, &length))) {
                                const float* f = reinterpret_cast<const float*>(data);
                                pcm.samples.insert(pcm.samples.end(), f, f + length / sizeof(float));
                                buffer->Unlock();
                            }
                            buffer->Release();
                        }
                        sample->Release();
                    }
                    if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) || pcm.samples.size() >= maxSamples) { break; }
                }
                pcm.samples.resize(std::min(pcm.samples.size(), maxSamples) / channels * channels);
                if (!pcm.samples.empty()) { out = std::move(pcm); }
            }
        }
        if (got) { got->Release(); }
        if (want) { want->Release(); }
        if (reader) { reader->Release(); }
        if (bytes) { bytes->Release(); }
        if (stream) { stream->Release(); }
        if (started) { MFShutdown(); }
        if (SUCCEEDED(init)) { CoUninitialize(); }
        return out ? out : fail("Media Foundation cannot decode it");
    }

    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        if (!file) { return nullptr; }
        auto pcm = DecodeAudio(*file, error, 3600.0);
        return pcm ? std::make_unique<PcmStream>(std::move(*pcm)) : nullptr;
    }
};
#endif

#if defined(MACRO_DLOPEN_CODECS)
#include "PosixCodecs.inc"
#endif
} // namespace

#if defined(__wasi__)
// The browser: WebP / AVIF (and animated GIF / PNG, but the built-in decoders take those) through the page's
// ImageDecoder (WebCodecs; apps/web/macro_web.js imports image_decode_*). Asynchronous only: DecodeImage refuses.
extern "C" {
__attribute__((import_module("macro"), import_name("image_decode_start"))) int macro_image_decode_start(const void* data, int size, const char* type, int typeLength);
__attribute__((import_module("macro"), import_name("image_decode_state"))) int macro_image_decode_state(int h); // 0 working, 1 done, 2 failed
__attribute__((import_module("macro"), import_name("image_decode_info"))) void macro_image_decode_info(int h, std::int32_t* out4); // width, height, frames, loops
__attribute__((import_module("macro"), import_name("image_decode_frame"))) int macro_image_decode_frame(int h, int frame, void* rgba, int capacity); // its ms
__attribute__((import_module("macro"), import_name("image_decode_free"))) void macro_image_decode_free(int h);
}
class BrowserImageDecode final : public IMediaCodecs::AsyncImageDecode {
public:
    BrowserImageDecode(int h, std::size_t maxBytes) : m_h(h), m_max(maxBytes) {}
    ~BrowserImageDecode() override { macro_image_decode_free(m_h); }
    bool Done() const override { return macro_image_decode_state(m_h) != 0; }
    std::optional<ImageAnimation> Take(std::string* error) override {
        if (macro_image_decode_state(m_h) != 1) { if (error) { *error = "the browser cannot decode this image"; } return std::nullopt; }
        std::int32_t info[4] = {};
        macro_image_decode_info(m_h, info);
        const std::size_t frameBytes = std::size_t(std::max(0, info[0])) * std::size_t(std::max(0, info[1])) * 4;
        if (frameBytes == 0 || info[2] <= 0 || frameBytes * std::size_t(info[2]) > m_max) { if (error) { *error = "empty or too large"; } return std::nullopt; }
        ImageAnimation a;
        a.width = info[0], a.height = info[1], a.loops = std::max(0, info[3]);
        a.frames.resize(std::size_t(info[2]));
        for (int i = 0; i < info[2]; ++i) {
            a.frames[std::size_t(i)].rgba.resize(frameBytes);
            a.frames[std::size_t(i)].durationMs = std::max(10, macro_image_decode_frame(m_h, i, a.frames[std::size_t(i)].rgba.data(), int(frameBytes)));
        }
        return a;
    }
private:
    int m_h;
    std::size_t m_max;
};
class BrowserImageCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return {"webp", "avif"}; }
    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte>, std::string* error) const override { return Fail(error, "decoded asynchronously in the browser"); }
    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }
    std::unique_ptr<AsyncImageDecode> StartDecodeAnimation(std::span<const std::byte> file, std::size_t maxBytes) const override {
        const std::string format = SniffImageFormat(file);
        if (format != "webp" && format != "avif") { return nullptr; }
        const std::string type = "image/" + format;
        const int h = macro_image_decode_start(file.data(), int(file.size()), type.data(), int(type.size()));
        return h > 0 ? std::make_unique<BrowserImageDecode>(h, maxBytes) : nullptr;
    }
};
#endif

std::unique_ptr<IMediaCodecs> CreatePlatformCodecs() {
#if defined(__APPLE__)
    return std::make_unique<AppleImageCodecs>();
#elif defined(_WIN32)
    return std::make_unique<WicImageCodecs>();
#elif defined(__wasi__)
    return std::make_unique<BrowserImageCodecs>();
#else
    return nullptr;
#endif
}

std::unique_ptr<IAudioStream> MakePcmStream(AudioPcm pcm) { return std::make_unique<PcmStream>(std::move(pcm)); }

#if defined(MACRO_DLOPEN_CODECS)
/// Opens the system codec libraries on first use instead of at start-up: libavif alone drags in the AV1 encoders
/// (aom, rav1e, SVT-AV1), abseil and more - ~80 ms and tens of MB mapped before the first frame, for games that may
/// never decode a WebP. Until then it lists the formats it could handle; a missing library fails the decode and the
/// next layer takes it, as before.
class LazyPosixCodecs final : public IMediaCodecs {
public:
    std::vector<std::string> ImageFormats() const override { return Loaded() ? Get()->ImageFormats() : std::vector<std::string>{"webp", "avif", "jxl"}; }
    std::vector<std::string> AudioFormats() const override { return Loaded() ? Get()->AudioFormats() : std::vector<std::string>{"ogg", "opus", "m4a"}; }
    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        const IMediaCodecs* c = Get();
        return c ? c->DecodeImage(file, error) : Fail(error, "no system image codec libraries");
    }
    std::optional<ImageAnimation> DecodeAnimation(std::span<const std::byte> file, std::string* error, std::size_t maxBytes) const override {
        const IMediaCodecs* c = Get();
        if (!c) { if (error) { *error = "no system image codec libraries"; } return std::nullopt; }
        return c->DecodeAnimation(file, error, maxBytes);
    }
    ByteBuffer EncodeImage(const ImageRgba8& image, std::string_view format) const override { const IMediaCodecs* c = Get(); return c ? c->EncodeImage(image, format) : ByteBuffer{}; }
    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        const IMediaCodecs* c = Get();
        if (!c) { if (error) { *error = "no system audio codec libraries"; } return std::nullopt; }
        return c->DecodeAudio(file, error, maxSeconds);
    }
    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        const IMediaCodecs* c = Get();
        if (!c) { if (error) { *error = "no system audio codec libraries"; } return nullptr; }
        return c->OpenAudio(std::move(file), error);
    }
    std::unique_ptr<IVideoStream> OpenVideo(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        const IMediaCodecs* c = Get();
        return c ? c->OpenVideo(std::move(file), error) : IMediaCodecs::OpenVideo(std::move(file), error);
    }

private:
    bool Loaded() const { return m_loaded.load(std::memory_order_acquire); }
    const IMediaCodecs* Get() const {
        std::call_once(m_once, [this] {
            auto posix = std::make_unique<PosixCodecs>();
            if (posix->Any()) { m_codecs = std::move(posix); }
            m_loaded.store(true, std::memory_order_release);
        });
        return m_codecs.get();
    }
    mutable std::once_flag m_once;
    mutable std::unique_ptr<IMediaCodecs> m_codecs;
    mutable std::atomic<bool> m_loaded{false};
};
#endif

std::unique_ptr<IMediaCodecs> CreateLibraryCodecs() {
#if defined(MACRO_DLOPEN_CODECS)
    if (std::getenv("MACRO_EAGER_CODECS")) { // (the old behaviour: open them now)
        auto posix = std::make_unique<PosixCodecs>();
        if (!posix->Any()) { return nullptr; }
        return posix;
    }
    return std::make_unique<LazyPosixCodecs>();
#else
    return nullptr;
#endif
}

std::string SniffAudioFormat(std::span<const std::byte> file) {
    auto is = [&](std::size_t offset, std::string_view magic) {
        return file.size() >= offset + magic.size() && std::memcmp(file.data() + offset, magic.data(), magic.size()) == 0;
    };
    auto at = [&](std::size_t i) { return i < file.size() ? std::uint8_t(file[i]) : std::uint8_t(0); };
    if (is(0, "RIFF") && is(8, "WAVE")) { return "wav"; }
    if (is(0, "fLaC")) { return "flac"; }
    if (is(0, "ID3") || (at(0) == 0xFF && (at(1) & 0xE0) == 0xE0 && (at(1) & 0x06) != 0)) { return "mp3"; } // ID3 tag or an MPEG audio frame
    if (is(0, "OggS")) { return "ogg"; }
    if (is(4, "ftyp")) { return "m4a"; }
    if (is(0, "caff")) { return "caf"; }
    if (is(0, "FORM") && (is(8, "AIFF") || is(8, "AIFC"))) { return "aiff"; }
    if (at(0) == 0xFF && (at(1) & 0xF6) == 0xF0) { return "aac"; } // ADTS
    return {};
}

std::string SniffImageFormat(std::span<const std::byte> file) {
    auto at = [&](std::size_t i) { return i < file.size() ? std::uint8_t(file[i]) : std::uint8_t(0); };
    auto is = [&](std::size_t offset, std::string_view magic) {
        if (file.size() < offset + magic.size()) { return false; }
        return std::memcmp(file.data() + offset, magic.data(), magic.size()) == 0;
    };
    if (is(0, "\x89PNG")) { return "png"; }
    if (at(0) == 0xFF && at(1) == 0xD8 && at(2) == 0xFF) { return "jpg"; }
    if (is(0, "GIF8")) { return "gif"; }
    if (is(0, "BM")) { return "bmp"; }
    if (is(0, "RIFF") && is(8, "WEBP")) { return "webp"; }
    if (is(4, "ftyp")) { // ISO media: the brand says which
        if (is(8, "avif") || is(8, "avis")) { return "avif"; }
        if (is(8, "heic") || is(8, "heix") || is(8, "heim") || is(8, "heis") || is(8, "hevc") || is(8, "mif1") || is(8, "msf1")) { return "heic"; }
    }
    if ((at(0) == 0xFF && at(1) == 0x0A) || is(4, "JXL ")) { return "jxl"; }
    if (is(0, "II*") || is(0, "MM\x00*")) { return "tiff"; }
    if (is(4, "jP  ") || (at(0) == 0xFF && at(1) == 0x4F && at(2) == 0xFF && at(3) == 0x51)) { return "jp2"; }
    if (is(0, "\xABKTX 20")) { return "ktx2"; }
    if (is(0, "8BPS")) { return "psd"; }
    if (is(0, "qoif")) { return "qoi"; }
    if (at(0) == 0x76 && at(1) == 0x2F && at(2) == 0x31 && at(3) == 0x01) { return "exr"; }
    if (is(0, "#?RADIANCE") || is(0, "#?RGBE")) { return "hdr"; }
    if (at(0) == 'P' && at(1) >= '1' && at(1) <= '6') { return "pnm"; }
    return {};
}

} // namespace macro
