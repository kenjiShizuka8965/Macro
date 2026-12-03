#pragma once
#include <memory>
#include "macro/core/Module.hpp"
#include "macro/render/BatchRenderer2D.hpp"

namespace macro {

/// Creates the device for whatever IGraphicsContext the platform provided, registers the Texture
/// loader, publishes IRenderer2D, and runs the Render-phase systems (sprites, animation, camera).
class RenderModule final : public IModule {
public:
    struct Options {
        ReferenceResolution reference{1920, 1080};
        bool drawMissingAssetMarkers = true; ///< floating "ERROR" label over sprites with fallback textures
    };
    RenderModule() = default;
    explicit RenderModule(Options options) : m_options(options) {}
    std::string_view Name() const override { return "Render"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

private:
    void RenderFrame(EngineContext& ctx, World& world, const FrameTime& time);

    Options m_options{};
    std::unique_ptr<IRenderDevice> m_device;
    std::unique_ptr<BatchRenderer2D> m_renderer;
    IGraphicsContext* m_context = nullptr;
};

} // namespace macro
