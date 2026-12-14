#pragma once
// Media module: provides the IMediaCodecs service. Layers: the system's image decoders first (Apple ImageIO, Windows
// WIC: WebP, HEIC, AVIF, JPEG XL, TIFF ...), then stb_image (PNG, JPEG, BMP, TGA, GIF, PSD, HDR, PIC, PNM)
// for decoding and the engine's PNG writer for encoding. Add it before the modules that load images.
#include <memory>

#include "macro/core/Module.hpp"
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

/// The default codecs (usable without the module, e.g. in tools and tests).
std::unique_ptr<IMediaCodecs> CreateDefaultMediaCodecs();

class MediaModule final : public IModule {
public:
    explicit MediaModule(std::unique_ptr<IMediaCodecs> codecs = CreateDefaultMediaCodecs()) : m_codecs(std::move(codecs)) {}
    std::string_view Name() const override { return "Media"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    std::unique_ptr<IMediaCodecs> m_codecs;
};

} // namespace macro
