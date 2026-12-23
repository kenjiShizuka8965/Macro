// <video> for UI documents: decodes with IMediaCodecs::OpenVideo, uploads the frame due at the playhead into a 2D
// texture, and plays the file's sound through whatever serves <audio> (the audio module), so the media module
// never touches the audio device. The next frame decodes (and converts to RGBA) on a job worker while the current one is shown.
#include "macro/media/MediaModule.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/render/IRenderer2D.hpp"

namespace macro {
namespace {

class VideoEmbed final : public IEmbed {
public:
    VideoEmbed(std::unique_ptr<IVideoStream> stream, std::unique_ptr<IEmbed> sound, ServiceRegistry* services, IJobSystem* jobs)
        : m_stream(std::move(stream)), m_sound(std::move(sound)), m_services(services), m_jobs(jobs) {
        StartDecode();
    }
    ~VideoEmbed() override {
        FinishDecode();
        if (IRenderer2D* r = m_services ? m_services->Get<IRenderer2D>() : nullptr; r && m_texture.IsValid()) { r->DestroyTexture(m_texture); }
    }

    void Update(const EmbedRequest& req, EmbedFrame& out) override {
        const double duration = double(m_stream->DurationUs()) / 1e6;
        if (req.seekTo >= 0) {
            FinishDecode();
            m_time = std::min(req.seekTo, duration > 0 ? duration : req.seekTo), m_ended = false, m_eos = false;
            m_stream->Seek(std::int64_t(m_time * 1e6));
            m_shownPts = -1;
            StartDecode();
        }
        const bool advancing = req.playing && req.active && !m_ended;
        if (advancing) { m_time += double(req.dt) * req.rate; }
        // the soundtrack first: when its device is playing, its clock is the video's (lip sync)
        if (m_sound) {
            EmbedRequest s = req;
            s.tag = "audio";
            s.seekTo = req.seekTo >= 0 ? req.seekTo : m_soundSeek;
            s.playing = req.playing && !m_ended;
            m_soundSeek = -1;
            EmbedFrame sf;
            m_sound->Update(s, sf);
            if (advancing && sf.clock && std::fabs(sf.time - m_time) < 1.0) { m_time = sf.time; }
        }
        // frames up to the playhead: the newest due one is shown (late ones are skipped). The next frame decodes on a
        // worker while this one is uploaded and drawn (one frame ahead).
        bool fresh = false;
        for (int guard = 0; guard < 240; ++guard) {
            FinishDecode();
            if (!m_aheadOk) { // the end of the stream
                if (req.loop && duration > 0 && !m_eos) {
                    m_eos = true; // (once per pass: a file that decodes nothing does not spin)
                    m_stream->Seek(0), m_time = std::fmod(m_time, duration), m_shownPts = -1;
                    if (m_sound) { m_soundSeek = m_time; }
                    StartDecode();
                    continue;
                }
                if (m_time >= duration || duration <= 0) { m_ended = true; }
                break;
            }
            if (double(m_ahead.ptsUs) / 1e6 > m_time && m_shownPts >= 0) { break; } // (not due yet; the first frame shows at once)
            std::swap(m_shown, m_ahead), fresh = true, m_eos = false;
            m_shownPts = double(m_shown.ptsUs) / 1e6;
            StartDecode();
        }
        IRenderer2D* r = m_services ? m_services->Get<IRenderer2D>() : nullptr;
        if (fresh && r && !m_shown.pixels.empty()) {
            TextureDesc desc;
            desc.width = m_shown.width, desc.height = m_shown.height, desc.filter = TextureFilter::Linear;
            desc.format = m_shown.format, desc.videoBt709 = m_shown.bt709, desc.videoFullRange = m_shown.fullRange;
            if (!m_texture.IsValid() || desc.width != m_texW || desc.height != m_texH || desc.format != m_texFormat) {
                if (m_texture.IsValid()) { r->DestroyTexture(m_texture); }
                m_texture = r->CreateTexture(desc, m_shown.pixels.data()), m_texW = desc.width, m_texH = desc.height, m_texFormat = desc.format;
            } else {
                r->UpdateTexture(m_texture, desc, m_shown.pixels.data());
            }
        }
        out.texture = m_texture, out.natural = {float(m_stream->Width()), float(m_stream->Height())};
        out.time = std::min(m_time, duration > 0 ? duration : m_time), out.duration = duration > 0 ? duration : -1;
        out.ended = m_ended, out.ready = m_texture.IsValid();
        out.error = m_stream->Error();
    }

private:
    static void DecodeTask(void* self) {
        auto* v = static_cast<VideoEmbed*>(self);
        v->m_aheadOk = v->m_stream->Next(v->m_ahead);
    }
    void StartDecode() {
        m_decoding = true;
        if (m_jobs) { m_job = m_jobs->Run(&DecodeTask, this); } // (may run inline: then the handle is invalid)
        else { DecodeTask(this); }
    }
    void FinishDecode() {
        if (!m_decoding) { return; }
        if (m_jobs && m_job.IsValid()) { m_jobs->Wait(m_job); }
        m_job = {}, m_decoding = false;
    }

    std::unique_ptr<IVideoStream> m_stream;
    std::unique_ptr<IEmbed> m_sound;
    ServiceRegistry* m_services;
    IJobSystem* m_jobs;
    JobHandle m_job{};
    bool m_decoding = false, m_aheadOk = false, m_eos = false;
    VideoFrame m_shown, m_ahead;
    bool m_ended = false;
    double m_time = 0, m_shownPts = -1, m_soundSeek = -1;
    TextureId m_texture{};
    int m_texW = 0, m_texH = 0;
    PixelFormat m_texFormat = PixelFormat::RGBA8;
};

} // namespace

std::unique_ptr<IEmbed> CreateVideoEmbed(std::unique_ptr<IVideoStream> stream, std::unique_ptr<IEmbed> sound, ServiceRegistry* services, IJobSystem* jobs) {
    return std::make_unique<VideoEmbed>(std::move(stream), std::move(sound), services, jobs);
}

std::unique_ptr<IEmbed> VideoEmbedFactory::Create(const EmbedRequest& req) {
    if (!m_files || !m_codecs || req.src.empty()) { return nullptr; }
    auto bytes = m_files->ReadBytes(Uri(req.src));
    if (!bytes) { return nullptr; }
    auto file = std::make_shared<const ByteBuffer>(std::move(*bytes));
    std::string error;
    auto stream = m_codecs->OpenVideo(file, &error);
    if (!stream) { return nullptr; }
    std::unique_ptr<IEmbed> sound; // the file's audio track, through the <audio> player when there is one
    if (m_embeds) {
        if (IEmbedFactory* audio = m_embeds->Find("audio")) {
            EmbedRequest a = req;
            a.tag = "audio";
            sound = audio->Create(a); // (null: no audio track, or no decoder for it - the video plays silent)
        }
    }
    return std::make_unique<VideoEmbed>(std::move(stream), std::move(sound), m_services, m_jobs);
}

} // namespace macro
