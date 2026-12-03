#include "macro/platform/PlatformModule.hpp"

namespace macro {

PlatformModule::PlatformModule(std::unique_ptr<IWindow> window, WindowDesc desc) : m_window(std::move(window)), m_desc(std::move(desc)) {}

bool PlatformModule::Initialize(EngineContext& ctx) {
    if (!m_window) { return false; }
    if (ctx.config) {
        m_desc.width = ctx.config->windowWidth;
        m_desc.height = ctx.config->windowHeight;
        m_desc.vsync = ctx.config->vsync;
        m_desc.title = ctx.config->appName;
    }
    if (!m_window->Create(m_desc)) {
        ctx.log->Error("Platform", "Failed to create window");
        return false;
    }
    ctx.services->Provide<IWindow>(m_window.get(), ctx.owner);
    if (IGraphicsContext* gfx = m_window->GraphicsContext()) { ctx.services->Provide<IGraphicsContext>(gfx, ctx.owner); }
    m_lastSize = m_window->Size();
    ctx.log->Info("Platform", "Window {}x{} created", static_cast<int>(m_lastSize.x), static_cast<int>(m_lastSize.y));
    return true;
}

void PlatformModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<IGraphicsContext>();
    ctx.services->Revoke<IWindow>();
    if (m_window) { m_window->Destroy(); }
}

void PlatformModule::BeginFrame(EngineContext& ctx) {
    m_window->PollEvents(*ctx.events);
    if (m_window->ShouldClose()) { ctx.events->Publish(WindowCloseRequestedEvent{}); }
    // Some backends do not report every resize; detect it here as well.
    const Vec2 size = m_window->Size();
    if (size != m_lastSize) {
        m_lastSize = size;
        const Vec2 fb = m_window->GraphicsContext() ? m_window->GraphicsContext()->FramebufferSize() : size;
        ctx.events->Publish(WindowResizedEvent{size, fb});
    }
}

void PlatformModule::EndFrame(EngineContext&) {
    if (IGraphicsContext* gfx = m_window->GraphicsContext()) { gfx->Present(); }
}

} // namespace macro
