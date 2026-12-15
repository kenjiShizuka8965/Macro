// Linux (and other non-Apple POSIX) system codecs, loaded at run time with dlopen so there is nothing to link or
// ship: libwebp (WebP), libavif (AVIF), libjxl (JPEG XL) and libopus (Opus in Ogg). A library that is missing just
// leaves its format to the next layer. Included by PlatformCodecs.cpp.

class PosixCodecs final : public IMediaCodecs {
    struct Lib {
        void* handle = nullptr;
        explicit Lib(std::initializer_list<const char*> names) {
            for (const char* n : names) {
                if ((handle = dlopen(n, RTLD_NOW | RTLD_LOCAL))) { break; }
            }
        }
        template <typename F> F Get(const char* name) const { return handle ? reinterpret_cast<F>(dlsym(handle, name)) : nullptr; }
    };
    Lib m_webp{"libwebp.so.7", "libwebp.so", "/opt/homebrew/lib/libwebp.dylib", "/usr/local/lib/libwebp.dylib"};
    Lib m_avif{"libavif.so.16", "libavif.so", "/opt/homebrew/lib/libavif.16.dylib", "/usr/local/lib/libavif.16.dylib"};
    Lib m_jxl{"libjxl.so.0.11", "libjxl.so.0.10", "libjxl.so.0.9", "libjxl.so.0.8", "libjxl.so.0.7", "libjxl.so", "/opt/homebrew/lib/libjxl.dylib"};
    Lib m_opus{"libopus.so.0", "libopus.so", "/opt/homebrew/lib/libopus.0.dylib", "/usr/local/lib/libopus.0.dylib"};

    static bool SizeOk(int w, int h) { return w > 0 && h > 0 && w <= 16384 && h <= 16384; }

    std::optional<ImageRgba8> Webp(std::span<const std::byte> file, std::string* error) const {
        auto decode = m_webp.Get<std::uint8_t* (*)(const std::uint8_t*, std::size_t, int*, int*)>("WebPDecodeRGBA");
        auto release = m_webp.Get<void (*)(void*)>("WebPFree");
        if (!decode) { return Fail(error, "libwebp is not installed"); }
        int w = 0, h = 0;
        std::uint8_t* px = decode(reinterpret_cast<const std::uint8_t*>(file.data()), file.size(), &w, &h);
        if (!px) { return Fail(error, "libwebp cannot decode it"); }
        std::optional<ImageRgba8> out;
        if (SizeOk(w, h)) {
            ImageRgba8 img;
            img.width = w, img.height = h;
            img.rgba.assign(px, px + std::size_t(w) * std::size_t(h) * 4);
            out = std::move(img);
        }
        if (release) { release(px); } else { std::free(px); }
        return out ? out : Fail(error, "WebP image size out of range");
    }

    // libavif 1.x (soname 16): avifRGBImage's layout below is that ABI.
    struct AvifRgb {
        std::uint32_t width, height, depth;
        int format, chromaUpsampling, chromaDownsampling, avoidLibYUV, ignoreAlpha, alphaPremultiplied, isFloat, maxThreads;
        std::uint8_t* pixels;
        std::uint32_t rowBytes;
    };
    std::optional<ImageRgba8> Avif(std::span<const std::byte> file, std::string* error) const {
        auto version = m_avif.Get<const char* (*)()>("avifVersion");
        auto create = m_avif.Get<void* (*)()>("avifDecoderCreate");
        auto destroy = m_avif.Get<void (*)(void*)>("avifDecoderDestroy");
        auto imageCreate = m_avif.Get<void* (*)()>("avifImageCreateEmpty");
        auto imageDestroy = m_avif.Get<void (*)(void*)>("avifImageDestroy");
        auto read = m_avif.Get<int (*)(void*, void*, const std::uint8_t*, std::size_t)>("avifDecoderReadMemory");
        auto defaults = m_avif.Get<void (*)(AvifRgb*, const void*)>("avifRGBImageSetDefaults");
        auto toRgb = m_avif.Get<int (*)(const void*, AvifRgb*)>("avifImageYUVToRGB");
        if (!version || !create || !destroy || !imageCreate || !imageDestroy || !read || !defaults || !toRgb) { return Fail(error, "libavif is not installed"); }
        if (version()[0] != '1') { return Fail(error, "libavif: only version 1.x is supported"); }
        void* decoder = create();
        void* image = imageCreate();
        std::optional<ImageRgba8> out;
        if (decoder && image && read(decoder, image, reinterpret_cast<const std::uint8_t*>(file.data()), file.size()) == 0) {
            AvifRgb rgb{};
            defaults(&rgb, image);
            if (SizeOk(int(rgb.width), int(rgb.height))) {
                ImageRgba8 img;
                img.width = int(rgb.width), img.height = int(rgb.height);
                img.rgba.resize(std::size_t(rgb.width) * rgb.height * 4);
                rgb.depth = 8, rgb.format = 1 /* AVIF_RGB_FORMAT_RGBA */, rgb.pixels = img.rgba.data(), rgb.rowBytes = rgb.width * 4;
                if (toRgb(image, &rgb) == 0) { out = std::move(img); }
            }
        }
        if (image) { imageDestroy(image); }
        if (decoder) { destroy(decoder); }
        return out ? out : Fail(error, "libavif cannot decode it");
    }

    std::optional<ImageRgba8> Jxl(std::span<const std::byte> file, std::string* error) const {
        struct PixelFormat { std::uint32_t channels; int type, endianness; std::size_t align; };
        struct BasicInfo { int haveContainer; std::uint32_t xsize, ysize; std::uint8_t rest[256]; };
        auto create = m_jxl.Get<void* (*)(const void*)>("JxlDecoderCreate");
        auto destroy = m_jxl.Get<void (*)(void*)>("JxlDecoderDestroy");
        auto subscribe = m_jxl.Get<int (*)(void*, int)>("JxlDecoderSubscribeEvents");
        auto input = m_jxl.Get<int (*)(void*, const std::uint8_t*, std::size_t)>("JxlDecoderSetInput");
        auto close = m_jxl.Get<void (*)(void*)>("JxlDecoderCloseInput");
        auto process = m_jxl.Get<int (*)(void*)>("JxlDecoderProcessInput");
        auto info = m_jxl.Get<int (*)(const void*, BasicInfo*)>("JxlDecoderGetBasicInfo");
        auto setOut = m_jxl.Get<int (*)(void*, const PixelFormat*, void*, std::size_t)>("JxlDecoderSetImageOutBuffer");
        if (!create || !destroy || !subscribe || !input || !process || !info || !setOut) { return Fail(error, "libjxl is not installed"); }
        enum { kSuccess = 0, kError = 1, kNeedMoreInput = 2, kNeedImageOutBuffer = 5, kBasicInfo = 0x40, kFullImage = 0x1000 };
        void* d = create(nullptr);
        if (!d) { return Fail(error, "libjxl failed to start"); }
        std::optional<ImageRgba8> out;
        ImageRgba8 img;
        const PixelFormat format{4, 2 /* JXL_TYPE_UINT8 */, 0, 0};
        bool ok = subscribe(d, kBasicInfo | kFullImage) == kSuccess && input(d, reinterpret_cast<const std::uint8_t*>(file.data()), file.size()) == kSuccess;
        if (close) { close(d); }
        for (int guard = 0; ok && guard < 64; ++guard) {
            const int status = process(d);
            if (status == kBasicInfo) {
                BasicInfo bi{};
                ok = info(d, &bi) == kSuccess && SizeOk(int(bi.xsize), int(bi.ysize));
                img.width = int(bi.xsize), img.height = int(bi.ysize);
            } else if (status == kNeedImageOutBuffer) {
                img.rgba.resize(std::size_t(img.width) * std::size_t(img.height) * 4);
                ok = !img.rgba.empty() && setOut(d, &format, img.rgba.data(), img.rgba.size()) == kSuccess;
            } else if (status == kFullImage) {
                out = std::move(img);
                break;
            } else if (status == kSuccess || status == kError || status == kNeedMoreInput) {
                break;
            }
        }
        destroy(d);
        return out ? out : Fail(error, "libjxl cannot decode it");
    }

    /// Ogg Opus: the Ogg pages' packets (OpusHead, OpusTags, then audio) through libopus at 48 kHz.
    std::optional<AudioPcm> Opus(std::span<const std::byte> file, std::string* error, double maxSeconds) const {
        auto fail = [&](const char* why) -> std::optional<AudioPcm> {
            if (error) { *error = why; }
            return std::nullopt;
        };
        auto create = m_opus.Get<void* (*)(std::int32_t, int, int*)>("opus_decoder_create");
        auto destroy = m_opus.Get<void (*)(void*)>("opus_decoder_destroy");
        auto decode = m_opus.Get<int (*)(void*, const std::uint8_t*, std::int32_t, float*, int, int)>("opus_decode_float");
        if (!create || !destroy || !decode) { return fail("libopus is not installed"); }
        const auto* b = reinterpret_cast<const std::uint8_t*>(file.data());
        std::vector<std::vector<std::uint8_t>> packets;
        std::vector<std::uint8_t> packet;
        std::uint64_t granule = 0; // the last page's: samples (48 kHz) to the end, pre-skip included
        for (std::size_t at = 0; at + 27 <= file.size();) {
            if (std::memcmp(b + at, "OggS", 4) != 0) { return fail("not an Ogg stream"); }
            std::uint64_t g = 0;
            for (int k = 7; k >= 0; --k) { g = g << 8 | b[at + 6 + std::size_t(k)]; }
            if (g != ~0ull) { granule = g; }
            const std::size_t segments = b[at + 26];
            if (at + 27 + segments > file.size()) { break; }
            std::size_t body = at + 27 + segments;
            for (std::size_t s = 0; s < segments; ++s) {
                const std::size_t len = b[at + 27 + s];
                if (body + len > file.size()) { return fail("truncated Ogg page"); }
                packet.insert(packet.end(), b + body, b + body + len);
                body += len;
                if (len < 255) { packets.push_back(std::move(packet)), packet.clear(); }
            }
            at = body;
            if (packets.size() > 1000000) { return fail("too many Ogg packets"); }
        }
        if (packets.size() < 2 || packets[0].size() < 19 || std::memcmp(packets[0].data(), "OpusHead", 8) != 0) { return fail("not an Ogg Opus stream"); }
        const int channels = packets[0][9], family = packets[0][18];
        const int preSkip = packets[0][10] | packets[0][11] << 8;
        if (channels < 1 || channels > 2 || family > 1) { return fail("Opus: only mono / stereo streams"); }
        int err = 0;
        void* dec = create(48000, channels, &err);
        if (!dec || err != 0) { return fail("libopus failed to start"); }
        AudioPcm pcm;
        pcm.sampleRate = 48000, pcm.channels = channels;
        std::vector<float> frame(5760 * std::size_t(channels));
        const std::size_t maxFrames = std::size_t(std::max(maxSeconds, 0.0) * 48000.0);
        for (std::size_t p = 2; p < packets.size() && pcm.Frames() < maxFrames + std::size_t(preSkip); ++p) {
            const int n = decode(dec, packets[p].data(), std::int32_t(packets[p].size()), frame.data(), 5760, 0);
            if (n < 0) { destroy(dec); return fail("libopus: corrupt packet"); }
            pcm.samples.insert(pcm.samples.end(), frame.begin(), frame.begin() + std::ptrdiff_t(n) * channels);
        }
        destroy(dec);
        const std::size_t skip = std::min<std::size_t>(std::size_t(preSkip) * std::size_t(channels), pcm.samples.size());
        pcm.samples.erase(pcm.samples.begin(), pcm.samples.begin() + std::ptrdiff_t(skip));
        if (granule > std::uint64_t(preSkip)) { // end trim: the encoder's padding after the last real sample
            const std::size_t frames = std::size_t(granule - std::uint64_t(preSkip));
            if (frames < pcm.Frames()) { pcm.samples.resize(frames * std::size_t(channels)); }
        }
        return pcm;
    }

    /// Music from a fully decoded Opus file (Opus files are small; decoding is fast).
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

public:
    bool Any() const { return m_webp.handle || m_avif.handle || m_jxl.handle || m_opus.handle; }

    std::vector<std::string> ImageFormats() const override {
        std::vector<std::string> f;
        if (m_webp.handle) { f.push_back("webp"); }
        if (m_avif.handle) { f.push_back("avif"); }
        if (m_jxl.handle) { f.push_back("jxl"); }
        return f;
    }
    std::vector<std::string> AudioFormats() const override { return m_opus.handle ? std::vector<std::string>{"ogg", "opus"} : std::vector<std::string>{}; }

    std::optional<ImageRgba8> DecodeImage(std::span<const std::byte> file, std::string* error) const override {
        const std::string format = SniffImageFormat(file);
        if (file.empty() || file.size() > 0x7fffffffu) { return Fail(error, "empty or too large"); }
        if (format == "webp") { return Webp(file, error); }
        if (format == "avif") { return Avif(file, error); }
        if (format == "jxl") { return Jxl(file, error); }
        return Fail(error, "not a format the system libraries decode here");
    }
    ByteBuffer EncodeImage(const ImageRgba8&, std::string_view) const override { return {}; }
    std::optional<AudioPcm> DecodeAudio(std::span<const std::byte> file, std::string* error, double maxSeconds) const override {
        return Opus(file, error, maxSeconds);
    }
    std::unique_ptr<IAudioStream> OpenAudio(std::shared_ptr<const ByteBuffer> file, std::string* error) const override {
        if (!file) { return nullptr; }
        auto pcm = Opus(*file, error, 3600.0);
        return pcm ? std::make_unique<PcmStream>(std::move(*pcm)) : nullptr;
    }
};
