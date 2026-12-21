// RGFW backend for the platform module. The only file in the engine that includes RGFW.h
// (apart from its implementation unit); RGFW types never appear in a public header.
#include "macro/core/Log.hpp"
#include <cstdio>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <vector>
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#include "macro/platform/IWindow.hpp"
#include "macro/core/GraphicsBackends.hpp"

#if MACRO_GRAPHICS_OPENGL // (build.zig -Dgraphics: without OpenGL the window never has a GL context)
#define RGFW_OPENGL
#endif
/* Plain external functions. Left undefined, the header declares everything `inline`, and MSVC then emits no
   symbols for C code (unresolved externals); clang happened to. Must match in the .c and the .cpp that include it. */
#define RGFWDEF
#include "RGFW.h" // header part only; the implementation (and XDL) lives in rgfw_impl.c

namespace macro {
namespace {

Key TranslateKey(RGFW_key k) {
    if (k >= RGFW_keyA && k <= RGFW_keyZ) { return static_cast<Key>(static_cast<int>(Key::A) + (k - RGFW_keyA)); }
    if (k >= RGFW_key0 && k <= RGFW_key9) { return static_cast<Key>(static_cast<int>(Key::Num0) + (k - RGFW_key0)); }
    if (k >= RGFW_keyF1 && k <= RGFW_keyF12) { return static_cast<Key>(static_cast<int>(Key::F1) + (k - RGFW_keyF1)); }
    if (k >= RGFW_keyF13 && k <= RGFW_keyF24) { return static_cast<Key>(static_cast<int>(Key::F13) + (k - RGFW_keyF13)); }
    if (k >= RGFW_keyPad1 && k <= RGFW_keyPad9) { return static_cast<Key>(static_cast<int>(Key::Numpad1) + (k - RGFW_keyPad1)); }
    switch (k) {
        case RGFW_keySpace: return Key::Space;
        case RGFW_keyReturn: return Key::Enter;
        case RGFW_keyPadReturn: return Key::NumpadEnter;
        case RGFW_keyPad0: return Key::Numpad0;
        case RGFW_keyPadPeriod: return Key::NumpadDecimal;
        case RGFW_keyPadSlash: return Key::NumpadDivide;
        case RGFW_keyPadMultiply: return Key::NumpadMultiply;
        case RGFW_keyPadMinus: return Key::NumpadSubtract;
        case RGFW_keyPadPlus: return Key::NumpadAdd;
        case RGFW_keyPadEqual: return Key::NumpadEquals;
        case RGFW_keyNumLock: return Key::NumLock;
        case RGFW_keyPrintScreen: return Key::PrintScreen;
        case RGFW_keyScrollLock: return Key::ScrollLock;
        case RGFW_keyPause: return Key::Pause;
        case RGFW_keyMenu: return Key::Menu;
        case RGFW_keyWorld1: return Key::IntlBackslash;
        case RGFW_keyWorld2: return Key::IntlExtra;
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
/// Size of the drawable in pixels. Windows (we are DPI aware) and X11 report window sizes in pixels already; RGFW's
/// getSizeInPixels multiplies by a 2x "pixel ratio" there at >= 192 dpi, which made the swapchain/viewport twice the
/// window. macOS and Wayland report points, so there the ratio applies.
inline void PixelSize(RGFW_window* window, i32& w, i32& h) {
#if defined(__APPLE__) || defined(__EMSCRIPTEN__)
    RGFW_window_getSizeInPixels(window, &w, &h);
#elif defined(__linux__)
    if (RGFW_usingWayland()) { RGFW_window_getSizeInPixels(window, &w, &h); } else { RGFW_window_getSize(window, &w, &h); }
#else
    RGFW_window_getSize(window, &w, &h);
#endif
}

#if MACRO_GRAPHICS_OPENGL
class RgfwGLContext final : public IGraphicsContext {
public:
    RgfwGLContext(RGFW_window* window, GraphicsApi api) : m_window(window), m_api(api) {}
    GraphicsApi Api() const override { return m_api; }
    void MakeCurrent() override { RGFW_window_makeCurrentContext_OpenGL(m_window); }
    void ReleaseCurrent() override { RGFW_window_makeCurrentContext_OpenGL(nullptr); }
    void Present() override { RGFW_window_swapBuffers_OpenGL(m_window); }
    void SetVSync(bool enabled) override { RGFW_window_swapInterval_OpenGL(m_window, enabled ? 1 : 0); }
    Vec2 FramebufferSize() const override {
        i32 w = 0, h = 0;
        PixelSize(m_window, w, h);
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
#else
class RgfwGLContext; // (never made: Create refuses OpenGL)
#endif

/// For renderers that make their own surface (Vulkan through gfx): no context, just the window's handles.
class RgfwNativeContext final : public IGraphicsContext {
public:
    RgfwNativeContext(const IWindow& window, GraphicsApi api) : m_window(window), m_api(api) {}
    GraphicsApi Api() const override { return m_api; }
    void MakeCurrent() override {}
    void Present() override {} // the renderer presents itself
    void SetVSync(bool enabled) override { m_vsync = enabled; } // read by the renderer when it attaches
    bool VSync() const override { return m_vsync; }
    Vec2 FramebufferSize() const override {
        const NativeWindow n = m_window.Native();
        return {static_cast<float>(n.width), static_cast<float>(n.height)};
    }
    ProcAddress GetProcAddress(const char*) const override { return nullptr; }
    /// A NativeWindow (macro/core/NativeWindow.hpp), refreshed on every call.
    void* NativeSurface() const override {
        m_native = m_window.Native();
        return &m_native;
    }

private:
    const IWindow& m_window;
    GraphicsApi m_api;
    mutable NativeWindow m_native{};
    bool m_vsync = true;
};

class RgfwWindow final : public IWindow, public IClipboard {
public:
    ~RgfwWindow() override { Destroy(); }

    bool Create(const WindowDesc& desc) override {
        const bool openGL = desc.api != GraphicsApi::None && desc.api != GraphicsApi::Vulkan && desc.api != GraphicsApi::Metal &&
                            desc.api != GraphicsApi::Software;
        #if MACRO_GRAPHICS_OPENGL
        if (RGFW_init(desc.title.c_str(), openGL ? RGFW_initOpenGL : RGFW_initFlags(0)) != 0) { return false; }
#else
        if (openGL || RGFW_init(desc.title.c_str(), RGFW_initFlags(0)) != 0) { return false; }
#endif
        m_initialised = true;
        if (!openGL) { // the renderer makes its own surface from Native()
            m_api = desc.api;
            u32 flags = 0;
            if (!desc.resizable) { flags |= RGFW_windowNoResize; }
            Placement at = Place(desc);
            const bool startFull = StartFullscreen(desc, flags, at);
            m_window = RGFW_createWindow(desc.title.c_str(), at.x, at.y, at.w, at.h, static_cast<RGFW_windowFlags>(flags));
            AfterCreate(desc);
            if (m_window && desc.fullscreen) { startFull ? ShowFullscreen() : SetFullscreen(true); }
            if (m_window && (desc.api == GraphicsApi::Vulkan || desc.api == GraphicsApi::Metal || desc.api == GraphicsApi::Software)) {
                m_native = std::make_unique<RgfwNativeContext>(*this, desc.api);
                m_native->SetVSync(desc.vsync);
            }
            return m_window != nullptr;
        }
#if !MACRO_GRAPHICS_OPENGL
        return false; // OpenGL is not compiled in (the platform module falls back to an API that is)
#else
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

        u32 flags = RGFW_windowOpenGL;
        if (!desc.resizable) { flags |= RGFW_windowNoResize; }
        Placement at = Place(desc);
        const bool startFull = StartFullscreen(desc, flags, at);
        m_window = RGFW_createWindow(desc.title.c_str(), at.x, at.y, at.w, at.h, static_cast<RGFW_windowFlags>(flags));
        AfterCreate(desc);
        if (!m_window) { return false; }
        if (desc.fullscreen) { startFull ? ShowFullscreen() : SetFullscreen(true); }
        m_context = std::make_unique<RgfwGLContext>(m_window, m_api);
        m_context->MakeCurrent();
        m_context->SetVSync(desc.vsync);
        return true;
#endif
    }

    struct Placement { i32 x = 0, y = 0, w = 0, h = 0; };
    /// Size before the window exists (the monitor is chosen after, see PlaceOnMonitor).
    static Placement Place(const WindowDesc& desc) { return {0, 0, desc.width, desc.height}; }
    /// Centre in the work area (no taskbar/menu bar) of the monitor the window opened on, never larger than it.
    /// Window units are pixels on Windows/X11 and points on macOS/Wayland. A size given on the command line is pixels (the
    /// image the renderer draws), converted to points where needed; the default size is multiplied by the monitor's
    /// scale (150% -> 1920x1080 for 1280x720; on a Retina Mac 1280x720 points = 2560x1440 pixels).
    /// RGFW's "primary" monitor is just the first one it listed (on a multi-monitor PC it can be off to the side),
    /// so the window's own monitor is used, as RGFW_windowCenter does.
    void PlaceOnMonitor(const WindowDesc& desc) {
        RGFW_monitor* monitor = RGFW_window_getMonitor(m_window);
        if (!monitor) { return; }
        i32 w = desc.width, h = desc.height;
#if defined(__APPLE__)
        const bool pointUnits = true;
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
        const bool pointUnits = RGFW_usingWayland();
#else
        const bool pointUnits = false;
#endif
        const float sx = monitor->scaleX > 0.0f ? monitor->scaleX : 1.0f, sy = monitor->scaleY > 0.0f ? monitor->scaleY : 1.0f;
        if (desc.scaleToMonitor && !pointUnits) { // default size: as large on screen as 1280x720 at 100%
            w = static_cast<i32>(static_cast<float>(w) * sx + 0.5f);
            h = static_cast<i32>(static_cast<float>(h) * sy + 0.5f);
        } else if (!desc.scaleToMonitor && pointUnits) { // --size is pixels: 1920x1080 on a 2x Retina = 960x540 points
            w = static_cast<i32>(static_cast<float>(w) / sx + 0.5f);
            h = static_cast<i32>(static_cast<float>(h) / sy + 0.5f);
        }
        i32 ax = monitor->x, ay = monitor->y, aw = 0, ah = 0;
        if (!RGFW_monitor_getWorkarea(monitor, &ax, &ay, &aw, &ah) || aw <= 0 || ah <= 0) {
            ax = monitor->x, ay = monitor->y, aw = monitor->mode.w, ah = monitor->mode.h;
        }
        if (aw <= 0 || ah <= 0) { return; }
        const i32 titleBar = ah / 20; // the work area includes the title bar; leave room for it
        // The default leaves a margin in the work area so it reads as a window. A size the user gave is kept exactly
        // unless it is larger than the whole monitor (then the window overlaps the taskbar / title bar area).
        const bool exact = !desc.scaleToMonitor && monitor->mode.w > 0 && monitor->mode.h > 0;
        const float maxW = exact ? static_cast<float>(monitor->mode.w) : static_cast<float>(aw) * 0.85f;
        const float maxH = exact ? static_cast<float>(monitor->mode.h) : static_cast<float>(ah - titleBar) * 0.85f;
        if (static_cast<float>(w) > maxW || static_cast<float>(h) > maxH) { // shrink, keeping the aspect ratio
            const float k = std::min(maxW / static_cast<float>(w), maxH / static_cast<float>(h));
            w = static_cast<i32>(static_cast<float>(w) * k), h = static_cast<i32>(static_cast<float>(h) * k);
        }
        RGFW_window_resize(m_window, w, h);
        const i32 px = std::max(monitor->x, ax + (aw - w) / 2), py = std::max(monitor->y, ay + titleBar / 2 + (ah - titleBar - h) / 2);
        RGFW_window_move(m_window, px, py);
        LogPrintf(LogLevel::Info, "[Platform] Window placed at %d,%d (%dx%d) on a %dx%d monitor at %d,%d (work area %d,%d %dx%d, scale %.2f)\n",
                     px, py, w, h, monitor->mode.w, monitor->mode.h,
                     monitor->x, monitor->y, ax, ay, aw, ah, static_cast<double>(monitor->scaleX));
    }
    void AfterCreate(const WindowDesc& desc) {
        if (!m_window) { return; }
        PlaceOnMonitor(desc);
        OwnFullscreenMac();
        RGFW_window_setUserPtr(m_window, this);
#if defined(_WIN32)
        // Win32 moves and resizes windows in a modal loop inside DispatchMessage, so PollEvents does not return
        // while the title bar is held and the game froze. RGFW (RGFW_ADVANCED_SMOOTH_RESIZE, set in rgfw_impl.c)
        // runs a timer in that loop and sends a refresh event from it: run frames from there, as on macOS.
        RGFW_setEventCallback(RGFW_windowRefresh, [](const RGFW_event* e) {
            if (auto* self = e && e->common.win ? static_cast<RgfwWindow*>(RGFW_window_getUserPtr(e->common.win)) : nullptr) { self->OnTimer(); }
        });
#endif
    }

    void Destroy() override {
        m_pump = nullptr;
#if defined(__APPLE__)
        if (m_timer) { CFRunLoopTimerInvalidate(m_timer); CFRelease(m_timer); m_timer = nullptr; }
#endif
        if (m_surface) { RGFW_surface_free(m_surface); m_surface = nullptr; }
        m_context.reset();
        m_native.reset();
        if (m_window) { RGFW_window_close(m_window); m_window = nullptr; }
        if (m_initialised) { RGFW_deinit(); m_initialised = false; }
    }

    void SetBlockedPump(std::function<void()> pump) override {
        m_pump = std::move(pump);
#if defined(__APPLE__)
        if (m_pump && !m_timer) {
            // AppKit handles a menu click (and live resizing) inside sendEvent: it spins its own loop in the
            // event-tracking mode until the menu closes, so RGFW_pollEvents does not return and the game stops.
            // A timer in the common modes still fires in that loop: when a poll has been stuck for more than a
            // frame, run frames from the timer instead.
            CFRunLoopTimerContext tc{};
            tc.info = this;
            m_timer = CFRunLoopTimerCreate(nullptr, CFAbsoluteTimeGetCurrent() + 1.0 / 60.0, 1.0 / 60.0, 0, 0,
                [](CFRunLoopTimerRef, void* self) { static_cast<RgfwWindow*>(self)->OnTimer(); }, &tc);
            CFRunLoopAddTimer(CFRunLoopGetMain(), m_timer, kCFRunLoopCommonModes);
        }
#endif
    }

    void PollEvents(EventBus& events) override {
        if (!m_window) { return; }
        m_pollStart = std::chrono::steady_clock::now();
        m_polling = true;
        RGFW_pollEvents();
        m_polling = false;
        RGFW_event e;
        const float height = Size().y;
        while (RGFW_window_checkEvent(m_window, &e)) {
            switch (e.type) {
                case RGFW_keyPressed:
                case RGFW_keyReleased: {
                    const Key key = TranslateKey(e.key.value);
                    if (key != Key::Unknown) { OnKey(events, key, e.type == RGFW_keyPressed); }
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
                    events.Publish(MouseMoveEvent{pos, m_mouseSeen ? pos - m_mouse : Vec2{}});
                    m_mouseSeen = true;
                    m_mouse = pos;
                    break;
                }
                case RGFW_windowResized:
                case RGFW_windowMaximized:
                case RGFW_windowRestored: {
                    const Vec2 fb = m_context ? m_context->FramebufferSize() : Size();
                    events.Publish(WindowResizedEvent{Size(), fb});
                    break;
                }
                case RGFW_windowFocusIn: events.Publish(WindowFocusEvent{true}); break;
                case RGFW_windowFocusOut:
                    ReleaseKeys(events, false); // keys released while another window has focus never send key-ups
                    events.Publish(WindowFocusEvent{false});
                    break;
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
#if !defined(__APPLE__)
    void OwnFullscreenMac() {}
#endif
#if defined(__APPLE__)
    // macOS: the system's own fullscreen (its own Space, menu bar on hover at the top, green button, Ctrl+Cmd+F and
    // Globe+F) - every Mac app behaves this way, and the OS answers its shortcuts itself, so we only ask it to toggle.
    // The state is read back from the window: the user (or the OS) can change it without us.
    static constexpr unsigned long kStyleFullScreen = 1ul << 14; // NSWindowStyleMaskFullScreen
    id WindowMac() const { return m_window ? static_cast<id>(RGFW_window_getWindow_OSX(m_window)) : nullptr; }
    void OwnFullscreenMac() { // make sure the window may go fullscreen (FullScreenPrimary), whatever RGFW set up
        if (id window = WindowMac()) {
            unsigned long behaviour = reinterpret_cast<unsigned long (*)(id, SEL)>(objc_msgSend)(window, sel_registerName("collectionBehavior"));
            behaviour = (behaviour & ~(1ul << 9)) | (1ul << 7); // not FullScreenNone, FullScreenPrimary
            reinterpret_cast<void (*)(id, SEL, unsigned long)>(objc_msgSend)(window, sel_registerName("setCollectionBehavior:"), behaviour);
        }
    }
    bool IsFullscreenMac() const {
        id window = WindowMac();
        return window && (reinterpret_cast<unsigned long (*)(id, SEL)>(objc_msgSend)(window, sel_registerName("styleMask")) & kStyleFullScreen) != 0;
    }
#endif

    // macOS: a window made fullscreen at launch with toggleFullScreen: first shows centred, then animates into its own
    // Space while the old frame lingers. Instead it starts hidden, borderless and screen-sized, goes borderless
    // fullscreen, and only then is shown. (F11 later still uses the native Space transition.)
    bool StartFullscreen(const WindowDesc& desc, u32& flags, Placement& at) {
#if defined(__APPLE__)
        if (!desc.fullscreen) { return false; }
        if (RGFW_monitor* m = RGFW_getPrimaryMonitor(); m && m->mode.w > 0) { at.x = 0, at.y = 0, at.w = m->mode.w, at.h = m->mode.h; }
        flags |= RGFW_windowHide | RGFW_windowNoBorder;
        return true;
#else
        (void)desc, (void)flags, (void)at;
        return false;
#endif
    }
    // (RGFW's own borderless mode calls toggleFullScreen: on macOS too - the Space animation again - so this is done
    // here: above the menu bar, menu bar and Dock hidden, then shown.)
    void ShowFullscreen() {
#if defined(__APPLE__)
        MacBorderless(true);
#else
        RGFW_window_setFullscreen(m_window, RGFW_fullscreenBorderless);
#endif
        RGFW_window_show(m_window);
        m_borderlessFull = true, m_fullscreen = true;
    }
#if defined(__APPLE__)
    void MacBorderless(bool on) {
        id app = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSApplication")), sel_registerName("sharedApplication"));
        // NSApplicationPresentationHideDock (1 << 1) | NSApplicationPresentationHideMenuBar (1 << 3)
        reinterpret_cast<void (*)(id, SEL, unsigned long)>(objc_msgSend)(app, sel_registerName("setPresentationOptions:"), on ? (1ul << 1) | (1ul << 3) : 0ul);
        reinterpret_cast<void (*)(id, SEL, long)>(objc_msgSend)(WindowMac(), sel_registerName("setLevel:"), on ? 25 : 0); // above the menu bar
    }
#endif
    void SetFullscreen(bool fullscreen) override {
        if (!m_window || fullscreen == IsFullscreen()) { return; }
        if (m_borderlessFull) { // (leaving the launch-time borderless fullscreen: a normal centred window)
#if defined(__APPLE__)
            MacBorderless(false);
            RGFW_window_setBorder(m_window, 1);
            RGFW_window_resize(m_window, 1280, 720);
            RGFW_window_center(m_window);
#else
            RGFW_window_setFullscreen(m_window, RGFW_fullscreenNone);
#endif
            m_borderlessFull = false, m_fullscreen = false;
            return;
        }
#if defined(__APPLE__)
        reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(WindowMac(), sel_registerName("toggleFullScreen:"), nullptr);
#else
        RGFW_window_setFullscreen(m_window, fullscreen ? RGFW_fullscreenBorderless : RGFW_fullscreenNone);
#endif
        m_fullscreen = fullscreen;
    }
#if defined(__APPLE__)
    float RefreshRate() const override {
        RGFW_monitor* monitor = m_window ? RGFW_window_getMonitor(m_window) : nullptr;
        return monitor ? static_cast<float>(monitor->mode.refreshRate) : 0.0f;
    }
    bool IsFullscreen() const override { return m_borderlessFull || IsFullscreenMac(); }
#else
    bool IsFullscreen() const override { return m_fullscreen; }
#endif
    void SetCursorVisible(bool visible) override { if (m_window) { RGFW_window_showMouse(m_window, visible); } }
    IClipboard* Clipboard() override { return this; }
    std::string GetText() override {
        const RGFW_dataTransfer* data = RGFW_readClipboardString();
        if (!data || !data->data) { return {}; }
        // up to the first NUL: lengths from the platform can overshoot the string (macOS gave a maximum, not the size)
        std::string text(data->data, ::strnlen(data->data, data->length));
        return text;
    }
    void SetText(std::string_view text) override {
        std::string copy(text);
        // length counts the terminator: Windows converts with it into a buffer of `length` UTF-16 units, and without
        // room for it the conversion failed part-way ("wasd" was copied as "was")
        RGFW_dataTransfer data{copy.c_str(), copy.size() + 1, RGFW_dataText};
        RGFW_writeClipboard(&data);
    }
    IGraphicsContext* GraphicsContext() override { return m_context ? m_context.get() : m_native.get(); }
    NativeWindow Native() const override {
        NativeWindow n;
        if (!m_window) { return n; }
        i32 w = 0, h = 0;
        PixelSize(m_window, w, h);
        n.width = std::uint32_t(w > 0 ? w : 0), n.height = std::uint32_t(h > 0 ? h : 0);
        n.blitRgba8 = &RgfwWindow::BlitRgba8;
        n.blitUser = const_cast<RgfwWindow*>(this);
        n.blitBgra = kSurfaceBgra;
#if defined(_WIN32)
        n.system = NativeWindow::System::Win32, n.window = RGFW_window_getHWND(m_window);
#elif defined(__APPLE__)
        n.system = NativeWindow::System::Cocoa, n.window = RGFW_window_getView_OSX(m_window);
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
        if (RGFW_usingWayland()) {
            n.system = NativeWindow::System::Wayland, n.display = RGFW_getDisplay_Wayland(), n.window = RGFW_window_getWindow_Wayland(m_window);
        } else {
            n.system = NativeWindow::System::X11, n.display = RGFW_getDisplay_X11();
            n.window = reinterpret_cast<void*>(static_cast<std::uintptr_t>(RGFW_window_getWindow_X11(m_window)));
        }
#endif
        return n;
    }

private:
    void OnTimer() {
        if (!m_polling || !m_pump) { return; }
        using namespace std::chrono;
        if (steady_clock::now() - m_pollStart < milliseconds(20)) { return; } // an ordinary poll takes microseconds
        m_pump();
    }
#if defined(__APPLE__) || defined(__EMSCRIPTEN__)
    static constexpr bool kSurfaceBgra = false;
#else
    static constexpr bool kSurfaceBgra = true; // XImage (24-bit TrueColor), DIB and wl_shm buffers are B,G,R,A in memory
#endif
    /// NativeWindow::blitRgba8: RGFW keeps a native image (XImage, DIB, CGImage data...) for the surface and
    /// converts our RGBA into it on blit. The surface is remade when the size changes.
    static void BlitRgba8(void* user, const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height) {
        auto& self = *static_cast<RgfwWindow*>(user);
        if (!self.m_window || width == 0 || height == 0) { return; }
        if (!self.m_surface || width != self.m_surfaceW || height != self.m_surfaceH) {
            if (self.m_surface) { RGFW_surface_free(self.m_surface); self.m_surface = nullptr; }
            self.m_surfacePixels.assign(std::size_t(width) * height * 4, 0);
            self.m_surface = RGFW_window_createSurface(self.m_window, self.m_surfacePixels.data(), i32(width), i32(height),
                                                       kSurfaceBgra ? RGFW_formatBGRA8 : RGFW_formatRGBA8);
            if (!self.m_surface) { return; }
            self.m_surfaceW = width, self.m_surfaceH = height;
        }
        std::memcpy(self.m_surfacePixels.data(), pixels, self.m_surfacePixels.size());
        RGFW_window_blitSurface(self.m_window, self.m_surface);
    }
    RGFW_surface* m_surface = nullptr;
    std::vector<std::uint8_t> m_surfacePixels;
    std::uint32_t m_surfaceW = 0, m_surfaceH = 0;

    /// Key state is tracked here (repeat = already down), not taken from RGFW: macOS sends no key-up for a key
    /// released while Cmd is held, so RGFW would think it is still down and report the next press as a repeat
    /// (Ctrl+Cmd+F then only worked when Cmd happened to be released last). Releasing Cmd releases the keys that
    /// were pressed with it.
    void OnKey(EventBus& events, macro::Key key, bool down) {
        bool& state = m_keyDown[static_cast<std::size_t>(key)];
        const bool repeat = down && state;
        state = down;
        if (down && !IsModifier(key) && (IsDown(Key::LeftSuper) || IsDown(Key::RightSuper))) { m_pressedWithCmd[static_cast<std::size_t>(key)] = true; }
        events.Publish(KeyEvent{key, down, repeat});
        if (!down && (key == Key::LeftSuper || key == Key::RightSuper) && !IsDown(Key::LeftSuper) && !IsDown(Key::RightSuper)) { ReleaseKeys(events, true); }
    }
    void ReleaseKeys(EventBus& events, bool onlyPressedWithCmd) {
        for (std::size_t k = 0; k < m_keyDown.size(); ++k) {
            if (m_keyDown[k] && (!onlyPressedWithCmd || m_pressedWithCmd[k])) {
                m_keyDown[k] = false;
                events.Publish(KeyEvent{static_cast<macro::Key>(k), false, false});
            }
            m_pressedWithCmd[k] = false;
        }
    }
    bool IsDown(macro::Key key) const { return m_keyDown[static_cast<std::size_t>(key)]; }
    static bool IsModifier(macro::Key k) { return k >= macro::Key::LeftShift && k <= macro::Key::RightSuper; }
    std::array<bool, static_cast<std::size_t>(macro::Key::Count)> m_keyDown{}, m_pressedWithCmd{};

    std::function<void()> m_pump;
    std::chrono::steady_clock::time_point m_pollStart{};
    bool m_polling = false;
#if defined(__APPLE__)
    CFRunLoopTimerRef m_timer = nullptr;
#endif
    bool m_fullscreen = false;
    RGFW_window* m_window = nullptr;
    std::unique_ptr<IGraphicsContext> m_context; ///< the GL context (OpenGL windows)
    std::unique_ptr<RgfwNativeContext> m_native;
    GraphicsApi m_api = GraphicsApi::OpenGL33;
    Vec2 m_mouse{};
    bool m_mouseSeen = false;
    bool m_borderlessFull = false; ///< macOS launch-time fullscreen (borderless, not a Space) // (the first move reports no delta: the start position is unknown)
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IWindow> CreateDefaultWindow() { return std::make_unique<RgfwWindow>(); }

} // namespace macro
