// TAS scripts (Tas.hpp): parsing and frame-by-frame playback.
#include "macro/core/Tas.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace macro {

namespace {
/// One code point from UTF-8 at s[i] (advancing i); malformed bytes come out as themselves.
char32_t DecodeUtf8(const std::string& s, std::size_t& i) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    const int n = b < 0x80 ? 0 : (b >> 5) == 6 ? 1 : (b >> 4) == 14 ? 2 : (b >> 3) == 30 ? 3 : -1;
    if (n <= 0 || i + std::size_t(n) >= s.size()) { ++i; return b; }
    char32_t c = b & (0x3F >> n);
    for (int k = 1; k <= n; ++k) { c = (c << 6) | (static_cast<unsigned char>(s[i + std::size_t(k)]) & 0x3F); }
    i += std::size_t(n) + 1;
    return c;
}
} // namespace


namespace {

/// Words of a line; a "quoted text" is one word (without its quotes).
std::vector<std::string> Words(std::string_view line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) { ++i; }
        if (i >= line.size()) { break; }
        if (line[i] == '"') {
            const std::size_t end = line.find('"', i + 1);
            out.emplace_back(line.substr(i + 1, (end == std::string_view::npos ? line.size() : end) - i - 1));
            i = end == std::string_view::npos ? line.size() : end + 1;
        } else {
            const std::size_t start = i;
            while (i < line.size() && line[i] != ' ' && line[i] != '\t') { ++i; }
            out.emplace_back(line.substr(start, i - start));
        }
    }
    return out;
}

bool Number(std::string_view s, std::uint64_t& out) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

} // namespace

std::optional<TasScript> ParseTas(std::string_view text, std::string* error) {
    TasScript script;
    std::uint64_t tick = 0;
    int lineNo = 0;
    auto fail = [&](const std::string& why) -> std::optional<TasScript> {
        if (error) { *error = "line " + std::to_string(lineNo) + ": " + why; }
        return std::nullopt;
    };
    while (!text.empty()) {
        const std::size_t nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view() : text.substr(nl + 1);
        ++lineNo;
        for (std::size_t i = 0, quotes = 0; i < line.size(); ++i) { // a comment: '#' outside "quoted text"
            if (line[i] == '"') { ++quotes; } else if (line[i] == '#' && quotes % 2 == 0) { line = line.substr(0, i); break; }
        }
        std::vector<std::string> w = Words(line);
        if (!w.empty() && w.back().ends_with('\r')) { w.back().pop_back(); }
        if (w.empty()) { continue; }
        if (w[0] == "seed") {
            if (w.size() != 2 || !Number(w[1], script.seed)) { return fail("seed needs a number"); }
            script.hasSeed = true;
            continue;
        }
        std::uint64_t t = 0;
        if (w[0].size() < 2 || (w[0][0] != '@' && w[0][0] != '+') || !Number(std::string_view(w[0]).substr(1), t)) {
            return fail("a command starts with @tick or +ticks");
        }
        tick = w[0][0] == '@' ? t : tick + t;
        if (w[0][0] == '@' && !script.commands.empty() && t < script.commands.back().tick) { return fail("ticks go backwards"); }
        if (w.size() < 2) { return fail("no command"); }
        TasCommand c;
        c.tick = tick, c.line = lineNo;
        const std::string& cmd = w[1];
        if (cmd == "hold" || cmd == "release" || cmd == "tap") {
            if (w.size() < 3) { return fail(cmd + " needs an action"); }
            c.kind = cmd == "hold" ? TasCommand::Kind::Hold : cmd == "release" ? TasCommand::Kind::Release : TasCommand::Kind::Tap;
            c.name = w[2];
            if (cmd == "hold" && w.size() >= 4) { c.value = std::strtof(w[3].c_str(), nullptr); }
        } else if (cmd == "key") {
            if (w.size() < 4 || (w[3] != "down" && w[3] != "up" && w[3] != "tap")) { return fail("key NAME down|up|tap"); }
            c.kind = TasCommand::Kind::Key, c.name = w[2], c.keyState = w[3] == "down" ? 1 : w[3] == "up" ? 0 : 2;
        } else if (cmd == "text") { // text "abc" or text U+F703: characters as a platform delivers them, no key presses
            if (w.size() != 3) { return fail("text \"chars\" | text U+XXXX"); }
            c.kind = TasCommand::Kind::Text, c.name = w[2];
        } else if (cmd == "click") {
            if (w.size() != 4) { return fail("click X Y (canvas/CSS pixels)"); }
            c.kind = TasCommand::Kind::Click;
            c.x = std::strtof(w[2].c_str(), nullptr), c.y = std::strtof(w[3].c_str(), nullptr);
            if (c.x < 0.0f || c.y < 0.0f) { return fail("click coordinates are canvas/CSS pixels (>= 0)"); }
        } else if (cmd == "mouse") {
            if (w.size() != 5 || (w[4] != "down" && w[4] != "up" && w[4] != "move")) { return fail("mouse X Y down|up|move (canvas/CSS pixels)"); }
            c.kind = TasCommand::Kind::Mouse;
            c.x = std::strtof(w[2].c_str(), nullptr), c.y = std::strtof(w[3].c_str(), nullptr);
            c.keyState = w[4] == "down" ? 1 : w[4] == "up" ? 0 : -1;
            if (c.x < 0.0f || c.y < 0.0f) { return fail("mouse coordinates are canvas/CSS pixels (>= 0)"); }
        } else if (cmd == "scroll") {
            if (w.size() != 4) { return fail("scroll DX DY (mouse wheel, notches; a scrollable UI list scrolls 60 px a notch)"); }
            c.kind = TasCommand::Kind::Scroll;
            c.x = std::strtof(w[2].c_str(), nullptr), c.y = std::strtof(w[3].c_str(), nullptr);
        } else if (cmd == "focus") {
            if (w.size() != 3 || (w[2] != "on" && w[2] != "off")) { return fail("focus on | focus off"); }
            c.kind = TasCommand::Kind::Focus, c.keyState = w[2] == "on" ? 1 : 0;
        } else if (cmd == "expect" && w.size() == 4 && w[2] == "nolog") {
            c.kind = TasCommand::Kind::ExpectNoLog, c.name = w[3];
        } else if (cmd == "expect" || cmd == "wait") {
            if (w.size() < 4 || w[2] != "log") { return fail(cmd + " log \"text\"" + (cmd == "wait" ? " TICKS" : "")); }
            c.kind = cmd == "expect" ? TasCommand::Kind::ExpectLog : TasCommand::Kind::WaitLog, c.name = w[3];
            if (cmd == "wait") {
                if (w.size() >= 5 && w[4].size() > 1 && w[4].back() == 's') { c.timeoutSeconds = std::strtod(w[4].c_str(), nullptr); }
                else if (w.size() < 5 || !Number(w[4], c.timeout)) { return fail("wait log \"text\" TICKS (or SECONDSs)"); }
            }
        } else if (cmd == "screenshot") {
            c.kind = TasCommand::Kind::Screenshot;
        } else if (cmd == "quit") {
            c.kind = TasCommand::Kind::Quit;
        } else {
            return fail("unknown command '" + cmd + "'");
        }
        script.commands.push_back(std::move(c));
    }
    return script;
}

void TasPlayer::OnLog(std::string_view message) {
    LockGuard lock(m_logMutex);
    if (m_log.size() < 100000) { m_log.emplace_back(message); }
}

bool TasPlayer::Seen(const std::string& text) {
    LockGuard lock(m_logMutex);
    return std::any_of(m_log.begin(), m_log.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
}

TasPlayer::Frame TasPlayer::Step(double nowSeconds) {
    Frame f;
    if (m_finished) { f.quit = true; return f; }
    // Commands due now (a wait holds the ones after it, and script time, until its line appears or it times out).
    while (m_next < m_script.commands.size() && m_script.commands[m_next].tick <= m_tick) {
        const TasCommand& c = m_script.commands[m_next];
        if (c.kind == TasCommand::Kind::WaitLog) {
            if (!m_waiting) { m_waiting = true, m_waitStart = m_tick, m_waitStartSeconds = nowSeconds; }
            if (!Seen(c.name)) {
                const bool waiting = c.timeoutSeconds >= 0.0 ? nowSeconds - m_waitStartSeconds < c.timeoutSeconds : m_tick - m_waitStart < c.timeout;
                if (waiting) { break; } // still waiting: time stands still for the script
                m_failures.push_back("line " + std::to_string(c.line) + ": waited " +
                                     (c.timeoutSeconds >= 0.0 ? std::to_string(int(c.timeoutSeconds)) + " s" : std::to_string(c.timeout) + " ticks") +
                                     " for a log line with \"" + c.name + "\"");
            }
            // The rest of the script moves by the time waited.
            const std::uint64_t waited = m_tick - m_waitStart;
            for (std::size_t i = m_next + 1; i < m_script.commands.size(); ++i) { m_script.commands[i].tick += waited; }
            m_waiting = false, ++m_next;
            continue;
        }
        switch (c.kind) {
            case TasCommand::Kind::Hold: {
                auto it = std::find_if(m_held.begin(), m_held.end(), [&](const auto& h) { return h.first == c.name; });
                if (it == m_held.end()) { m_held.emplace_back(c.name, c.value); } else { it->second = c.value; }
                break;
            }
            case TasCommand::Kind::Release: std::erase_if(m_held, [&](const auto& h) { return h.first == c.name; }); break;
            case TasCommand::Kind::Tap: f.actions.emplace_back(c.name, 1.0f); break;
            case TasCommand::Kind::Key: f.keys.emplace_back(c.name, c.keyState); break;
            case TasCommand::Kind::Text:
                if (c.name.size() > 2 && (c.name[0] == 'U' || c.name[0] == 'u') && c.name[1] == '+') {
                    f.text.push_back(char32_t(std::strtoul(c.name.c_str() + 2, nullptr, 16)));
                } else {
                    for (std::size_t i = 0; i < c.name.size();) { f.text.push_back(DecodeUtf8(c.name, i)); }
                }
                break;
            case TasCommand::Kind::Click: f.clicks.push_back({{c.x, c.y}, 2}); break;
            case TasCommand::Kind::Mouse: f.clicks.push_back({{c.x, c.y}, int(c.keyState)}); break;
            case TasCommand::Kind::Scroll: f.scrolls.push_back({c.x, c.y}); break;
            case TasCommand::Kind::Focus: f.focus = c.keyState; break;
            case TasCommand::Kind::ExpectNoLog:
                if (Seen(c.name)) { m_failures.push_back("line " + std::to_string(c.line) + ": a log line with \"" + c.name + "\" should not have been written"); }
                break;
            case TasCommand::Kind::ExpectLog:
                if (!Seen(c.name)) { m_failures.push_back("line " + std::to_string(c.line) + ": no log line with \"" + c.name + "\""); }
                break;
            case TasCommand::Kind::Screenshot: f.screenshot = true; break;
            case TasCommand::Kind::Quit: m_finished = true; break;
            case TasCommand::Kind::WaitLog: break;
        }
        ++m_next;
        if (m_finished) { break; }
    }
    f.actions.insert(f.actions.begin(), m_held.begin(), m_held.end());
    if (m_next >= m_script.commands.size() && !m_waiting) { m_finished = true; }
    f.quit = m_finished;
    ++m_tick;
    return f;
}

} // namespace macro
