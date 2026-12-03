#pragma once
// Raw, backend-neutral platform events and the graphics-context seam.
//
// The platform module (window backend) *publishes* these; the input module and others *consume*
// them. Both only depend on this core header, never on each other.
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
    Count
};

enum class MouseButton : std::uint8_t { Left, Right, Middle, X1, X2, Count };

/// Key went down/up. `repeat` is true for OS auto-repeat presses.
struct KeyEvent { Key key = Key::Unknown; bool down = false; bool repeat = false; };
/// Cursor position in window pixels, origin bottom-left (matches world/canvas orientation).
struct MouseMoveEvent { Vec2 position{}; Vec2 delta{}; };
struct MouseButtonEvent { MouseButton button = MouseButton::Left; bool down = false; Vec2 position{}; };
struct MouseWheelEvent { Vec2 delta{}; };
struct TextInputEvent { char32_t codepoint = 0; };

struct WindowResizedEvent { Vec2 windowSize{}; Vec2 framebufferSize{}; };
struct WindowFocusEvent { bool focused = true; };
struct WindowCloseRequestedEvent {};
/// Any module/game may publish this to stop the main loop.
struct QuitRequestedEvent {};

enum class GraphicsApi : std::uint8_t { None, OpenGL33, OpenGLES3, WebGL2, Vulkan, Metal, Direct3D11, WebGPU };

/// Created by the windowing backend, consumed by the render backend. Hides how the context/surface
/// was created (WGL, GLX, EGL, NSOpenGL, WebGL...).
class IGraphicsContext {
public:
    using ProcAddress = void (*)();
    virtual ~IGraphicsContext() = default;
    virtual GraphicsApi Api() const = 0;
    virtual void MakeCurrent() = 0;
    virtual void Present() = 0;
    virtual void SetVSync(bool enabled) = 0;
    virtual Vec2 FramebufferSize() const = 0;
    /// Function loader for GL-family APIs; nullptr for others.
    virtual ProcAddress GetProcAddress(const char* name) const = 0;
    /// Native handle for APIs that need it (HWND, NSView*, canvas id...).
    virtual void* NativeSurface() const = 0;
};

std::string_view ToString(Key key) noexcept;

} // namespace macro
