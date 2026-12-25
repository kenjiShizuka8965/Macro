#pragma once
// Platform module public interface: OS window + graphics context + raw OS events.
// Backends: RgfwWindow (Windows / macOS / Linux X11+Wayland / the web through apps/web (wasm32-wasi + macro_web.js, no Emscripten)).
#include "macro/core/Clipboard.hpp"
#include "macro/core/NativeWindow.hpp"
#include "macro/core/NonCopyable.hpp"
#include <functional>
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
    bool scaleToMonitor = true; ///< true: default size, scaled with the monitor. false: width x height are pixels (--size)
    bool fullscreen = false;
    bool vsync = true;
    GraphicsApi api = GraphicsApi::OpenGL33; ///< context the window should create (None / Vulkan: no context; see Native())
};

class IWindow : public NonCopyable {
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
    virtual bool IsFullscreen() const = 0;
    /// Refresh rate of the monitor the window is on, in Hz (0 = unknown).
    virtual float RefreshRate() const { return 0.0f; }
    virtual void SetCursorVisible(bool visible) = 0;
    /// The system clipboard through this window (null: the platform module provides a process-local one).
    virtual IClipboard* Clipboard() { return nullptr; }
    virtual IGraphicsContext* GraphicsContext() = 0; ///< null when the window was created without a GL context
    /// OS handles for renderers that make their own surface (Vulkan, Metal). Width/height are in pixels.
    virtual NativeWindow Native() const = 0;
    /// Some systems (macOS menus, live resize) block PollEvents in their own modal loop. The window calls `pump`
    /// about 60 times a second during that time so the game keeps running. Default: not needed.
    virtual void SetBlockedPump(std::function<void()> pump) { (void)pump; }
};

/// Factory implemented by the backend translation unit (lets the host stay backend-agnostic too).
std::unique_ptr<IWindow> CreateDefaultWindow();
/// The terminal the program runs in, as a window for the software renderer. mode: "auto" (kitty graphics when the
/// terminal has it, else text), "kitty", "text" (half-block cells), "ascii". Null where unsupported (Windows, Web,
/// no terminal).
std::unique_ptr<IWindow> CreateTerminalWindow(const std::string& mode);

} // namespace macro
