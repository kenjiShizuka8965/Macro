// Video through the system's FFmpeg (libavcodec + libswscale), loaded with dlopen (user decision 15 Dec: not shipped
// or linked; missing = no video). Our own MP4 demuxer feeds packets, so only a handful of FFmpeg functions and the
// leading fields of AVPacket / AVCodecParameters / AVFrame are used - fields that have kept their place across
// libavcodec 58-62 (FFmpeg 4-8); other majors are refused (Firefox's FFmpegLibWrapper does the same per major).
// Hardware decoders FFmpeg exposes by name (NVDEC, Quick Sync, V4L2) are tried first; 8-bit 4:2:0 frames go out as
// NV12 (colour made on the GPU), the rest through swscale to RGBA. The hwaccel + zero-copy path (frames staying in
// GPU memory) is docs/research/HardwareVideo.md section 4.
// Included by PlatformCodecs.cpp inside PosixCodecs (needs Lib, Mp4Demux).

struct AvPacketHead { void* buf; std::int64_t pts, dts; std::uint8_t* data; int size, streamIndex, flags; };
struct AvParamsHead { int codecType, codecId; std::uint32_t codecTag; std::uint8_t* extradata; int extradataSize; };
struct AvFrameHead { std::uint8_t* data[8]; int linesize[8]; std::uint8_t** extended; int width, height, samples, format; };

struct Ffmpeg {
    Lib avcodec{"libavcodec.so.62", "libavcodec.so.61", "libavcodec.so.60", "libavcodec.so.59", "libavcodec.so.58",
                "/opt/homebrew/lib/libavcodec.dylib", "/usr/local/lib/libavcodec.dylib"};
    Lib avutil{"libavutil.so.60", "libavutil.so.59", "libavutil.so.58", "libavutil.so.57", "libavutil.so.56",
               "/opt/homebrew/lib/libavutil.dylib", "/usr/local/lib/libavutil.dylib"};
    Lib swscale{"libswscale.so.9", "libswscale.so.8", "libswscale.so.7", "libswscale.so.6", "libswscale.so.5",
                "/opt/homebrew/lib/libswscale.dylib", "/usr/local/lib/libswscale.dylib"};
    unsigned (*version)() = avcodec.Get<unsigned (*)()>("avcodec_version");
    void* (*findDecoder)(const char*) = avcodec.Get<void* (*)(const char*)>("avcodec_find_decoder_by_name");
    void* (*allocContext)(const void*) = avcodec.Get<void* (*)(const void*)>("avcodec_alloc_context3");
    void (*freeContext)(void**) = avcodec.Get<void (*)(void**)>("avcodec_free_context");
    void* (*allocParams)() = avcodec.Get<void* (*)()>("avcodec_parameters_alloc");
    void (*freeParams)(void**) = avcodec.Get<void (*)(void**)>("avcodec_parameters_free");
    int (*paramsToContext)(void*, const void*) = avcodec.Get<int (*)(void*, const void*)>("avcodec_parameters_to_context");
    int (*open)(void*, const void*, void*) = avcodec.Get<int (*)(void*, const void*, void*)>("avcodec_open2");
    int (*sendPacket)(void*, const void*) = avcodec.Get<int (*)(void*, const void*)>("avcodec_send_packet");
    int (*receiveFrame)(void*, void*) = avcodec.Get<int (*)(void*, void*)>("avcodec_receive_frame");
    void (*flush)(void*) = avcodec.Get<void (*)(void*)>("avcodec_flush_buffers");
    void* (*packetAlloc)() = avcodec.Get<void* (*)()>("av_packet_alloc");
    void (*packetFree)(void**) = avcodec.Get<void (*)(void**)>("av_packet_free");
    int (*newPacket)(void*, int) = avcodec.Get<int (*)(void*, int)>("av_new_packet");
    void (*packetUnref)(void*) = avcodec.Get<void (*)(void*)>("av_packet_unref");
    void* (*frameAlloc)() = avutil.Get<void* (*)()>("av_frame_alloc");
    void (*frameFree)(void**) = avutil.Get<void (*)(void**)>("av_frame_free");
    void* (*malloc)(std::size_t) = avutil.Get<void* (*)(std::size_t)>("av_mallocz");
    void* (*swsGet)(void*, int, int, int, int, int, int, int, void*, void*, const double*) =
        swscale.Get<void* (*)(void*, int, int, int, int, int, int, int, void*, void*, const double*)>("sws_getCachedContext");
    int (*swsScale)(void*, const std::uint8_t* const*, const int*, int, int, std::uint8_t* const*, const int*) =
        swscale.Get<int (*)(void*, const std::uint8_t* const*, const int*, int, int, std::uint8_t* const*, const int*)>("sws_scale");
    void (*swsFree)(void*) = swscale.Get<void (*)(void*)>("sws_freeContext");
    const int* (*swsCoefficients)(int) = swscale.Get<const int* (*)(int)>("sws_getCoefficients");
    int (*swsColour)(void*, const int*, int, const int*, int, int, int, int) =
        swscale.Get<int (*)(void*, const int*, int, const int*, int, int, int, int)>("sws_setColorspaceDetails");
    void (*logLevel)(int) = avutil.Get<void (*)(int)>("av_log_set_level");
    /// AVOptions by name: the decoder's VUI colour ("colorspace", "color_range") without depending on struct layouts.
    int (*optGetInt)(void*, const char*, int, std::int64_t*) = avutil.Get<int (*)(void*, const char*, int, std::int64_t*)>("av_opt_get_int");
    Ffmpeg() { if (logLevel) { logLevel(16 /* AV_LOG_ERROR: no banners on stderr */); } }
    bool Ready() const {
        if (!version || !findDecoder || !allocContext || !freeContext || !allocParams || !freeParams || !paramsToContext || !open || !sendPacket ||
            !receiveFrame || !flush || !packetAlloc || !packetFree || !newPacket || !packetUnref || !frameAlloc || !frameFree || !malloc || !swsGet ||
            !swsScale || !swsFree) {
            return false;
        }
        const unsigned major = version() >> 16;
        return major >= 58 && major <= 62;
    }
};

class FfmpegVideoStream final : public IVideoStream {
public:
    static std::unique_ptr<IVideoStream> Open(const Ffmpeg& ff, std::shared_ptr<const ByteBuffer> file, std::string* error) {
        auto fail = [&](std::string why) -> std::unique_ptr<IVideoStream> {
            if (error) { *error = std::move(why); }
            return nullptr;
        };
        if (!ff.Ready()) { return fail("no usable system FFmpeg (libavcodec 58-62 + libswscale)"); }
        auto s = std::unique_ptr<FfmpegVideoStream>(new FfmpegVideoStream(ff, std::move(file)));
        std::string why;
        if (!DemuxMp4(*s->m_file, s->m_track, why)) { return fail(why); }
        // By name (AVCodecID values move between majors). Hardware decoders that need no device set up from us come
        // first - NVDEC (_cuvid), Intel Quick Sync (_qsv), V4L2 memory-to-memory (ARM boards) - all hand back NV12
        // in system memory, which the NV12 path uploads as it is. One that will not open (no such GPU, no driver)
        // falls through to the software decoders: dav1d first for AV1, then FFmpeg's own.
        // MACRO_VIDEO_SOFTWARE=1 skips the hardware ones.
        const std::string& c = s->m_track.codec;
        std::vector<std::pair<std::string, bool>> names; // (decoder, hardware)
        const char* soft = std::getenv("MACRO_VIDEO_SOFTWARE");
        if (!(soft && *soft == '1')) {
            for (const char* suffix : {"_cuvid", "_qsv", "_v4l2m2m"}) { names.emplace_back(c + suffix, true); }
        }
        if (c == "av1") { names.emplace_back("libdav1d", false), names.emplace_back("libaom-av1", false); }
        names.emplace_back(c, false);
        s->m_candidates = std::move(names);
        if (!s->OpenFrom(0)) { return fail("FFmpeg could not open a " + c + " decoder" + (s->m_tried.empty() ? "" : " (tried " + s->m_tried + ")")); }
        s->m_packet = ff.packetAlloc(), s->m_frame = ff.frameAlloc();
        if (!s->m_packet || !s->m_frame) { return fail("FFmpeg: out of memory"); }
        return s;
    }
    ~FfmpegVideoStream() override {
        if (m_sws) { m_ff.swsFree(m_sws); }
        if (m_frame) { m_ff.frameFree(&m_frame); }
        if (m_packet) { m_ff.packetFree(&m_packet); }
        if (m_ctx) { m_ff.freeContext(&m_ctx); }
    }
    int Width() const override { return m_track.width; }
    int Height() const override { return m_track.height; }
    std::int64_t DurationUs() const override { return m_track.timescale ? m_track.duration * 1000000 / m_track.timescale : 0; }
    std::string Codec() const override { return m_track.codec; }
    std::string Decoder() const override { return "ffmpeg " + m_decoderName + (m_hardware ? " (system, hardware)" : " (system, software)"); }
    std::string Error() const override { return m_error; }

    bool Next(VideoFrame& out) override {
        for (int guard = 0; guard < 4096; ++guard) {
            const int got = m_ff.receiveFrame(m_ctx, m_frame);
            if (got >= 0) { ++m_frames; return Convert(out); }
            if (got != -11 /* AVERROR(EAGAIN) */) { // end of stream or an error
                if (got != kAvEof && Fallback()) { continue; }
                return false;
            }
            if (m_next < m_track.samples.size()) {
                const Mp4Sample& smp = m_track.samples[m_next++];
                if (m_ff.newPacket(m_packet, int(smp.size)) < 0) { m_error = "FFmpeg: out of memory"; return false; }
                auto* pkt = static_cast<AvPacketHead*>(m_packet);
                std::memcpy(pkt->data, m_file->data() + smp.offset, smp.size);
                pkt->pts = smp.pts, pkt->dts = smp.dts, pkt->flags = smp.sync ? 1 : 0;
                m_pending.push_back(smp.pts);
                const int sent = m_ff.sendPacket(m_ctx, m_packet);
                m_ff.packetUnref(m_packet);
                if (sent < 0 && sent != -11) {
                    if (Fallback()) { continue; }
                    m_error = "FFmpeg: corrupt video packet";
                    return false;
                }
            } else if (!m_drained) {
                m_ff.sendPacket(m_ctx, nullptr), m_drained = true; // flush: the reordered frames still inside
            } else {
                return false;
            }
        }
        return false;
    }

    bool Seek(std::int64_t us) override {
        const std::int64_t t = m_track.timescale ? us * m_track.timescale / 1000000 : 0;
        std::size_t key = 0;
        for (std::size_t i = 0; i < m_track.samples.size(); ++i) {
            if (m_track.samples[i].sync && m_track.samples[i].pts <= t) { key = i; }
        }
        m_ff.flush(m_ctx);
        m_next = key, m_drained = false, m_pending.clear();
        return true;
    }

private:
    FfmpegVideoStream(const Ffmpeg& ff, std::shared_ptr<const ByteBuffer> file) : m_ff(ff), m_file(std::move(file)) {}

    static constexpr int kAvEof = -541478725; // AVERROR_EOF

    /// Opens the first candidate decoder from `start` on that opens.
    bool OpenFrom(std::size_t start) {
        for (std::size_t i = start; i < m_candidates.size(); ++i) {
            const void* codec = m_ff.findDecoder(m_candidates[i].first.c_str());
            if (!codec) { continue; }
            if (OpenCodec(codec)) { m_candidate = i, m_decoderName = m_candidates[i].first, m_hardware = m_candidates[i].second; return true; }
            m_tried += (m_tried.empty() ? "" : ", ") + m_candidates[i].first;
        }
        return false;
    }

    /// A hardware decoder that opened but fails before its first frame (the wrapper is there, the GPU or driver is
    /// not): the next candidate takes over from the first packet.
    bool Fallback() {
        if (!m_hardware || m_frames > 0) { return false; }
        m_tried += (m_tried.empty() ? "" : ", ") + m_decoderName;
        m_ff.freeContext(&m_ctx), m_ctx = nullptr;
        if (!OpenFrom(m_candidate + 1)) { m_error = "FFmpeg: no decoder worked (tried " + m_tried + ")"; return false; }
        m_next = 0, m_drained = false, m_pending.clear();
        return true;
    }

    /// A context for this decoder with the track's parameters, opened; false (and no context) when it will not open.
    bool OpenCodec(const void* codec) {
        m_ctx = m_ff.allocContext(codec);
        void* par = m_ff.allocParams();
        bool ok = m_ctx && par;
        if (ok) {
            auto* head = static_cast<AvParamsHead*>(par);
            head->codecType = 0 /* AVMEDIA_TYPE_VIDEO */, head->codecId = 0; // (NONE: avcodec_open2 takes the codec's)
            if (!m_track.config.empty()) {
                head->extradata = static_cast<std::uint8_t*>(m_ff.malloc(m_track.config.size() + 64)); // (+ AV_INPUT_BUFFER_PADDING_SIZE)
                if (head->extradata) { std::memcpy(head->extradata, m_track.config.data(), m_track.config.size()), head->extradataSize = int(m_track.config.size()); }
            }
            ok = m_ff.paramsToContext(m_ctx, par) >= 0 && m_ff.open(m_ctx, codec, nullptr) >= 0;
        }
        if (par) { m_ff.freeParams(&par); }
        if (!ok && m_ctx) { m_ff.freeContext(&m_ctx), m_ctx = nullptr; }
        return ok;
    }

    bool Convert(VideoFrame& out) {
        const auto* fr = static_cast<const AvFrameHead*>(m_frame);
        if (fr->width <= 0 || fr->height <= 0 || fr->width > 16384 || fr->height > 16384) { m_error = "bad frame size"; return false; }
        out.width = fr->width, out.height = fr->height;
        // 8-bit 4:2:0 (nearly every H.264 / HEVC / AV1 / VP9 file) goes out as NV12: the planes copied, no colour
        // conversion on the CPU (the renderer does it on the GPU) and 1.5 bytes a pixel instead of 4.
        if (fr->format == 0 /* YUV420P */ || fr->format == 12 /* YUVJ420P */ || fr->format == 23 /* NV12 */) {
            const int w = fr->width, h = fr->height, cw = (w + 1) / 2, ch = (h + 1) / 2;
            out.format = PixelFormat::NV12, out.bt709 = h >= 720, out.fullRange = fr->format == 12; // (guesses where the stream says nothing)
            std::int64_t space = 2, range = 0; // AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED
            if (m_ff.optGetInt && m_ctx) { m_ff.optGetInt(m_ctx, "colorspace", 0, &space), m_ff.optGetInt(m_ctx, "color_range", 0, &range); }
            if (space == 1 || space == 9 || space == 10) { out.bt709 = true; }  // BT.709 (BT.2020 approximated by it: 8-bit 2020 is rare)
            if (space == 5 || space == 6 || space == 7) { out.bt709 = false; } // BT.470BG / SMPTE 170M / 240M: the SD matrix
            if (range == 1 || range == 2) { out.fullRange = range == 2; }     // MPEG (16-235) / JPEG (0-255)
            out.pixels.resize(Nv12Bytes(w, h));
            std::uint8_t* y = out.pixels.data();
            for (int r = 0; r < h; ++r) { std::memcpy(y + std::size_t(r) * w, fr->data[0] + std::size_t(r) * fr->linesize[0], std::size_t(w)); }
            std::uint8_t* uv = y + std::size_t(w) * h;
            for (int r = 0; r < ch; ++r) {
                std::uint8_t* row = uv + std::size_t(r) * cw * 2;
                if (fr->format == 23) { std::memcpy(row, fr->data[1] + std::size_t(r) * fr->linesize[1], std::size_t(cw) * 2); continue; }
                const std::uint8_t* u = fr->data[1] + std::size_t(r) * fr->linesize[1];
                const std::uint8_t* v = fr->data[2] + std::size_t(r) * fr->linesize[2];
                for (int c = 0; c < cw; ++c) { row[2 * c] = u[c], row[2 * c + 1] = v[c]; }
            }
            return FinishFrame(out);
        }
        out.format = PixelFormat::RGBA8;
        m_sws = m_ff.swsGet(m_sws, fr->width, fr->height, fr->format, fr->width, fr->height, 26 /* AV_PIX_FMT_RGBA */, 2 /* SWS_BILINEAR */, nullptr, nullptr, nullptr);
        if (!m_sws) { m_error = "swscale cannot convert this pixel format"; return false; }
        if (m_ff.swsCoefficients && m_ff.swsColour) { // BT.709 for HD, BT.601 for SD (the VUI isn't read yet); limited range in
            const int* c = m_ff.swsCoefficients(fr->height >= 720 ? 1 /* SWS_CS_ITU709 */ : 5 /* SWS_CS_ITU601 */);
            m_ff.swsColour(m_sws, c, 0, c, 1, 0, 1 << 16, 1 << 16);
        }
        out.pixels.resize(std::size_t(fr->width) * std::size_t(fr->height) * 4);
        std::uint8_t* dst[4] = {out.pixels.data(), nullptr, nullptr, nullptr};
        const int stride[4] = {fr->width * 4, 0, 0, 0};
        m_ff.swsScale(m_sws, fr->data, fr->linesize, 0, fr->height, dst, stride);
        return FinishFrame(out);
    }

    bool FinishFrame(VideoFrame& out) {
        // Frames come out in presentation order: the smallest presentation time still pending is this one's.
        std::int64_t pts = 0;
        if (!m_pending.empty()) {
            auto it = std::min_element(m_pending.begin(), m_pending.end());
            pts = *it, m_pending.erase(it);
        }
        out.ptsUs = m_track.timescale ? pts * 1000000 / m_track.timescale : 0;
        return true;
    }

    const Ffmpeg& m_ff;
    std::shared_ptr<const ByteBuffer> m_file;
    Mp4Track m_track;
    void* m_ctx = nullptr;
    void* m_packet = nullptr;
    void* m_frame = nullptr;
    void* m_sws = nullptr;
    std::vector<std::pair<std::string, bool>> m_candidates; ///< (decoder name, hardware), in the order tried
    std::size_t m_candidate = 0;
    std::string m_decoderName, m_tried;
    bool m_hardware = false;
    std::uint64_t m_frames = 0; ///< decoded so far (a hardware decoder only falls back before its first)
    std::size_t m_next = 0;
    bool m_drained = false;
    std::vector<std::int64_t> m_pending;
    std::string m_error;
};

// The AAC soundtrack of an MP4 through the same system FFmpeg (our demuxer's audio track, FFmpeg's native "aac"
// decoder), as interleaved float frames for IAudioStream.
class FfmpegAudioStream final : public IAudioStream {
public:
    static std::unique_ptr<IAudioStream> Open(const Ffmpeg& ff, std::shared_ptr<const ByteBuffer> file, std::string* error) {
        auto fail = [&](std::string why) -> std::unique_ptr<IAudioStream> {
            if (error) { *error = std::move(why); }
            return nullptr;
        };
        if (!ff.Ready()) { return fail("no usable system FFmpeg (libavcodec 58-62)"); }
        auto s = std::unique_ptr<FfmpegAudioStream>(new FfmpegAudioStream(ff, std::move(file)));
        std::string why;
        if (!DemuxMp4(*s->m_file, s->m_track, why, true)) { return fail(why); }
        if (s->m_track.channels <= 0 || s->m_track.sampleRate <= 0 || s->m_track.timescale == 0) { return fail("MP4 audio track without a rate"); }
        const void* codec = ff.findDecoder("aac");
        if (!codec) { return fail("FFmpeg has no aac decoder"); }
        s->m_ctx = ff.allocContext(codec);
        void* par = ff.allocParams();
        if (!s->m_ctx || !par) { return fail("FFmpeg: out of memory"); }
        auto* head = static_cast<AvParamsHead*>(par);
        head->codecType = 1 /* AVMEDIA_TYPE_AUDIO */, head->codecId = 0;
        if (!s->m_track.config.empty()) {
            head->extradata = static_cast<std::uint8_t*>(ff.malloc(s->m_track.config.size() + 64));
            if (head->extradata) { std::memcpy(head->extradata, s->m_track.config.data(), s->m_track.config.size()), head->extradataSize = int(s->m_track.config.size()); }
        }
        const bool ok = ff.paramsToContext(s->m_ctx, par) >= 0 && ff.open(s->m_ctx, codec, nullptr) >= 0;
        ff.freeParams(&par);
        if (!ok) { return fail("FFmpeg could not open the aac decoder"); }
        s->m_packet = ff.packetAlloc(), s->m_frame = ff.frameAlloc();
        if (!s->m_packet || !s->m_frame) { return fail("FFmpeg: out of memory"); }
        return s;
    }
    ~FfmpegAudioStream() override {
        if (m_frame) { m_ff.frameFree(&m_frame); }
        if (m_packet) { m_ff.packetFree(&m_packet); }
        if (m_ctx) { m_ff.freeContext(&m_ctx); }
    }
    int SampleRate() const override { return m_track.sampleRate; }
    int Channels() const override { return m_track.channels; }
    std::uint64_t Frames() const override { return std::uint64_t(m_track.duration) * std::uint64_t(m_track.sampleRate) / m_track.timescale; }

    std::size_t Read(float* out, std::size_t frames) override {
        const std::size_t ch = std::size_t(m_track.channels);
        std::size_t done = 0;
        while (done < frames) {
            if (m_at >= m_buf.size()) {
                m_buf.clear(), m_at = 0;
                if (!Decode()) { break; }
                continue;
            }
            const std::size_t n = std::min((m_buf.size() - m_at) / ch, frames - done);
            std::memcpy(out + done * ch, m_buf.data() + m_at, n * ch * sizeof(float));
            m_at += n * ch, done += n;
        }
        return done;
    }

    bool Seek(std::uint64_t frame) override {
        const std::int64_t t = std::int64_t(frame * m_track.timescale / std::uint64_t(m_track.sampleRate));
        std::size_t key = 0;
        for (std::size_t i = 0; i < m_track.samples.size(); ++i) { if (m_track.samples[i].dts <= t) { key = i; } }
        m_ff.flush(m_ctx);
        m_next = key, m_drained = false, m_buf.clear(), m_at = 0;
        const std::int64_t from = m_track.samples.empty() ? 0 : m_track.samples[key].dts;
        m_skip = std::size_t((t - from) * m_track.sampleRate / std::int64_t(m_track.timescale)); // (into the packet)
        return true;
    }

private:
    FfmpegAudioStream(const Ffmpeg& ff, std::shared_ptr<const ByteBuffer> file) : m_ff(ff), m_file(std::move(file)) {}

    bool Decode() { // the next decoded frame into m_buf (interleaved floats); false at the end
        for (int guard = 0; guard < 4096; ++guard) {
            const int got = m_ff.receiveFrame(m_ctx, m_frame);
            if (got >= 0) { if (Convert()) { return true; } continue; }
            if (got != -11) { return false; }
            if (m_next < m_track.samples.size()) {
                const Mp4Sample& smp = m_track.samples[m_next++];
                if (m_ff.newPacket(m_packet, int(smp.size)) < 0) { return false; }
                auto* pkt = static_cast<AvPacketHead*>(m_packet);
                std::memcpy(pkt->data, m_file->data() + smp.offset, smp.size);
                pkt->pts = smp.pts, pkt->dts = smp.dts, pkt->flags = 1;
                const int sent = m_ff.sendPacket(m_ctx, m_packet);
                m_ff.packetUnref(m_packet);
                if (sent < 0 && sent != -11) { return false; }
            } else if (!m_drained) {
                m_ff.sendPacket(m_ctx, nullptr), m_drained = true;
            } else {
                return false;
            }
        }
        return false;
    }

    bool Convert() { // FLTP / FLT / S16 / S16P -> interleaved float, the seek's leftover skipped
        const auto* fr = static_cast<const AvFrameHead*>(m_frame);
        const int n = fr->samples, ch = m_track.channels;
        if (n <= 0 || ch <= 0 || ch > 8) { return false; }
        m_buf.resize(std::size_t(n) * std::size_t(ch));
        for (int i = 0; i < n; ++i) {
            for (int c = 0; c < ch; ++c) {
                float v = 0;
                switch (fr->format) {
                    case 8: v = reinterpret_cast<const float*>(fr->data[c])[i]; break;                                // FLTP
                    case 3: v = reinterpret_cast<const float*>(fr->data[0])[i * ch + c]; break;                       // FLT
                    case 6: v = float(reinterpret_cast<const std::int16_t*>(fr->data[c])[i]) / 32768.0f; break;       // S16P
                    case 1: v = float(reinterpret_cast<const std::int16_t*>(fr->data[0])[i * ch + c]) / 32768.0f; break; // S16
                    default: return false;
                }
                m_buf[std::size_t(i) * std::size_t(ch) + std::size_t(c)] = v;
            }
        }
        const std::size_t drop = std::min(m_skip, std::size_t(n));
        m_at = drop * std::size_t(ch), m_skip -= drop;
        return m_at < m_buf.size();
    }

    const Ffmpeg& m_ff;
    std::shared_ptr<const ByteBuffer> m_file;
    Mp4Track m_track;
    void* m_ctx = nullptr;
    void* m_packet = nullptr;
    void* m_frame = nullptr;
    std::size_t m_next = 0, m_at = 0, m_skip = 0;
    bool m_drained = false;
    std::vector<float> m_buf;
};
