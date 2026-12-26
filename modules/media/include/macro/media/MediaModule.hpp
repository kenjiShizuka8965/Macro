#pragma once
// Media module: provides the IMediaCodecs service. Layers: the system's image decoders first (Apple ImageIO, Windows
// WIC: WebP, HEIC, AVIF, JPEG XL, TIFF ...), then stb_image (PNG, JPEG, BMP, TGA, GIF, PSD, HDR, PIC, PNM)
// for decoding and the engine's PNG writer for encoding. Add it before the modules that load images.
#include "macro/core/UiEmbeds.hpp"
#include <memory>

#include "macro/core/Events.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

/// The default codecs (usable without the module, e.g. in tools and tests).
std::unique_ptr<IMediaCodecs> CreateDefaultMediaCodecs();

/// Serves <video> in UI documents (VideoEmbed.cpp): decodes through `codecs`, reads files through `files`, plays the
/// soundtrack through the registry's "audio" factory.
class VideoEmbedFactory final : public IEmbedFactory {
public:
    std::unique_ptr<IEmbed> Create(const EmbedRequest& request) override;
    const IMediaCodecs* m_codecs = nullptr;
    VirtualFileSystem* m_files = nullptr;
    ServiceRegistry* m_services = nullptr;
    EmbedRegistry* m_embeds = nullptr;
    IJobSystem* m_jobs = nullptr; ///< decodes ahead on a worker (null: on the caller)
};

/// The <video> player itself, from an open stream (tests; other front ends). `sound`: the soundtrack's player (its
/// clock leads when it reports one), `jobs`: where the next frame decodes (null: on the caller).
std::unique_ptr<IEmbed> CreateVideoEmbed(std::unique_ptr<IVideoStream> stream, std::unique_ptr<IEmbed> sound, ServiceRegistry* services, IJobSystem* jobs);

class MediaModule final : public IModule {
public:
    explicit MediaModule(std::unique_ptr<IMediaCodecs> codecs = CreateDefaultMediaCodecs()) : m_codecs(std::move(codecs)) {}
    std::string_view Name() const override { return "Media"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    std::unique_ptr<IMediaCodecs> m_codecs;
    VideoEmbedFactory m_video;
    SubscriptionId m_settingsSubscription; ///< (dev.video.hardwareDecode)
};

} // namespace macro
