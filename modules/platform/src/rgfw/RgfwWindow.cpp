// RGFW backend for the platform module. The only file in the engine that includes RGFW.h
// (apart from its implementation unit); RGFW types never appear in a public header.
#include <cstring>
#include "macro/platform/IWindow.hpp"

#define RGFW_OPENGL
#include "RGFW.h" // header part only; the implementation (and XDL) lives in rgfw_impl.c

namespace macro {
namespace {

Key TranslateKey(RGFW_key k) {
    if (k >= RGFW_keyA && k <= RGFW_keyZ) { return static_cast<Key>(static_cast<int>(Key::A) + (k - RGFW_keyA)); }
    if (k >= RGFW_key0 && k <= RGFW_key9) { return static_cast<Key>(static_cast<int>(Key::Num0) + (k - RGFW_key0)); }
    if (k >= RGFW_keyF1 && k <= RGFW_keyF12) { return static_cast<Key>(static_cast<int>(Key::F1) + (k - RGFW_keyF1)); }
    switch (k) {
        case RGFW_keySpace: return Key::Space;
        case RGFW_keyReturn: return Key::Enter;
        case RGFW_keyPadReturn: return Key::Enter;
        case RGFW_keyEscape: return Key::Escape;
        case RGFW_keyTab: return Key::Tab;
        case RGFW_keyBackSpace: return Key::Backspace;
        case RGFW_keyDelete: return Key::Delete;
        case RGFW_keyInsert: return Key::Insert;
        case RGFW_keyHome: return Key::Home;
        case RGFW_keyEnd: return Key::End;
        case RGFW_keyPageUp: return Key::PageUp;
        case RGFW_keyPageDown: return Key::PageDown;
        case RGFW_keyLeft: return Key::Left;
        case RGFW_keyRight: return Key::Right;
        case RGFW_keyUp: return Key::Up;
        case RGFW_keyDown: return Key::Down;
        case RGFW_keyShiftL: return Key::LeftShift;
        case RGFW_keyShiftR: return Key::RightShift;
        case RGFW_keyControlL: return Key::LeftControl;
        case RGFW_keyControlR: return Key::RightControl;
        case RGFW_keyAltL: return Key::LeftAlt;
        case RGFW_keyAltR: return Key::RightAlt;
        case RGFW_keySuperL: return Key::LeftSuper;
        case RGFW_keySuperR: return Key::RightSuper;
        case RGFW_keyMinus: return Key::Minus;
        case RGFW_keyEqual: return Key::Equals;
        case RGFW_keyBracket: return Key::LeftBracket;
        case RGFW_keyCloseBracket: return Key::RightBracket;
        case RGFW_keyBackSlash: return Key::Backslash;
        case RGFW_keySemicolon: return Key::Semicolon;
        case RGFW_keyApostrophe: return Key::Apostrophe;
        case RGFW_keyComma: return Key::Comma;
        case RGFW_keyPeriod: return Key::Period;
        case RGFW_keySlash: return Key::Slash;
        case RGFW_keyBacktick: return Key::Grave;
        case RGFW_keyCapsLock: return Key::CapsLock;
        default: return Key::Unknown;
    }
}

MouseButton TranslateButton(RGFW_mouseButton b) {
    switch (b) {
        case RGFW_mouseLeft: return MouseButton::Left;
        case RGFW_mouseRight: return MouseButton::Right;
        case RGFW_mouseMiddle: return MouseButton::Middle;
        case RGFW_mouseMisc1: return MouseButton::X1;
        default: return MouseButton::X2;
    }
}

/// OpenGL (or GLES/WebGL) context owned by an RGFW window.
class RgfwGLContext final : public IGraphicsContext {
public:
    RgfwGLContext(RGFW_window* window, GraphicsApi api) : m_window(window), m_api(api) {}
    GraphicsApi Api() const override { return m_api; }
    void MakeCurrent() override { RGFW_window_makeCurrentContext_OpenGL(m_window); }
    void Present() override { RGFW_window_swapBuffers_OpenGL(m_window); }
    void SetVSync(bool enabled) override { RGFW_window_swapInterval_OpenGL(m_window, enabled ? 1 : 0); }
    Vec2 FramebufferSize() const override {
        i32 w = 0, h = 0;
        RGFW_window_getSizeInPixels(m_window, &w, &h);
        return {static_cast<float>(w), static_cast<float>(h)};
    }
    ProcAddress GetProcAddress(const char* name) const override {
        return reinterpret_cast<ProcAddress>(RGFW_getProcAddress_OpenGL(name));
    }
    void* NativeSurface() const override { return m_window; }

private:
    RGFW_window* m_window;
    GraphicsApi m_api;
};

class RgfwWindow final : public IWindow {
public:
    ~RgfwWindow() override { Destroy(); }

    bool Create(const WindowDesc& desc) override {
        if (RGFW_init(desc.title.c_str(), RGFW_initOpenGL) != 0) { return false; }
        m_initialised = true;
        RGFW_glHints* hints = RGFW_getGlobalHints_OpenGL();
#if defined(__EMSCRIPTEN__)
        hints->major = 3; hints->minor = 0; hints->profile = RGFW_glES;
        m_api = GraphicsApi::WebGL2;
#else
        if (desc.api == GraphicsApi::OpenGLES3) {
            hints->major = 3; hints->minor = 0; hints->profile = RGFW_glES;
        } else {
            hints->major = 3; hints->minor = 3; hints->profile = RGFW_glCore;
        }
        m_api = desc.api == GraphicsApi::OpenGLES3 ? GraphicsApi::OpenGLES3 : GraphicsApi::OpenGL33;
#endif
        hints->depth = 0;
        RGFW_setGlobalHints_OpenGL(hints);

        u32 flags = RGFW_windowCenter | RGFW_windowOpenGL | RGFW_windowScaleToMonitor;
        if (!desc.resizable) { flags |= RGFW_windowNoResize; }
        m_window = RGFW_createWindow(desc.title.c_str(), 0, 0, desc.width, desc.height, static_cast<RGFW_windowFlags>(flags));
        if (!m_window) { return false; }
        if (desc.fullscreen) { SetFullscreen(true); }
        m_context = std::make_unique<RgfwGLContext>(m_window, m_api);
        m_context->MakeCurrent();
        m_context->SetVSync(desc.vsync);
        return true;
    }

    void Destroy() override {
        m_context.reset();
        if (m_window) { RGFW_window_close(m_window); m_window = nullptr; }
        if (m_initialised) { RGFW_deinit(); m_initialised = false; }
    }

    void PollEvents(EventBus& events) override {
        if (!m_window) { return; }
        RGFW_pollEvents();
        RGFW_event e;
        const float height = Size().y;
        while (RGFW_window_checkEvent(m_window, &e)) {
            switch (e.type) {
                case RGFW_keyPressed:
                case RGFW_keyReleased: {
                    const Key key = TranslateKey(e.key.value);
                    if (key != Key::Unknown) {
                        events.Publish(KeyEvent{key, e.type == RGFW_keyPressed, e.key.repeat != 0});
                    }
                    break;
                }
                case RGFW_keyChar: events.Publish(TextInputEvent{static_cast<char32_t>(e.keyChar.value)}); break;
                case RGFW_mouseButtonPressed:
                case RGFW_mouseButtonReleased:
                    events.Publish(MouseButtonEvent{TranslateButton(e.button.value), e.type == RGFW_mouseButtonPressed, m_mouse});
                    break;
                case RGFW_mouseScroll: events.Publish(MouseWheelEvent{{e.delta.x, e.delta.y}}); break;
                case RGFW_mouseMotion: {
                    const Vec2 pos{static_cast<float>(e.mouse.x), height - static_cast<float>(e.mouse.y)};
                    events.Publish(MouseMoveEvent{pos, pos - m_mouse});
                    m_mouse = pos;
                    break;
                }
                case RGFW_windowResized: {
                    const Vec2 fb = m_context ? m_context->FramebufferSize() : Size();
                    events.Publish(WindowResizedEvent{Size(), fb});
                    break;
                }
                case RGFW_windowFocusIn: events.Publish(WindowFocusEvent{true}); break;
                case RGFW_windowFocusOut: events.Publish(WindowFocusEvent{false}); break;
                case RGFW_windowClose: events.Publish(WindowCloseRequestedEvent{}); break;
                default: break;
            }
        }
    }

    bool ShouldClose() const override { return !m_window || RGFW_window_shouldClose(m_window); }
    Vec2 Size() const override {
        i32 w = 0, h = 0;
        if (m_window) { RGFW_window_getSize(m_window, &w, &h); }
        return {static_cast<float>(w), static_cast<float>(h)};
    }
    void SetTitle(const std::string& title) override { if (m_window) { RGFW_window_setName(m_window, title.c_str()); } }
    void SetFullscreen(bool fullscreen) override {
        if (m_window) { RGFW_window_setFullscreen(m_window, fullscreen ? RGFW_fullscreenBorderless : RGFW_fullscreenNone); }
    }
    void SetCursorVisible(bool visible) override { if (m_window) { RGFW_window_showMouse(m_window, visible); } }
    IGraphicsContext* GraphicsContext() override { return m_context.get(); }

private:
    RGFW_window* m_window = nullptr;
    std::unique_ptr<RgfwGLContext> m_context;
    GraphicsApi m_api = GraphicsApi::OpenGL33;
    Vec2 m_mouse{};
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IWindow> CreateDefaultWindow() { return std::make_unique<RgfwWindow>(); }

} // namespace macro
