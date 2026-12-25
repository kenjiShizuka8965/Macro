// Web (WebAssembly) backend for the platform module - no Emscripten.
//
// The page's JavaScript (apps/web/macro_web.js) owns the <canvas> and its WebGL2 context. It forwards
// DOM events into the exported functions below; WebWindow republishes them as the same core events
// RgfwWindow produces. WebGLContext resolves "glXxx" names to WebAssembly *imports* implemented by the
// JS WebGL2 shim, so the unchanged GLRenderDevice drives WebGL through its normal GetProcAddress path.
#include <cstring>
#include <string_view>
#include <vector>
#include "macro/platform/IWindow.hpp"
#include "macro/core/TextEdit.hpp" // AppendUtf8

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))
#define MACRO_GL_IMPORT(name) __attribute__((import_module("webgl"), import_name(#name)))
extern "C" {
__attribute__((import_module("webgl"), import_name("macro_web_set_fullscreen"))) void macro_web_set_fullscreen(int on);
__attribute__((import_module("webgl"), import_name("macro_web_clipboard_write"))) void macro_web_clipboard_write(const char* text, int length);
__attribute__((import_module("webgl"), import_name("macro_web_is_fullscreen"))) int macro_web_is_fullscreen();
}

namespace {
using GLenum = unsigned int; using GLuint = unsigned int; using GLint = int; using GLsizei = int;
using GLboolean = unsigned char; using GLfloat = float; using GLbitfield = unsigned int; using GLchar = char;
using GLsizeiptr = long; using GLubyte = unsigned char;
using GLintptr = long;
}

extern "C" {
MACRO_GL_IMPORT(glViewport) void web_glViewport(GLint, GLint, GLsizei, GLsizei);
MACRO_GL_IMPORT(glScissor) void web_glScissor(GLint, GLint, GLsizei, GLsizei);
MACRO_GL_IMPORT(glReadPixels) void web_glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
MACRO_GL_IMPORT(glClearColor) void web_glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
MACRO_GL_IMPORT(glClear) void web_glClear(GLbitfield);
MACRO_GL_IMPORT(glEnable) void web_glEnable(GLenum);
MACRO_GL_IMPORT(glDisable) void web_glDisable(GLenum);
MACRO_GL_IMPORT(glBlendFunc) void web_glBlendFunc(GLenum, GLenum);
MACRO_GL_IMPORT(glGetError) GLenum web_glGetError();
MACRO_GL_IMPORT(glGenTextures) void web_glGenTextures(GLsizei, GLuint*);
MACRO_GL_IMPORT(glDeleteTextures) void web_glDeleteTextures(GLsizei, const GLuint*);
MACRO_GL_IMPORT(glBindTexture) void web_glBindTexture(GLenum, GLuint);
MACRO_GL_IMPORT(glTexImage2D) void web_glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
MACRO_GL_IMPORT(glTexSubImage2D) void web_glTexSubImage2D(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
MACRO_GL_IMPORT(glTexParameteri) void web_glTexParameteri(GLenum, GLenum, GLint);
MACRO_GL_IMPORT(glPixelStorei) void web_glPixelStorei(GLenum, GLint);
MACRO_GL_IMPORT(glActiveTexture) void web_glActiveTexture(GLenum);
MACRO_GL_IMPORT(glCreateShader) GLuint web_glCreateShader(GLenum);
MACRO_GL_IMPORT(glShaderSource) void web_glShaderSource(GLuint, GLsizei, const GLchar* const*, const GLint*);
MACRO_GL_IMPORT(glCompileShader) void web_glCompileShader(GLuint);
MACRO_GL_IMPORT(glGetShaderiv) void web_glGetShaderiv(GLuint, GLenum, GLint*);
MACRO_GL_IMPORT(glGetShaderInfoLog) void web_glGetShaderInfoLog(GLuint, GLsizei, GLsizei*, GLchar*);
MACRO_GL_IMPORT(glDeleteShader) void web_glDeleteShader(GLuint);
MACRO_GL_IMPORT(glCreateProgram) GLuint web_glCreateProgram();
MACRO_GL_IMPORT(glAttachShader) void web_glAttachShader(GLuint, GLuint);
MACRO_GL_IMPORT(glBindAttribLocation) void web_glBindAttribLocation(GLuint, GLuint, const GLchar*);
MACRO_GL_IMPORT(glLinkProgram) void web_glLinkProgram(GLuint);
MACRO_GL_IMPORT(glGetProgramiv) void web_glGetProgramiv(GLuint, GLenum, GLint*);
MACRO_GL_IMPORT(glGetProgramInfoLog) void web_glGetProgramInfoLog(GLuint, GLsizei, GLsizei*, GLchar*);
MACRO_GL_IMPORT(glDeleteProgram) void web_glDeleteProgram(GLuint);
MACRO_GL_IMPORT(glUseProgram) void web_glUseProgram(GLuint);
MACRO_GL_IMPORT(glGetUniformLocation) GLint web_glGetUniformLocation(GLuint, const GLchar*);
MACRO_GL_IMPORT(glUniform1i) void web_glUniform1i(GLint, GLint);
MACRO_GL_IMPORT(glUniformMatrix3fv) void web_glUniformMatrix3fv(GLint, GLsizei, GLboolean, const GLfloat*);
MACRO_GL_IMPORT(glGenVertexArrays) void web_glGenVertexArrays(GLsizei, GLuint*);
MACRO_GL_IMPORT(glBindVertexArray) void web_glBindVertexArray(GLuint);
MACRO_GL_IMPORT(glDeleteVertexArrays) void web_glDeleteVertexArrays(GLsizei, const GLuint*);
MACRO_GL_IMPORT(glGenBuffers) void web_glGenBuffers(GLsizei, GLuint*);
MACRO_GL_IMPORT(glBindBuffer) void web_glBindBuffer(GLenum, GLuint);
MACRO_GL_IMPORT(glBufferData) void web_glBufferData(GLenum, GLsizeiptr, const void*, GLenum);
MACRO_GL_IMPORT(glBufferSubData) void web_glBufferSubData(GLenum, GLintptr, GLsizeiptr, const void*);
MACRO_GL_IMPORT(glDeleteBuffers) void web_glDeleteBuffers(GLsizei, const GLuint*);
MACRO_GL_IMPORT(glVertexAttribPointer) void web_glVertexAttribPointer(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
MACRO_GL_IMPORT(glEnableVertexAttribArray) void web_glEnableVertexAttribArray(GLuint);
MACRO_GL_IMPORT(glDrawElements) void web_glDrawElements(GLenum, GLsizei, GLenum, const void*);
MACRO_GL_IMPORT(glDrawArraysInstanced) void web_glDrawArraysInstanced(GLenum, GLint, GLsizei, GLsizei);
MACRO_GL_IMPORT(glCopyTexSubImage2D) void web_glCopyTexSubImage2D(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
MACRO_GL_IMPORT(glVertexAttribDivisor) void web_glVertexAttribDivisor(GLuint, GLuint);
MACRO_GL_IMPORT(glUniform1f) void web_glUniform1f(GLint, GLfloat);
MACRO_GL_IMPORT(glUniform2f) void web_glUniform2f(GLint, GLfloat, GLfloat);
MACRO_GL_IMPORT(glUniform3f) void web_glUniform3f(GLint, GLfloat, GLfloat, GLfloat);
MACRO_GL_IMPORT(glUniform4f) void web_glUniform4f(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
MACRO_GL_IMPORT(glUniform4fv) void web_glUniform4fv(GLint, GLsizei, const GLfloat*);
MACRO_GL_IMPORT(glUniformMatrix4fv) void web_glUniformMatrix4fv(GLint, GLsizei, GLboolean, const GLfloat*);
MACRO_GL_IMPORT(glGenFramebuffers) void web_glGenFramebuffers(GLsizei, GLuint*);
MACRO_GL_IMPORT(glDeleteFramebuffers) void web_glDeleteFramebuffers(GLsizei, const GLuint*);
MACRO_GL_IMPORT(glBindFramebuffer) void web_glBindFramebuffer(GLenum, GLuint);
MACRO_GL_IMPORT(glFramebufferTexture2D) void web_glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
MACRO_GL_IMPORT(glFramebufferRenderbuffer) void web_glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint);
MACRO_GL_IMPORT(glCheckFramebufferStatus) GLenum web_glCheckFramebufferStatus(GLenum);
MACRO_GL_IMPORT(glGenRenderbuffers) void web_glGenRenderbuffers(GLsizei, GLuint*);
MACRO_GL_IMPORT(glDeleteRenderbuffers) void web_glDeleteRenderbuffers(GLsizei, const GLuint*);
MACRO_GL_IMPORT(glBindRenderbuffer) void web_glBindRenderbuffer(GLenum, GLuint);
MACRO_GL_IMPORT(glRenderbufferStorage) void web_glRenderbufferStorage(GLenum, GLenum, GLsizei, GLsizei);
MACRO_GL_IMPORT(glDrawBuffers) void web_glDrawBuffers(GLsizei, const GLenum*);
MACRO_GL_IMPORT(glDepthFunc) void web_glDepthFunc(GLenum);
MACRO_GL_IMPORT(glDepthMask) void web_glDepthMask(GLboolean);
MACRO_GL_IMPORT(glCullFace) void web_glCullFace(GLenum);
MACRO_GL_IMPORT(glFrontFace) void web_glFrontFace(GLenum);
MACRO_GL_IMPORT(glPolygonOffset) void web_glPolygonOffset(GLfloat, GLfloat);
MACRO_GL_IMPORT(glGenerateMipmap) void web_glGenerateMipmap(GLenum);
}

namespace macro {
namespace {

const GLubyte* WebGetString(GLenum) { return reinterpret_cast<const GLubyte*>("WebGL 2.0 (MacroEngine web shim)"); }

struct ProcEntry { std::string_view name; IGraphicsContext::ProcAddress fn; };
#define MACRO_PROC(name) ProcEntry{#name, reinterpret_cast<IGraphicsContext::ProcAddress>(&web_##name)}
const ProcEntry kProcs[] = {
    {"glGetString", reinterpret_cast<IGraphicsContext::ProcAddress>(&WebGetString)},
    MACRO_PROC(glViewport), MACRO_PROC(glScissor), MACRO_PROC(glReadPixels), MACRO_PROC(glClearColor), MACRO_PROC(glClear), MACRO_PROC(glEnable), MACRO_PROC(glDisable),
    MACRO_PROC(glBlendFunc), MACRO_PROC(glGetError), MACRO_PROC(glGenTextures), MACRO_PROC(glDeleteTextures),
    MACRO_PROC(glBindTexture), MACRO_PROC(glTexImage2D), MACRO_PROC(glTexSubImage2D), MACRO_PROC(glTexParameteri), MACRO_PROC(glPixelStorei),
    MACRO_PROC(glActiveTexture), MACRO_PROC(glCreateShader), MACRO_PROC(glShaderSource), MACRO_PROC(glCompileShader),
    MACRO_PROC(glGetShaderiv), MACRO_PROC(glGetShaderInfoLog), MACRO_PROC(glDeleteShader), MACRO_PROC(glCreateProgram),
    MACRO_PROC(glAttachShader), MACRO_PROC(glBindAttribLocation), MACRO_PROC(glLinkProgram), MACRO_PROC(glGetProgramiv),
    MACRO_PROC(glGetProgramInfoLog), MACRO_PROC(glDeleteProgram), MACRO_PROC(glUseProgram), MACRO_PROC(glGetUniformLocation),
    MACRO_PROC(glUniform1i), MACRO_PROC(glUniformMatrix3fv), MACRO_PROC(glGenVertexArrays), MACRO_PROC(glBindVertexArray),
    MACRO_PROC(glDeleteVertexArrays), MACRO_PROC(glGenBuffers), MACRO_PROC(glBindBuffer), MACRO_PROC(glBufferData), MACRO_PROC(glBufferSubData),
    MACRO_PROC(glDeleteBuffers), MACRO_PROC(glVertexAttribPointer), MACRO_PROC(glEnableVertexAttribArray),
    MACRO_PROC(glDrawElements), MACRO_PROC(glDrawArraysInstanced), MACRO_PROC(glCopyTexSubImage2D), MACRO_PROC(glVertexAttribDivisor),
    MACRO_PROC(glUniform1f), MACRO_PROC(glUniform2f),
    MACRO_PROC(glUniform3f), MACRO_PROC(glUniform4f), MACRO_PROC(glUniform4fv), MACRO_PROC(glUniformMatrix4fv),
    MACRO_PROC(glGenFramebuffers), MACRO_PROC(glDeleteFramebuffers), MACRO_PROC(glBindFramebuffer), MACRO_PROC(glFramebufferTexture2D),
    MACRO_PROC(glFramebufferRenderbuffer), MACRO_PROC(glCheckFramebufferStatus), MACRO_PROC(glGenRenderbuffers),
    MACRO_PROC(glDeleteRenderbuffers), MACRO_PROC(glBindRenderbuffer), MACRO_PROC(glRenderbufferStorage), MACRO_PROC(glDrawBuffers),
    MACRO_PROC(glDepthFunc), MACRO_PROC(glDepthMask), MACRO_PROC(glCullFace), MACRO_PROC(glFrontFace), MACRO_PROC(glPolygonOffset),
    MACRO_PROC(glGenerateMipmap),
};
#undef MACRO_PROC

/// Raw DOM event captured by the exported entry points, drained in PollEvents.
struct WebEvent {
    enum class Type { Key, Text, MouseMove, MouseButton, Wheel, Resize, Focus, Touch, Motion, Paste } type;
    int a = 0, b = 0, c = 0;
    float x = 0, y = 0, z = 0, w = 0;
    float gx = 0, gy = 0, gz = 0; ///< Motion: rotation rate (rad/s); `c` = 1 when the device has a gyro
};

struct WebState {
    std::vector<WebEvent> queue;
    Vec2 size{1280, 720};
    Vec2 framebuffer{1280, 720};
    Vec2 mouse{};
    std::string pasting;              ///< being received from JS
    std::vector<std::string> pastes;  ///< complete, waiting for PollEvents (WebEvent::Paste.a indexes)
};
WebState g_web;

class WebGLContext final : public IGraphicsContext {
public:
    GraphicsApi Api() const override { return GraphicsApi::WebGL2; }
    void MakeCurrent() override {}
    void Present() override {} // the browser presents when the animation-frame callback returns
    void SetVSync(bool) override {} // requestAnimationFrame is always display-synchronised
    Vec2 FramebufferSize() const override { return g_web.framebuffer; }
    ProcAddress GetProcAddress(const char* name) const override {
        for (const auto& p : kProcs) { if (p.name == name) { return p.fn; } }
        return nullptr;
    }
    void* NativeSurface() const override { return nullptr; }
};

/// WebGPU: macro_web.js configured the canvas for WebGPU before the engine started (MacroWebGpu.init({canvas}));
/// the gfx renderer presents into it itself.
class WebGpuCanvasContext final : public IGraphicsContext {
public:
    GraphicsApi Api() const override { return GraphicsApi::WebGPU; }
    void MakeCurrent() override {}
    void Present() override {}
    void SetVSync(bool) override {}
    Vec2 FramebufferSize() const override { return g_web.framebuffer; }
    ProcAddress GetProcAddress(const char*) const override { return nullptr; }
    void* NativeSurface() const override {
        m_native.system = NativeWindow::System::Web;
        m_native.width = static_cast<std::uint32_t>(g_web.framebuffer.x), m_native.height = static_cast<std::uint32_t>(g_web.framebuffer.y);
        return &m_native;
    }

private:
    mutable NativeWindow m_native;
};

class WebWindow final : public IWindow, public IClipboard {
public:
    bool Create(const WindowDesc& desc) override { // the canvas already exists
        m_webgpu = desc.api == GraphicsApi::WebGPU;
        return true;
    }
    void Destroy() override {}
    void PollEvents(EventBus& events) override {
        auto queue = std::move(g_web.queue);
        g_web.queue.clear();
        auto pastes = std::move(g_web.pastes);
        g_web.pastes.clear();
        for (const WebEvent& e : queue) {
            switch (e.type) {
                case WebEvent::Type::Key:
                    if (e.a > 0 && e.a < static_cast<int>(Key::Count)) { events.Publish(KeyEvent{static_cast<Key>(e.a), e.b != 0, e.c != 0}); }
                    break;
                case WebEvent::Type::Text: events.Publish(TextInputEvent{static_cast<char32_t>(e.a)}); break;
                case WebEvent::Type::Paste:
                    if (std::size_t(e.a) < pastes.size()) {
                        m_clipboard = pastes[std::size_t(e.a)];
                        events.Publish(PasteEvent{m_clipboard});
                    }
                    break;
                case WebEvent::Type::MouseMove: {
                    const Vec2 p{e.x, e.y};
                    events.Publish(MouseMoveEvent{p, p - g_web.mouse});
                    g_web.mouse = p;
                    break;
                }
                case WebEvent::Type::MouseButton:
                    if (e.a >= 0 && e.a < static_cast<int>(MouseButton::Count)) {
                        events.Publish(MouseButtonEvent{static_cast<MouseButton>(e.a), e.b != 0, g_web.mouse});
                    }
                    break;
                case WebEvent::Type::Wheel: events.Publish(MouseWheelEvent{{e.x, e.y}}); break;
                case WebEvent::Type::Resize: events.Publish(WindowResizedEvent{g_web.size, g_web.framebuffer}); break;
                case WebEvent::Type::Focus: events.Publish(WindowFocusEvent{e.a != 0}); break;
                case WebEvent::Type::Touch:
                    if (e.b >= 0 && e.b <= 3) { events.Publish(TouchEvent{e.a, static_cast<TouchEvent::Phase>(e.b), {e.x, e.y}}); }
                    break;
                case WebEvent::Type::Motion: events.Publish(MotionEvent{e.x, e.y, e.z, e.gx, e.gy, e.gz, e.c != 0}); break;
            }
        }
    }
    bool ShouldClose() const override { return false; }
    Vec2 Size() const override { return g_web.size; }
    void SetTitle(const std::string&) override {}
    // The page owns fullscreen: request it through the browser's Fullscreen API (allowed for a few seconds
    // after a key press, which is when this runs). The page reports the actual state back (resize events).
    void SetFullscreen(bool fullscreen) override { macro_web_set_fullscreen(fullscreen ? 1 : 0); }
    bool IsFullscreen() const override { return macro_web_is_fullscreen() != 0; }
    void SetCursorVisible(bool) override {}
    IGraphicsContext* GraphicsContext() override { return m_webgpu ? static_cast<IGraphicsContext*>(&m_gpu) : &m_context; }
    // Clipboard: writes go to the browser's; reads only through paste events (browsers allow nothing else).
    IClipboard* Clipboard() override { return this; }
    std::string GetText() override { return m_clipboard; }
    void SetText(std::string_view text) override {
        m_clipboard = std::string(text);
        macro_web_clipboard_write(m_clipboard.data(), int(m_clipboard.size()));
    }
    bool CanRead() const override { return false; }
    NativeWindow Native() const override { return m_webgpu ? *static_cast<const NativeWindow*>(m_gpu.NativeSurface()) : NativeWindow{}; }

private:
    WebGLContext m_context;
    WebGpuCanvasContext m_gpu;
    bool m_webgpu = false;
    std::string m_clipboard;
};

} // namespace

std::unique_ptr<IWindow> CreateDefaultWindow() { return std::make_unique<WebWindow>(); }

} // namespace macro

// ---- DOM -> engine entry points (called by apps/web/macro_web.js) ----------------------------------
using macro::g_web;
using macro::WebEvent;
// Frames stop while the tab is hidden but DOM events keep arriving: never let the queue grow without bound.
static constexpr std::size_t kMaxQueuedEvents = 4096;
static bool QueueFull() { return g_web.queue.size() >= kMaxQueuedEvents; }

MACRO_WASM_EXPORT(macro_web_key) void macro_web_key(int key, int down, int repeat) {
    if (QueueFull()) { return; }
    g_web.queue.push_back({WebEvent::Type::Key, key, down, repeat});
}
/// Paste from JS: -1 starts, code points follow, -2 ends (then it is queued as one PasteEvent).
MACRO_WASM_EXPORT(macro_web_paste) void macro_web_paste(int codepoint) {
    if (codepoint == -1) { g_web.pasting.clear(); return; }
    if (codepoint == -2) {
        if (QueueFull()) { return; }
        g_web.pastes.push_back(std::move(g_web.pasting));
        g_web.pasting.clear();
        g_web.queue.push_back({WebEvent::Type::Paste, int(g_web.pastes.size() - 1)});
        return;
    }
    if (g_web.pasting.size() < (1u << 20)) { macro::AppendUtf8(g_web.pasting, char32_t(codepoint)); }
}
MACRO_WASM_EXPORT(macro_web_text) void macro_web_text(int codepoint) { if (QueueFull()) { return; } g_web.queue.push_back({WebEvent::Type::Text, codepoint}); }
MACRO_WASM_EXPORT(macro_web_mouse_move) void macro_web_mouse_move(float x, float y) { if (QueueFull()) { return; }
    WebEvent e{WebEvent::Type::MouseMove};
    e.x = x; e.y = y;
    g_web.queue.push_back(e);
}
/// phase: 0 began, 1 moved, 2 ended, 3 cancelled; window units, origin bottom-left (like the mouse).
MACRO_WASM_EXPORT(macro_web_touch) void macro_web_touch(int id, int phase, float x, float y) { if (QueueFull()) { return; }
    WebEvent e{WebEvent::Type::Touch, id, phase};
    e.x = x; e.y = y;
    g_web.queue.push_back(e);
}
/// accelerationIncludingGravity, already turned into the screen's frame (x right, y up, z out of the screen).
/// Rotation rate (rad/s, the same frame) when `hasGyro`.
MACRO_WASM_EXPORT(macro_web_motion) void macro_web_motion(float ax, float ay, float az, float gx, float gy, float gz, int hasGyro) {
    for (WebEvent& q : g_web.queue) { // keep only the newest reading per frame
        if (q.type == WebEvent::Type::Motion) { q.x = ax, q.y = ay, q.z = az, q.gx = gx, q.gy = gy, q.gz = gz, q.c = hasGyro; return; }
    }
    if (QueueFull()) { return; }
    WebEvent e{WebEvent::Type::Motion};
    e.x = ax; e.y = ay; e.z = az; e.gx = gx; e.gy = gy; e.gz = gz; e.c = hasGyro;
    g_web.queue.push_back(e);
}
MACRO_WASM_EXPORT(macro_web_mouse_button) void macro_web_mouse_button(int button, int down) { if (QueueFull()) { return; }
    g_web.queue.push_back({WebEvent::Type::MouseButton, button, down});
}
MACRO_WASM_EXPORT(macro_web_wheel) void macro_web_wheel(float dx, float dy) { if (QueueFull()) { return; }
    WebEvent e{WebEvent::Type::Wheel};
    e.x = dx; e.y = dy;
    g_web.queue.push_back(e);
}
MACRO_WASM_EXPORT(macro_web_resize) void macro_web_resize(float cssW, float cssH, float pixelW, float pixelH) {
    g_web.size = {cssW, cssH};
    g_web.framebuffer = {pixelW, pixelH};
    g_web.queue.push_back({WebEvent::Type::Resize});
}
MACRO_WASM_EXPORT(macro_web_focus) void macro_web_focus(int focused) { g_web.queue.push_back({WebEvent::Type::Focus, focused}); }
