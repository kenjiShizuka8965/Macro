// A "window" that is the terminal the game was started from. The gfx software renderer draws frames on the CPU and
// hands them to NativeWindow::blitRgba8; this file shows them in one of three ways:
//   kitty  - the kitty graphics protocol (kitty, Ghostty, WezTerm, Konsole...): real pixels, scaled by the terminal
//            to cover the whole grid. Sent through shared memory when the terminal can read it, else base64 inline.
//   text   - one character cell = two pixels: the upper-half block U+2580 with 24-bit foreground (top pixel) and
//            background (bottom pixel) colours. Works in any truecolour terminal. Only changed cells are redrawn.
//   ascii  - one cell = one brightness character from a ramp, coloured. For fun / for terminals without truecolour
//            block glyphs.
// Input: the kitty keyboard protocol (press, repeat AND release events - needed for driving). Terminals without it
// only send presses; those keys are released after a short time.
// POSIX only (Linux, macOS, BSD). Elsewhere CreateTerminalWindow returns null.
#include "macro/core/Log.hpp"
#include "macro/platform/IWindow.hpp"

#if defined(__unix__) || defined(__APPLE__)
#if !defined(__wasm__) && !defined(__EMSCRIPTEN__)
#define MACRO_TERMINAL 1
#endif
#endif

#if MACRO_TERMINAL
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <unistd.h>

namespace macro {
namespace {

std::atomic<bool> g_resized{false};
void OnResize(int) { g_resized = true; }

// Restores the terminal however the program ends (normal exit, exit(), a crash signal), so the shell is usable again.
int g_restoreFd = -1;
termios g_saved{};
constexpr char kRestore[] = "\x1b[?2004l\x1b[?1003l\x1b[?1006l\x1b[?1000l\x1b[<u\x1b_Ga=d,d=A,q=2\x1b\\\x1b[0m\x1b[?25h\x1b[?1049l";
void RestoreTerminal() {
    if (g_restoreFd < 0) { return; }
    [[maybe_unused]] auto n = ::write(g_restoreFd, kRestore, sizeof(kRestore) - 1);
    tcsetattr(g_restoreFd, TCSAFLUSH, &g_saved);
    g_restoreFd = -1;
}
void OnFatal(int sig) {
    RestoreTerminal();
    signal(sig, SIG_DFL);
    raise(sig);
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
void AppendBase64(std::string& out, const std::uint8_t* data, std::size_t size) {
    std::size_t i = 0;
    for (; i + 2 < size; i += 3) {
        const std::uint32_t v = (std::uint32_t(data[i]) << 16) | (std::uint32_t(data[i + 1]) << 8) | data[i + 2];
        out += kBase64[v >> 18], out += kBase64[(v >> 12) & 63], out += kBase64[(v >> 6) & 63], out += kBase64[v & 63];
    }
    if (i < size) {
        const std::uint32_t v = (std::uint32_t(data[i]) << 16) | (i + 1 < size ? std::uint32_t(data[i + 1]) << 8 : 0);
        out += kBase64[v >> 18], out += kBase64[(v >> 12) & 63];
        out += i + 1 < size ? kBase64[(v >> 6) & 63] : '=';
        out += '=';
    }
}

void AppendNumber(std::string& out, unsigned v) {
    char buf[12];
    const int n = std::snprintf(buf, sizeof(buf), "%u", v);
    out.append(buf, std::size_t(n));
}

enum class Mode { Kitty, Text, Ascii };

class TerminalWindow;

/// The renderer side: no GPU API, frames arrive through NativeWindow::blitRgba8.
class TerminalContext final : public IGraphicsContext {
public:
    explicit TerminalContext(TerminalWindow& window) : m_window(window) {}
    GraphicsApi Api() const override { return GraphicsApi::Software; }
    void MakeCurrent() override {}
    void Present() override {}
    void SetVSync(bool enabled) override { m_vsync = enabled; }
    bool VSync() const override { return m_vsync; }
    Vec2 FramebufferSize() const override;
    ProcAddress GetProcAddress(const char*) const override { return nullptr; }
    void* NativeSurface() const override;

private:
    TerminalWindow& m_window;
    mutable NativeWindow m_native;
    bool m_vsync = true;
};

class TerminalWindow final : public IWindow, public IClipboard {
public:
    explicit TerminalWindow(std::string mode) : m_requested(std::move(mode)) {}
    ~TerminalWindow() override { Destroy(); }

    bool Create(const WindowDesc& desc) override {
        m_fd = ::open("/dev/tty", O_RDWR | O_NOCTTY);
        if (m_fd < 0) { return false; }
        if (tcgetattr(m_fd, &g_saved) != 0) { ::close(m_fd); m_fd = -1; return false; }
        termios raw = g_saved;
        raw.c_iflag &= ~tcflag_t(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
        raw.c_oflag &= ~tcflag_t(OPOST);
        raw.c_lflag &= ~tcflag_t(ECHO | ICANON | ISIG | IEXTEN);
        raw.c_cc[VMIN] = 0, raw.c_cc[VTIME] = 0; // reads return at once
        tcsetattr(m_fd, TCSAFLUSH, &raw);
        g_restoreFd = m_fd;
        std::atexit(RestoreTerminal);
        for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGTERM, SIGHUP}) { signal(sig, OnFatal); }
        signal(SIGWINCH, OnResize);

        // Alternate screen, hidden cursor, kitty keyboard flags 1|2|8 (unambiguous codes, press/repeat/release, every
        // key as an escape code). Then ask what the terminal supports; the primary device attributes request (CSI c)
        // comes last because every terminal answers it, so its reply marks the end of the answers.
        Send("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[>11u");
        Send("\x1b[?1000h\x1b[?1003h\x1b[?1006h\x1b[?2004h"); // + bracketed paste (pasted text arrives as one block) // mouse: buttons, motion, SGR coordinates (CSI < b ; x ; y M/m)
        const bool askGraphics = m_requested != "text" && m_requested != "ascii";
        std::string query = "\x1b[?u";
        if (askGraphics) {
            m_shmName = "/macro-tty-" + std::to_string(::getpid());
            if (WriteShm(m_shmName + "-q", reinterpret_cast<const std::uint8_t*>("\0\0\0\0"), 4)) {
                query += "\x1b_Gi=31,s=1,v=1,a=q,t=s,f=32;";
                AppendBase64(query, reinterpret_cast<const std::uint8_t*>((m_shmName + "-q").data()), m_shmName.size() + 2);
                query += "\x1b\\";
            }
            query += "\x1b_Gi=32,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\";
        }
        query += "\x1b[c";
        Send(query);
        const std::string reply = ReadUntil("c", 500);
        m_keyboardProtocol = HasKeyboardReply(reply);
        const bool shm = reply.find("i=31;OK") != std::string::npos;
        const bool direct = reply.find("i=32;OK") != std::string::npos;
        if (askGraphics) { ::shm_unlink((m_shmName + "-q").c_str()); }
        if (m_requested == "ascii") {
            m_mode = Mode::Ascii;
        } else if (m_requested == "text" || (!shm && !direct)) {
            m_mode = Mode::Text;
        } else {
            m_mode = Mode::Kitty;
            m_kittyShm = shm;
        }
        m_maxKittyWidth = desc.width > 0 ? std::uint32_t(desc.width) : 1280u;
        QuerySize();
        m_context = std::make_unique<TerminalContext>(*this);
        m_context->SetVSync(desc.vsync);
        SetTitle(desc.title);
        return true;
    }

    void Destroy() override {
        if (m_fd < 0) { return; }
        m_context.reset();
        RestoreTerminal();
        ::close(m_fd);
        m_fd = -1;
        LogPrintf(LogLevel::Info, "[Platform] Terminal output: %s%s, keyboard %s\n", ModeName(),
                     m_mode == Mode::Kitty ? (m_kittyShm ? " (shared memory)" : " (inline)") : "",
                     m_keyboardProtocol ? "kitty protocol (key releases)" : "legacy (presses only)");
    }

    void PollEvents(EventBus& events) override {
        if (m_fd < 0) { return; }
        if (g_resized.exchange(false)) { QuerySize(); }
        char buf[512];
        for (;;) {
            const ssize_t n = ::read(m_fd, buf, sizeof(buf));
            if (n <= 0) { break; }
            m_input.append(buf, std::size_t(n));
        }
        Parse(events);
        // Legacy terminals send no releases: let go of keys that have not been repeated lately. Auto-repeat starts
        // after ~0.5 s, so a key that never repeated is held that long; once repeating, a short gap means released.
        const auto now = Clock::now();
        for (Held& h : m_held) {
            if (h.key == Key::Unknown) { continue; }
            const double since = std::chrono::duration<double>(now - h.lastSeen).count();
            if (since > (h.repeating ? 0.12 : 0.55)) {
                events.Publish(KeyEvent{h.key, false, false});
                h.key = Key::Unknown;
            }
        }
    }

    bool ShouldClose() const override { return m_close; }
    Vec2 Size() const override {
        std::lock_guard lock(m_mutex);
        return {float(m_width), float(m_height)};
    }
    void SetTitle(const std::string& title) override { // control bytes would end the OSC and start new sequences
        std::string safe;
        for (char c : title) { safe += (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) ? ' ' : c; }
        Send("\x1b]2;" + safe + "\x07");
    }
    void SetFullscreen(bool) override {}
    bool IsFullscreen() const override { return true; }
    void SetCursorVisible(bool) override {}
    IGraphicsContext* GraphicsContext() override { return m_context.get(); }
    // Clipboard: copy goes to the terminal's (OSC 52, supported by kitty, WezTerm, iTerm2, foot, Windows Terminal);
    // reading it is not possible, so pastes arrive as bracketed-paste PasteEvents.
    IClipboard* Clipboard() override { return this; }
    std::string GetText() override { return m_clipboard; }
    void SetText(std::string_view text) override {
        m_clipboard = std::string(text);
        static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string b64;
        for (std::size_t i = 0; i < text.size(); i += 3) {
            std::uint32_t v = std::uint32_t(static_cast<unsigned char>(text[i])) << 16;
            if (i + 1 < text.size()) { v |= std::uint32_t(static_cast<unsigned char>(text[i + 1])) << 8; }
            if (i + 2 < text.size()) { v |= std::uint32_t(static_cast<unsigned char>(text[i + 2])); }
            b64 += kB64[(v >> 18) & 63], b64 += kB64[(v >> 12) & 63];
            b64 += i + 1 < text.size() ? kB64[(v >> 6) & 63] : '=';
            b64 += i + 2 < text.size() ? kB64[v & 63] : '=';
        }
        Send("\x1b]52;c;" + b64 + "\x07");
    }
    bool CanRead() const override { return false; }

    NativeWindow Native() const override {
        NativeWindow n;
        n.system = NativeWindow::System::Terminal;
        std::lock_guard lock(m_mutex);
        n.width = m_width, n.height = m_height;
        n.blitRgba8 = &TerminalWindow::Blit;
        n.blitUser = const_cast<TerminalWindow*>(this);
        return n;
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Held {
        Key key = Key::Unknown;
        Clock::time_point lastSeen{};
        bool repeating = false;
    };

    const char* ModeName() const { return m_mode == Mode::Kitty ? "kitty graphics" : m_mode == Mode::Text ? "text (half blocks)" : "ascii"; }

    void Send(const std::string& s) {
        std::lock_guard lock(m_writeMutex);
        std::size_t done = 0;
        while (done < s.size()) {
            const ssize_t n = ::write(m_fd, s.data() + done, s.size() - done);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) { continue; }
                return;
            }
            done += std::size_t(n);
        }
    }

    std::string ReadUntil(const char* last, int timeoutMs) {
        std::string reply;
        const auto end = Clock::now() + std::chrono::milliseconds(timeoutMs);
        while (Clock::now() < end) {
            pollfd p{m_fd, POLLIN, 0};
            if (::poll(&p, 1, 20) <= 0) { continue; }
            char buf[256];
            const ssize_t n = ::read(m_fd, buf, sizeof(buf));
            if (n > 0) { reply.append(buf, std::size_t(n)); }
            // The device-attributes reply is ESC [ ? ... c
            const auto da = reply.rfind("\x1b[?");
            if (da != std::string::npos && reply.find(last, da) != std::string::npos && reply.back() == last[0]) { break; }
        }
        return reply;
    }

    /// The kitty keyboard protocol answers CSI ? u with ESC [ ? <flags> u.
    static bool HasKeyboardReply(const std::string& reply) {
        for (std::size_t at = reply.find("\x1b[?"); at != std::string::npos; at = reply.find("\x1b[?", at + 1)) {
            std::size_t j = at + 3;
            while (j < reply.size() && reply[j] >= '0' && reply[j] <= '9') { ++j; }
            if (j > at + 3 && j < reply.size() && reply[j] == 'u') { return true; }
        }
        return false;
    }

    static bool WriteShm(const std::string& name, const std::uint8_t* data, std::size_t size) {
        const int fd = ::shm_open(name.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
        if (fd < 0) { return false; }
        bool ok = ::ftruncate(fd, off_t(size)) == 0;
        if (ok) {
            void* map = ::mmap(nullptr, size, PROT_WRITE, MAP_SHARED, fd, 0);
            ok = map != MAP_FAILED;
            if (ok) {
                std::memcpy(map, data, size);
                ::munmap(map, size);
            }
        }
        ::close(fd);
        return ok;
    }

    void QuerySize() {
        winsize ws{};
        if (::ioctl(m_fd, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0) { ws.ws_col = 80, ws.ws_row = 24; }
        std::lock_guard lock(m_mutex);
        m_cols = ws.ws_col, m_rows = ws.ws_row;
        if (m_mode == Mode::Kitty) {
            // Real pixels when the terminal reports them (else assume 8x16 cells), capped to keep the bandwidth sane;
            // the terminal scales the image up to the grid.
            std::uint32_t w = ws.ws_xpixel ? ws.ws_xpixel : m_cols * 8u, h = ws.ws_ypixel ? ws.ws_ypixel : m_rows * 16u;
            if (w > m_maxKittyWidth) { h = h * m_maxKittyWidth / w, w = m_maxKittyWidth; }
            m_width = w, m_height = h;
        } else {
            m_width = m_cols, m_height = m_rows * 2u; // two pixels per cell, stacked
        }
        m_clear = true; // the next frame clears the screen and redraws every cell
    }

    // ---- output ----------------------------------------------------------------------------------------------

    static void Blit(void* user, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height) {
        static_cast<TerminalWindow*>(user)->Show(rgba, width, height);
    }

    void Show(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height) {
        unsigned cols = 0, rows = 0;
        bool clear = false;
        {
            std::lock_guard lock(m_mutex);
            cols = m_cols, rows = m_rows;
            clear = m_clear;
            m_clear = false;
        }
        m_out.clear();
        m_out += "\x1b[?2026h"; // synchronised update: the terminal shows the frame all at once (ignored if unknown)
        if (clear) { m_out += "\x1b[0m\x1b[2J"; }
        if (m_mode == Mode::Kitty) {
            ShowKitty(rgba, width, height, cols, rows);
        } else {
            ShowCells(rgba, width, height, cols, rows, clear);
        }
        m_out += "\x1b[?2026l";
        Send(m_out);
    }

    void ShowKitty(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, unsigned cols, unsigned rows) {
        // a=T transmit + display, i/p fixed ids so each frame replaces the last, c/r cover the whole grid, C=1 keeps
        // the cursor where it is, q=2 no replies.
        m_out += "\x1b[H\x1b_Ga=T,i=1,p=1,q=2,C=1,c=";
        AppendNumber(m_out, cols);
        m_out += ",r=";
        AppendNumber(m_out, rows);
        m_out += ",s=";
        AppendNumber(m_out, width);
        m_out += ",v=";
        AppendNumber(m_out, height);
        if (m_kittyShm) {
            const std::string name = m_shmName + "-" + std::to_string(m_frame++ & 7); // the terminal unlinks it after reading
            if (WriteShm(name, rgba, std::size_t(width) * height * 4)) {
                m_out += ",f=32,t=s;";
                AppendBase64(m_out, reinterpret_cast<const std::uint8_t*>(name.data()), name.size());
                m_out += "\x1b\\";
                return;
            }
            m_kittyShm = false; // fall through to inline from now on
        }
        // Inline: RGB (a quarter less than RGBA), base64 in chunks of at most 4096 bytes (the protocol's limit).
        m_rgb.resize(std::size_t(width) * height * 3);
        for (std::size_t i = 0, n = std::size_t(width) * height; i < n; ++i) {
            m_rgb[i * 3] = rgba[i * 4], m_rgb[i * 3 + 1] = rgba[i * 4 + 1], m_rgb[i * 3 + 2] = rgba[i * 4 + 2];
        }
        m_out += ",f=24,t=d";
        constexpr std::size_t kChunk = 3072; // raw bytes -> 4096 base64 characters
        for (std::size_t at = 0; at < m_rgb.size(); at += kChunk) {
            const std::size_t n = std::min(kChunk, m_rgb.size() - at);
            if (at > 0) { m_out += "\x1b_G"; }
            m_out += at + n < m_rgb.size() ? (at > 0 ? "m=1;" : ",m=1;") : (at > 0 ? "m=0;" : ";");
            AppendBase64(m_out, m_rgb.data() + at, n);
            m_out += "\x1b\\";
        }
    }

    void ShowCells(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height, unsigned cols, unsigned rows, bool clear) {
        // Each cell: 6 bytes of colour (top RGB, bottom RGB). Cells equal to the last frame are skipped, and colours are
        // only re-sent when they change, which keeps a mostly static racing scene to a few KB per frame.
        const std::size_t cells = std::size_t(cols) * rows;
        if (m_previous.size() != cells * 6 || clear) { m_previous.assign(cells * 6, 0); m_previousValid = false; }
        static constexpr char kRamp[] = " .:-=+*#%@";
        int fg[3] = {-1, -1, -1}, bg[3] = {-1, -1, -1};
        auto setColour = [&](int* current, bool foreground, const std::uint8_t* c) {
            if (current[0] == c[0] && current[1] == c[1] && current[2] == c[2]) { return; }
            m_out += foreground ? "\x1b[38;2;" : "\x1b[48;2;";
            AppendNumber(m_out, c[0]), m_out += ';', AppendNumber(m_out, c[1]), m_out += ';', AppendNumber(m_out, c[2]), m_out += 'm';
            current[0] = c[0], current[1] = c[1], current[2] = c[2];
        };
        for (unsigned r = 0; r < rows; ++r) {
            bool cursorHere = false;
            for (unsigned c = 0; c < cols; ++c) {
                std::uint8_t px[6] = {};
                for (unsigned k = 0; k < 2; ++k) {
                    const std::uint32_t x = std::min<std::uint32_t>(c, width - 1), y = std::min<std::uint32_t>(r * 2 + k, height - 1);
                    const std::uint8_t* p = rgba + (std::size_t(y) * width + x) * 4;
                    px[k * 3] = p[0], px[k * 3 + 1] = p[1], px[k * 3 + 2] = p[2];
                }
                std::uint8_t* prev = m_previous.data() + (std::size_t(r) * cols + c) * 6;
                if (m_previousValid && std::memcmp(prev, px, 6) == 0) {
                    cursorHere = false;
                    continue;
                }
                std::memcpy(prev, px, 6);
                if (!cursorHere) {
                    m_out += "\x1b[";
                    AppendNumber(m_out, r + 1), m_out += ';', AppendNumber(m_out, c + 1), m_out += 'H';
                    cursorHere = true;
                }
                if (m_mode == Mode::Text) {
                    setColour(fg, true, px);
                    setColour(bg, false, px + 3);
                    m_out += "\xe2\x96\x80"; // U+2580 upper half block
                } else {
                    const std::uint8_t avg[3] = {std::uint8_t((px[0] + px[3]) / 2), std::uint8_t((px[1] + px[4]) / 2), std::uint8_t((px[2] + px[5]) / 2)};
                    const int luma = (avg[0] * 54 + avg[1] * 183 + avg[2] * 19) >> 8;
                    static const std::uint8_t black[3] = {0, 0, 0};
                    setColour(fg, true, avg);
                    setColour(bg, false, black);
                    m_out += kRamp[std::min(9, luma * 10 / 256)];
                }
            }
        }
        m_previousValid = true;
    }

    // ---- input -----------------------------------------------------------------------------------------------

    static Key FromCodepoint(std::uint32_t c) {
        if (c >= 'a' && c <= 'z') { return Key(int(Key::A) + int(c - 'a')); }
        if (c >= 'A' && c <= 'Z') { return Key(int(Key::A) + int(c - 'A')); }
        if (c >= '0' && c <= '9') { return Key(int(Key::Num0) + int(c - '0')); }
        switch (c) {
            case ' ': return Key::Space;
            case 13: case 10: return Key::Enter;
            case 27: return Key::Escape;
            case 9: return Key::Tab;
            case 127: case 8: return Key::Backspace;
            case '-': return Key::Minus;
            case '=': return Key::Equals;
            case '[': return Key::LeftBracket;
            case ']': return Key::RightBracket;
            case '\\': return Key::Backslash;
            case ';': return Key::Semicolon;
            case '\'': return Key::Apostrophe;
            case ',': return Key::Comma;
            case '.': return Key::Period;
            case '/': return Key::Slash;
            case '`': return Key::Grave;
            // kitty keyboard protocol functional keys (Private Use Area codes)
            case 57358: return Key::CapsLock;
            case 57441: return Key::LeftShift;
            case 57442: return Key::LeftControl;
            case 57443: return Key::LeftAlt;
            case 57444: return Key::LeftSuper;
            case 57447: return Key::RightShift;
            case 57448: return Key::RightControl;
            case 57449: return Key::RightAlt;
            case 57450: return Key::RightSuper;
            default: return Key::Unknown;
        }
    }

    /// CSI sequences that end in a letter or '~' (arrows, Home/End, F-keys, Insert/Delete/PageUp/PageDown).
    static Key FromCsi(char final, unsigned number) {
        switch (final) {
            case 'A': return Key::Up;
            case 'B': return Key::Down;
            case 'C': return Key::Right;
            case 'D': return Key::Left;
            case 'H': return Key::Home;
            case 'F': return Key::End;
            case 'P': return Key::F1;
            case 'Q': return Key::F2;
            case 'R': return Key::F3;
            case 'S': return Key::F4;
            case '~':
                switch (number) {
                    case 2: return Key::Insert;
                    case 3: return Key::Delete;
                    case 5: return Key::PageUp;
                    case 6: return Key::PageDown;
                    case 7: case 1: return Key::Home;
                    case 8: case 4: return Key::End;
                    case 11: return Key::F1;
                    case 12: return Key::F2;
                    case 13: return Key::F3;
                    case 14: return Key::F4;
                    case 15: return Key::F5;
                    case 17: return Key::F6;
                    case 18: return Key::F7;
                    case 19: return Key::F8;
                    case 20: return Key::F9;
                    case 21: return Key::F10;
                    case 23: return Key::F11;
                    case 24: return Key::F12;
                    default: return Key::Unknown;
                }
            default: return Key::Unknown;
        }
    }

    /// event: 1 press, 2 repeat, 3 release (kitty protocol); legacy presses come as 1 with legacy = true.
    void Emit(EventBus& events, Key key, int event, std::uint32_t text, bool ctrl, bool legacy) {
        if (key == Key::C && ctrl && event != 3) { m_close = true; return; } // raw mode: Ctrl+C is ours to handle
        if (key == Key::Unknown) { return; }
        if (legacy) {
            for (Held& h : m_held) {
                if (h.key == key) { // a repeat of a held key
                    h.lastSeen = Clock::now(), h.repeating = true;
                    events.Publish(KeyEvent{key, true, true});
                    return;
                }
            }
            Held* slot = nullptr;
            for (Held& h : m_held) {
                if (h.key == Key::Unknown) { slot = &h; break; }
                if (!slot || h.lastSeen < slot->lastSeen) { slot = &h; } // (all taken: reuse the oldest, releasing it)
            }
            if (slot->key != Key::Unknown) { events.Publish(KeyEvent{slot->key, false, false}); }
            *slot = {key, Clock::now(), false};
            events.Publish(KeyEvent{key, true, false});
        } else {
            events.Publish(KeyEvent{key, event != 3, event == 2});
        }
        if (event != 3 && text >= 32 && text != 127 && !ctrl) { events.Publish(TextInputEvent{char32_t(text)}); }
    }

    void Parse(EventBus& events) {
        std::size_t i = 0;
        const std::string& s = m_input;
        while (i < s.size()) {
            const unsigned char ch = static_cast<unsigned char>(s[i]);
            if (ch != 0x1b) {
                // Legacy byte: Ctrl+letter arrives as 1..26.
                if (ch >= 1 && ch <= 26 && ch != 9 && ch != 13 && ch != 10 && ch != 8) {
                    Emit(events, Key(int(Key::A) + ch - 1), 1, 0, true, true);
                } else {
                    Emit(events, FromCodepoint(ch), 1, ch, false, true);
                }
                ++i;
                continue;
            }
            if (i + 1 >= s.size()) { // a lone ESC: the Escape key (an incomplete sequence would have more bytes queued)
                Emit(events, Key::Escape, 1, 0, false, true);
                ++i;
                continue;
            }
            const char next = s[i + 1];
            if (next == '_' || next == ']' || next == 'P') { // APC / OSC / DCS reply (e.g. graphics OK): skip to ST
                const auto st = s.find("\x1b\\", i + 2), bel = s.find('\x07', i + 2);
                const auto end = std::min(st == std::string::npos ? s.size() : st + 2, bel == std::string::npos ? s.size() : bel + 1);
                if (end >= s.size() && st == std::string::npos && bel == std::string::npos) { break; } // incomplete: wait
                i = end;
                continue;
            }
            if (next != '[' && next != 'O') { // Alt+key in legacy mode: treat as the key
                Emit(events, FromCodepoint(static_cast<unsigned char>(next)), 1, 0, false, true);
                i += 2;
                continue;
            }
            // CSI / SS3: ESC [ params final   (params: digits ; : and ?<>=)
            std::size_t j = i + 2;
            while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ';' || s[j] == ':' || s[j] == '?' || s[j] == '<' ||
                                    s[j] == '>' || s[j] == '=')) {
                ++j;
            }
            if (j >= s.size()) { break; } // incomplete: keep for the next poll
            const char final = s[j];
            const std::string params = s.substr(i + 2, j - i - 2);
            if (final == '~' && params == "200") { // bracketed paste: everything up to ESC [ 2 0 1 ~
                const auto end = s.find("\x1b[201~", j + 1);
                if (end == std::string::npos) { break; } // still arriving
                events.Publish(PasteEvent{s.substr(j + 1, end - j - 1)});
                i = end + 6;
                continue;
            }
            i = j + 1;
            if (!params.empty() && params[0] == '<' && (final == 'M' || final == 'm')) { // SGR mouse report
                Mouse(events, params, final == 'M');
                continue;
            }
            if (!params.empty() && (params[0] == '?' || params[0] == '>' || params[0] == '<')) { continue; } // replies
            // params: key[:alternates] ; modifiers[:event] ; text
            unsigned fields[3][3] = {};
            int field = 0, sub = 0;
            for (char c : params) {
                if (c == ';') { if (++field > 2) { break; } sub = 0; }
                else if (c == ':') { if (sub < 2) { ++sub; } }
                else { fields[field][sub] = fields[field][sub] * 10 + unsigned(c - '0'); }
            }
            const unsigned mods = fields[1][0] ? fields[1][0] - 1 : 0;
            const int event = fields[1][1] ? int(fields[1][1]) : 1;
            const bool ctrl = (mods & 4) != 0;
            const bool legacy = !m_keyboardProtocol;
            if (final == 'u') {
                const std::uint32_t code = fields[0][0];
                const std::uint32_t text = fields[2][0] ? fields[2][0] : (code < 57344 && !(mods & ~1u) ? (mods & 1 && fields[0][1] ? fields[0][1] : code) : 0);
                Emit(events, FromCodepoint(code), event, text, ctrl, legacy);
            } else {
                Emit(events, FromCsi(final, fields[0][0]), event, 0, ctrl, legacy);
            }
        }
        m_input.erase(0, i);
    }

    /// CSI < button ; column ; row M (press / motion) or m (release): cells -> window units (origin bottom-left).
    void Mouse(EventBus& events, const std::string& params, bool press) {
        unsigned v[3] = {};
        int f = 0;
        for (char c : std::string_view(params).substr(1)) {
            if (c == ';') { if (++f > 2) { return; } }
            else if (c >= '0' && c <= '9') { v[f] = v[f] * 10 + unsigned(c - '0'); }
        }
        unsigned cols, rows;
        std::uint32_t w, h;
        {
            std::lock_guard lock(m_mutex);
            cols = std::max(m_cols, 1u), rows = std::max(m_rows, 1u), w = m_width, h = m_height;
        }
        const Vec2 p{(float(v[1]) - 0.5f) / float(cols) * float(w), float(h) - (float(v[2]) - 0.5f) / float(rows) * float(h)};
        if (p.x != m_mouse.x || p.y != m_mouse.y) {
            events.Publish(MouseMoveEvent{p, m_mouseSeen ? p - m_mouse : Vec2{}});
            m_mouseSeen = true;
            m_mouse = p;
        }
        const unsigned b = v[0];
        if (b & 64) { // wheel: 64 up, 65 down
            if (press) { events.Publish(MouseWheelEvent{{0.0f, (b & 1) ? -1.0f : 1.0f}}); }
            return;
        }
        if (b & 32) { return; } // motion only
        static constexpr MouseButton kButtons[] = {MouseButton::Left, MouseButton::Middle, MouseButton::Right};
        if ((b & 3) < 3) { events.Publish(MouseButtonEvent{kButtons[b & 3], press, p}); }
    }
    Vec2 m_mouse{};
    bool m_mouseSeen = false;

    std::string m_requested;
    Mode m_mode = Mode::Text;
    bool m_kittyShm = false;
    bool m_keyboardProtocol = false;
    std::string m_shmName;
    std::uint32_t m_maxKittyWidth = 1280;
    int m_fd = -1;
    bool m_close = false;
    mutable std::mutex m_mutex; ///< size fields (the renderer thread reads them)
    unsigned m_cols = 80, m_rows = 24;
    std::uint32_t m_width = 80, m_height = 48;
    bool m_clear = true;
    std::mutex m_writeMutex;
    std::string m_out, m_input, m_clipboard;
    std::vector<std::uint8_t> m_rgb, m_previous;
    bool m_previousValid = false;
    unsigned m_frame = 0;
    Held m_held[8];
    std::unique_ptr<TerminalContext> m_context;
};

Vec2 TerminalContext::FramebufferSize() const { return m_window.Size(); }
void* TerminalContext::NativeSurface() const {
    m_native = m_window.Native();
    return &m_native;
}

} // namespace

std::unique_ptr<IWindow> CreateTerminalWindow(const std::string& mode) {
    if (!::isatty(STDIN_FILENO) && ::access("/dev/tty", R_OK | W_OK) != 0) { return nullptr; }
    return std::make_unique<TerminalWindow>(mode);
}

} // namespace macro

#else

namespace macro {
std::unique_ptr<IWindow> CreateTerminalWindow(const std::string&) { return nullptr; }
} // namespace macro

#endif
