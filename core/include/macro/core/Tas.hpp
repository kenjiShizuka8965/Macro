#pragma once
// TAS scripts: repeatable input for tests, written by hand (or later recorded), played on the real game.
//
//   game --tas tests/tas/menu.tas
//
// Time is the engine frame (tick), and during a script every frame lasts exactly one fixed step, so a script does the
// same thing at any frame rate. Lines (`#` starts a comment):
//
//   seed 42                     the random seed (header)
//   @120 hold jump              at tick 120: the action "jump" held (value 1, or `hold move.x -0.5`) until released
//   +30 release jump            30 ticks after the previous line
//   +1 tap ui.confirm           pressed for one tick
//   +0 key Space tap            raw keys: down / up / tap (Key names as in InputTypes: A..Z, Space, Enter, Up, F12 ...;
//                               Command = Cmd on macOS, Ctrl elsewhere)
//   +60 expect log "Lap 1"      a log line containing the text ("[Category] message") was written since the script
//                               began, else a failure
//   +0 wait log "Race over" 600 script time stops until such a line appears; a failure after 600 ticks
//   +0 wait log "loaded" 20s    ... or after 20 s of real time (loading: frames can be very short with no vsync)
//   +0 click 960 540            a left click at canvas/CSS pixels (the 1920x1080 reference, top-left origin)
//   +0 mouse 960 540 down       the left button pressed there (also `up`, or `move` alone: drags take several lines)
//   +0 scroll 0 -2              mouse wheel: dx, dy in notches (a scrollable UI list scrolls one notch = 60 px)
//   +0 text "abc" / text U+F703 characters as text input only (no key presses), as a platform delivers them
//   +0 focus off / focus on     the window loses / gains focus (alt-tab)
//   +5 expect nolog "action"    no log line containing the text since the script began, else a failure
//   +0 screenshot               as F12
//   +10 quit                    ends the run (also at the end of the script): exit code 0 when every check held
//
// The engine runs the script (EngineConfig::tasScript); failures are logged with their line and make the exit code 1.
#include <cstdint>
#include "macro/core/Math.hpp"
#include "macro/core/SpinLock.hpp"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Log.hpp"

namespace macro {

struct TasCommand {
    enum class Kind : std::uint8_t { Hold, Release, Tap, Key, Text, Focus, Click, Mouse, Scroll, ExpectLog, ExpectNoLog, WaitLog, Screenshot, Quit };
    Kind kind = Kind::Quit;
    std::uint64_t tick = 0;   ///< absolute (relative lines are resolved when parsed)
    std::string name;         ///< action, key name or log text
    float value = 1.0f;       ///< hold value
    int keyState = 0;         ///< key: 1 down, 0 up, 2 tap
    std::uint64_t timeout = 0; ///< wait: ticks
    double timeoutSeconds = -1.0; ///< wait: real seconds instead (a value with an "s" suffix)
    int line = 0;
    float x = 0.0f, y = 0.0f; ///< click: canvas/CSS pixels; scroll: the wheel delta x / y (notches)
};

struct TasScript {
    std::uint64_t seed = 0;
    bool hasSeed = false;
    std::vector<TasCommand> commands; ///< in tick order
};

/// Parses a script; nullopt and `error` ("line 3: ...") when it is malformed.
std::optional<TasScript> ParseTas(std::string_view text, std::string* error = nullptr);

/// What the engine does with a script, frame by frame (Tas.cpp has no engine dependencies: tests drive it directly).
class TasPlayer {
public:
    struct Frame {
        std::vector<std::pair<std::string, float>> actions; ///< override these actions this frame
        std::vector<std::pair<std::string, int>> keys;      ///< key name, 1 down / 0 up / 2 tap
        struct Pointer { Vec2 at; int state; };             ///< canvas/CSS pixels (top-left origin); 2 click, 1 down, 0 up, -1 move
        std::vector<Pointer> clicks;                        ///< left button / pointer events in script order
        std::vector<Vec2> scrolls;                          ///< mouse wheel deltas in notches (one notch = 60 px)
        std::vector<char32_t> text;                         ///< typed characters (text input events, no key presses)
        int focus = -1;                                     ///< 0 / 1: the window loses / gains focus this frame
        bool screenshot = false, quit = false;
    };
    explicit TasPlayer(TasScript script) : m_script(std::move(script)) {}
    /// The next frame's input. Advances script time unless a `wait` is still waiting.
    Frame Step(double nowSeconds = 0.0);
    /// Log lines (any thread): `expect log` / `wait log` look at them.
    void OnLog(std::string_view message);
    const std::vector<std::string>& Failures() const { return m_failures; }
    std::uint64_t Tick() const { return m_tick; }
    bool Finished() const { return m_finished; }

private:
    bool Seen(const std::string& text);
    TasScript m_script;
    std::size_t m_next = 0;
    std::uint64_t m_tick = 0;
    std::vector<std::pair<std::string, float>> m_held;
    std::vector<std::string> m_failures;
    SpinLock m_logMutex; // (std::mutex is missing on wasm)
    std::vector<std::string> m_log; ///< every line since the start (bounded)
    std::uint64_t m_waitStart = 0;
    double m_waitStartSeconds = 0.0;
    bool m_waiting = false, m_finished = false;
};

/// Feeds a logger's lines to a TasPlayer.
class TasLogSink final : public ILogSink {
public:
    explicit TasLogSink(TasPlayer& player) : m_player(player) {}
    void Write(LogLevel, std::string_view, std::string_view message) override { m_player.OnLog(message); }

private:
    TasPlayer& m_player;
};

} // namespace macro
