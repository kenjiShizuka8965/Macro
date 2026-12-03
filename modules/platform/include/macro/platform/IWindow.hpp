#pragma once
// Platform module public interface: OS window + graphics context + raw OS events.
// Backends: RgfwWindow (Windows / macOS / Linux X11+Wayland / Web via Emscripten).
#include <memory>
#include <string>
#include "macro/core/Events.hpp"
#include "macro/core/PlatformEvents.hpp"

namespace macro {

struct WindowDesc {
    std::string title = "MacroEngine";
    int width = 1280;
    int height = 720;
    bool resizable = true;
    bool fullscreen = false;
    bool vsync = true;
    GraphicsApi api = GraphicsApi::OpenGL33; ///< context the window should create for the renderer
};

class IWindow {
public:
    virtual ~IWindow() = default;
    virtual bool Create(const WindowDesc& desc) = 0;
    virtual void Destroy() = 0;
    /// Pumps OS events and republishes them as core platform events (KeyEvent, MouseMoveEvent, ...).
    virtual void PollEvents(EventBus& events) = 0;
    virtual bool ShouldClose() const = 0;
    virtual Vec2 Size() const = 0;
    virtual void SetTitle(const std::string& title) = 0;
    virtual void SetFullscreen(bool fullscreen) = 0;
    virtual void SetCursorVisible(bool visible) = 0;
    virtual IGraphicsContext* GraphicsContext() = 0;
};

/// Factory implemented by the backend translation unit (lets the host stay backend-agnostic too).
std::unique_ptr<IWindow> CreateDefaultWindow();

} // namespace macro
