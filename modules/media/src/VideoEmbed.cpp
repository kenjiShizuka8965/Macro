// <video> for UI documents: decodes with IMediaCodecs::OpenVideo, uploads the frame due at the playhead into a 2D
// texture, and plays the file's sound through whatever serves <audio> (the audio module), so the media module
// never touches the audio device. Decoding runs on the main thread, one frame per due presentation time.
#include "macro/media/MediaModule.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/render/IRenderer2D.hpp"

namespace macro {
namespace {

class VideoEmbed final : public IEmbed {
public:
    VideoEmbed(std::unique_ptr<IVideoStream> stream, std::unique_ptr<IEmbed> sound, ServiceRegistry* services)
        : m_stream(std::move(stream)), m_sound(std::move(sound)), m_services(services) {}
    ~VideoEmbed() override {
        if (IRenderer2D* r = m_services ? m_services->Get<IRenderer2D>() : nullptr; r && m_texture.IsValid()) { r->DestroyTexture(m_texture); }
    }

    void Update(const EmbedRequest& req, EmbedFrame& out) override {
        const double duration = double(m_stream->DurationUs()) / 1e6;
        if (req.seekTo >= 0) {
            m_time = std::min(req.seekTo, duration > 0 ? duration : req.seekTo), m_ended = false;
            m_stream->Seek(std::int64_t(m_time * 1e6));
            m_haveNext = false, m_shownPts = -1;
        }
        if (req.playing && req.active && !m_ended) { m_time += double(req.dt) * req.rate; }
        // frames up to the playhead: the newest one is shown (late frames are decoded and skipped)
        bool fresh = false;
        while (true) {
            if (!m_haveNext) {
                m_haveNext = m_stream->Next(m_next);
                if (!m_haveNext) { // the end
                    if (req.loop && duration > 0) {
                        m_stream->Seek(0), m_time = std::fmod(m_time, duration), m_shownPts = -1;
                        if (m_sound) { m_soundSeek = m_time; }
                        m_haveNext = m_stream->Next(m_next);
                        if (!m_haveNext) { break; }
                    } else {
                        if (m_time >= duration || duration <= 0) { m_ended = true; }
                        break;
                    }
                }
            }
            if (double(m_next.ptsUs) / 1e6 > m_time && m_shownPts >= 0) { break; } // (not due yet; the first frame shows at once)
            std::swap(m_shown, m_next), m_haveNext = false, fresh = true;
            m_shownPts = double(m_shown.ptsUs) / 1e6;
        }
        IRenderer2D* r = m_services ? m_services->Get<IRenderer2D>() : nullptr;
        if (fresh && r && !m_shown.rgba.empty()) {
            TextureDesc desc;
            desc.width = m_shown.width, desc.height = m_shown.height, desc.filter = TextureFilter::Linear;
            if (!m_texture.IsValid() || desc.width != m_texW || desc.height != m_texH) {
                if (m_texture.IsValid()) { r->DestroyTexture(m_texture); }
                m_texture = r->CreateTexture(desc, m_shown.rgba.data()), m_texW = desc.width, m_texH = desc.height;
            } else {
                r->UpdateTexture(m_texture, desc, m_shown.rgba.data());
            }
        }
        if (m_sound) { // the soundtrack follows the video's clock
            EmbedRequest s = req;
            s.tag = "audio", s.loop = req.loop;
            s.seekTo = req.seekTo >= 0 ? req.seekTo : m_soundSeek;
            s.playing = req.playing && !m_ended;
            m_soundSeek = -1;
            EmbedFrame sf;
            m_sound->Update(s, sf);
        }
        out.texture = m_texture, out.natural = {float(m_stream->Width()), float(m_stream->Height())};
        out.time = std::min(m_time, duration > 0 ? duration : m_time), out.duration = duration > 0 ? duration : -1;
        out.ended = m_ended, out.ready = m_texture.IsValid();
        out.error = m_stream->Error();
    }

private:
    std::unique_ptr<IVideoStream> m_stream;
    std::unique_ptr<IEmbed> m_sound;
    ServiceRegistry* m_services;
    VideoFrame m_shown, m_next;
    bool m_haveNext = false, m_ended = false;
    double m_time = 0, m_shownPts = -1, m_soundSeek = -1;
    TextureId m_texture{};
    int m_texW = 0, m_texH = 0;
};

} // namespace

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
    return std::make_unique<VideoEmbed>(std::move(stream), std::move(sound), m_services);
}

} // namespace macro
