#pragma once
// Raw, backend-neutral platform events and the graphics-context seam.
//
// The platform module (window backend) *publishes* these; the input module and others *consume*
// them. Both only depend on this core header, never on each other.
#include "macro/core/NonCopyable.hpp"
#include <cstdint>
#include <string_view>
#include "macro/core/Math.hpp"

namespace macro {

enum class Key : std::uint16_t {
    Unknown = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    Space, Enter, Escape, Tab, Backspace, Delete, Insert, Home, End, PageUp, PageDown,
    Left, Right, Up, Down,
    LeftShift, RightShift, LeftControl, RightControl, LeftAlt, RightAlt, LeftSuper, RightSuper,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Minus, Equals, LeftBracket, RightBracket, Backslash, Semicolon, Apostrophe, Comma, Period, Slash, Grave,
    CapsLock,
    // (appended, so older saved bindings keep their meaning: a full 104 / 105 key board)
    Numpad0, Numpad1, Numpad2, Numpad3, Numpad4, Numpad5, Numpad6, Numpad7, Numpad8, Numpad9,
    NumpadDecimal, NumpadDivide, NumpadMultiply, NumpadSubtract, NumpadAdd, NumpadEnter, NumpadEquals, NumLock,
    PrintScreen, ScrollLock, Pause, Menu,
    F13, F14, F15, F16, F17, F18, F19, F20, F21, F22, F23, F24,
    IntlBackslash, ///< the ISO key between left Shift and Z (the 105th key; < > | on many European layouts)
    IntlExtra,     ///< the second non-US key some layouts have (JIS Ro / Yen, Brazilian /?)
    Count
};

enum class MouseButton : std::uint8_t { Left, Right, Middle, X1, X2, Count };

/// Key went down/up. `repeat` is true for OS auto-repeat presses.
struct KeyEvent { Key key = Key::Unknown; bool down = false; bool repeat = false; };
/// Cursor position in window pixels, origin bottom-left (matches world/canvas orientation).
struct MouseMoveEvent { Vec2 position{}; Vec2 delta{}; };
struct MouseButtonEvent { MouseButton button = MouseButton::Left; bool down = false; Vec2 position{}; };
struct MouseWheelEvent { Vec2 delta{}; };
/// A finger on a touch screen (Web pointer events today; phones later). Position in window units, origin
/// bottom-left, like the mouse.
struct TouchEvent {
    enum class Phase : std::uint8_t { Began, Moved, Ended, Cancelled };
    int id = 0;
    Phase phase = Phase::Began;
    Vec2 position{};
};
/// Device motion (phones, tablets, some laptops): acceleration including gravity in m/s^2, in the screen's frame
/// (x right, y up, z out of the screen).
/// The device's own motion sensors (phones, tablets; the browser's devicemotion): acceleration with gravity in m/s^2
/// and, where present, rotation rate in radians per second, in the screen's frame (x right, y up, z out of the screen).
struct MotionEvent { float ax = 0, ay = 0, az = 0; float gx = 0, gy = 0, gz = 0; bool hasGyro = false; };
struct TextInputEvent { char32_t codepoint = 0; };

struct WindowResizedEvent { Vec2 windowSize{}; Vec2 framebufferSize{}; };
struct WindowFocusEvent { bool focused = true; };
struct WindowCloseRequestedEvent {};
/// Any module/game may publish this to stop the main loop.
struct QuitRequestedEvent {};
/// The application's display name changed (e.g. the game module loaded): the window backend
/// retitles its window. Published immediately; `title` is only valid during the call.
struct AppTitleChangedEvent { std::string_view title; };
/// Ask the window backend to enter/leave fullscreen (borderless on desktop, Fullscreen API on the Web).
struct FullscreenRequestEvent {
    enum class Mode : std::uint8_t { Toggle, Enter, Leave } mode = Mode::Toggle;
};

/// Software: no GPU API at all - a CPU renderer copies finished frames into the window (NativeWindow::blitRgba8).
enum class GraphicsApi : std::uint8_t { None, OpenGL33, OpenGLES3, WebGL2, Vulkan, Metal, Direct3D11, WebGPU, Software };

/// Created by the windowing backend, consumed by the render backend. Hides how the context/surface
/// was created (WGL, GLX, EGL, NSOpenGL, WebGL...).
class IGraphicsContext : public NonCopyable {
public:
    using ProcAddress = void (*)();
    virtual ~IGraphicsContext() = default;
    virtual GraphicsApi Api() const = 0;
    virtual void MakeCurrent() = 0;
    /// Detaches the context from the calling thread, so another thread can make it current.
    virtual void ReleaseCurrent() {}
    virtual void Present() = 0;
    virtual void SetVSync(bool enabled) = 0;
    /// The vsync setting the window was created with (renderers that present themselves read it).
    virtual bool VSync() const { return true; }
    virtual Vec2 FramebufferSize() const = 0;
    /// Function loader for GL-family APIs; nullptr for others.
    virtual ProcAddress GetProcAddress(const char* name) const = 0;
    /// Native handle for APIs that need it (HWND, NSView*, canvas id...).
    virtual void* NativeSurface() const = 0;
};

std::string_view ToString(Key key) noexcept;

} // namespace macro
