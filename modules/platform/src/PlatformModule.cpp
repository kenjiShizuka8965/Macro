#include "macro/core/GraphicsBackends.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/core/Profiler.hpp"
#include "FileDialogs.hpp"
#include "macro/core/Format.hpp"

#if defined(__APPLE__)
// Objective-C runtime entry points behind @autoreleasepool (exported by libobjc, linked through Cocoa).
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);
#endif

namespace macro {

PlatformModule::PlatformModule(std::unique_ptr<IWindow> window, WindowDesc desc) : m_window(std::move(window)), m_desc(std::move(desc)) {}
PlatformModule::~PlatformModule() = default;

bool PlatformModule::Initialize(EngineContext& ctx) {
    if (!m_window) { return false; }
    if (ctx.config) {
        m_desc.width = ctx.config->windowWidth;
        m_desc.height = ctx.config->windowHeight;
        m_desc.scaleToMonitor = !ctx.config->windowSizeSet;
        m_desc.vsync = ctx.config->vsync;
        m_desc.title = ctx.config->appName;
#if defined(__wasm__)
        if (ctx.config->renderer == "gfx") { m_desc.api = GraphicsApi::WebGPU; } // the page set the canvas up for WebGPU
#elif defined(__APPLE__)
        if (ctx.config->renderer == "gfx") { m_desc.api = GraphicsApi::Metal; } // a window without a GL context
#else
        if (ctx.config->renderer == "gfx") { m_desc.api = GraphicsApi::Vulkan; } // a window without a GL context
#endif
        if (ctx.config->renderer == "software") { m_desc.api = GraphicsApi::Software; } // gfx on the CPU, frames blitted
    }
#if !MACRO_GRAPHICS_OPENGL
    if (m_desc.api == GraphicsApi::OpenGL33 || m_desc.api == GraphicsApi::OpenGLES3 || m_desc.api == GraphicsApi::WebGL2) { // GL not compiled in
#if defined(__wasm__)
        m_desc.api = GraphicsApi::WebGPU;
#elif defined(__APPLE__)
        m_desc.api = GraphicsApi::Metal;
#else
        m_desc.api = MACRO_GRAPHICS_VULKAN ? GraphicsApi::Vulkan : GraphicsApi::Software;
#endif
    }
#endif
    bool created = m_window->Create(m_desc);
#if MACRO_GRAPHICS_OPENGL
    if (!created && (m_desc.api == GraphicsApi::Vulkan || m_desc.api == GraphicsApi::Metal || m_desc.api == GraphicsApi::Software)) {
        ctx.log->Warn("Platform", "No window for the gfx renderer: using OpenGL");
        m_desc.api = GraphicsApi::OpenGL33;
        created = m_window->Create(m_desc);
    }
#endif
    if (!created) {
        ctx.log->Error("Platform", "Failed to create window");
        return false;
    }
    ctx.services->Provide<IWindow>(m_window.get(), ctx.owner);
    IClipboard* clipboard = m_window->Clipboard();
    if (!clipboard) { m_localClipboard = std::make_unique<LocalClipboard>(), clipboard = m_localClipboard.get(); }
    ctx.services->Provide<IClipboard>(clipboard, ctx.owner);
    ctx.events->Subscribe<FullscreenRequestEvent>([window = m_window.get()](const FullscreenRequestEvent& e) {
        const bool on = e.mode == FullscreenRequestEvent::Mode::Toggle ? !window->IsFullscreen()
                                                                      : e.mode == FullscreenRequestEvent::Mode::Enter;
        window->SetFullscreen(on);
    }, ctx.owner);
    ctx.events->Subscribe<AppTitleChangedEvent>([window = m_window.get()](const AppTitleChangedEvent& e) {
        window->SetTitle(std::string(e.title));
    }, ctx.owner);
    if (IGraphicsContext* gfx = m_window->GraphicsContext()) { ctx.services->Provide<IGraphicsContext>(gfx, ctx.owner); }
    if (ctx.files) {
        m_dialogs = std::make_unique<FileDialogService>(CreateDefaultFileDialogBackend(), *ctx.files);
        ctx.services->Provide<IFileDialogs>(m_dialogs.get(), ctx.owner);
    }
    if (ctx.pumpFrame) {
        // macOS runs menus and live resizing in a modal loop that blocks PollEvents: let the window run frames meanwhile.
        m_window->SetBlockedPump([this, pump = ctx.pumpFrame] {
            m_pumping = true;
            (*pump)();
            m_pumping = false;
        });
    }
    const Vec2 size = m_window->Size();
    m_lastSize = {}; // the first BeginFrame publishes WindowResizedEvent, so every module learns the initial size
    const Vec2 px = m_window->GraphicsContext() ? m_window->GraphicsContext()->FramebufferSize() : size;
    ctx.log->Info("Platform", "Window {}x{} created ({}x{} pixels{})", static_cast<int>(size.x), static_cast<int>(size.y),
                  static_cast<int>(px.x), static_cast<int>(px.y), m_desc.scaleToMonitor ? ", default size scaled to the monitor" : "");
    if (ctx.config && ctx.config->fullscreen) { m_window->SetFullscreen(true); }
    return true;
}

void PlatformModule::Shutdown(EngineContext& ctx) {
#if defined(__APPLE__)
    if (m_framePool) { objc_autoreleasePoolPop(m_framePool); }
    m_framePool = nullptr;
#endif
    ctx.services->Revoke<IFileDialogs>();
    m_dialogs.reset();
    ctx.services->Revoke<IGraphicsContext>();
    ctx.services->Revoke<IWindow>();
    if (m_window) { m_window->Destroy(); }
}

void PlatformModule::BeginFrame(EngineContext& ctx) {
    if (m_pumping) { return; } // a frame run from inside the OS's modal loop: the outer frame owns the pool and the events
#if defined(__APPLE__)
    // The engine's loop is not NSApplication's run loop, so nothing drains autoreleased Cocoa objects
    // (window queries, the GL buffer swap, ...): without this pool they accumulate for the whole run
    // (memory grew by ~0.1 MB/s). One pool per frame, from here to the next BeginFrame.
    if (m_framePool) { objc_autoreleasePoolPop(m_framePool); }
    m_framePool = objc_autoreleasePoolPush();
#endif
    m_window->PollEvents(*ctx.events);
    if (m_dialogs) { m_dialogs->Pump(); }
    if (m_window->ShouldClose()) { ctx.events->Publish(WindowCloseRequestedEvent{}); }
    // Some backends do not report every resize; detect it here as well.
    const Vec2 size = m_window->Size();
    if (size != m_lastSize) {
        m_lastSize = size;
        const Vec2 fb = m_window->GraphicsContext() ? m_window->GraphicsContext()->FramebufferSize() : size;
        ctx.events->Publish(WindowResizedEvent{size, fb});
    }
    // Display mode for profiler recordings (what a frame time means depends on it).
    const bool fullscreen = m_window->IsFullscreen();
    if (ctx.profiler && (size != m_infoSize || fullscreen != m_infoFullscreen)) {
        m_infoSize = size, m_infoFullscreen = fullscreen;
        const NativeWindow native = m_window->Native();
        const Vec2 px = m_window->GraphicsContext() ? m_window->GraphicsContext()->FramebufferSize()
                      : native.width ? Vec2{static_cast<float>(native.width), static_cast<float>(native.height)} : size;
        const float hz = m_window->RefreshRate();
        const bool vsync = m_window->GraphicsContext() ? m_window->GraphicsContext()->VSync() : m_desc.vsync;
        ctx.profiler->SetInfo("display", Format("{}x{} px, {}, {}, vsync {}", static_cast<int>(px.x), static_cast<int>(px.y),
                                                fullscreen ? "fullscreen" : "windowed",
                                                hz > 0.0f ? Format("{:.0f} Hz monitor", hz) : std::string("monitor Hz unknown"), vsync ? "on" : "off"));
    }
}

void PlatformModule::EndFrame(EngineContext&) {
    // Presenting is the renderer's job (it knows when - and on which thread - a frame was drawn).
}

} // namespace macro
