#pragma once
#include <memory>
#include "macro/core/Module.hpp"
#include "macro/platform/IWindow.hpp"

namespace macro {

/// Owns the window backend; publishes IWindow and IGraphicsContext as services; pumps events at
/// BeginFrame and presents at EndFrame.
class PlatformModule final : public IModule {
public:
    explicit PlatformModule(std::unique_ptr<IWindow> window, WindowDesc desc = {});
    std::string_view Name() const override { return "Platform"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    void BeginFrame(EngineContext& ctx) override;
    void EndFrame(EngineContext& ctx) override;

private:
    std::unique_ptr<IWindow> m_window;
    WindowDesc m_desc;
    Vec2 m_lastSize{};
};

} // namespace macro
