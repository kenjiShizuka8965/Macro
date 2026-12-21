#include "macro/core/GraphicsBackends.hpp"
#include "macro/runtime/CommandLine.hpp"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include "macro/core/Format.hpp"

namespace macro {
namespace {

bool ParseInt(std::string_view text, long long low, long long high, long long& out) {
    const std::string s(text);
    if (s.empty()) { return false; }
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end != s.c_str() + s.size() || v < low || v > high) { return false; }
    out = v;
    return true;
}

/// Every option ParseCommandLine knows, for "did you mean" suggestions.
constexpr std::string_view kOptions[] = {
    "--help", "--size", "--width", "--height", "--fullscreen", "--windowed", "--renderer", "--vsync", "--no-vsync", "--terminal",
    "--profile", "--max-fps", "--threads", "--threads-for", "--calibrate-threads", "--physics-threads", "--single-threaded",
    "--render-thread", "--no-render-thread", "--hz", "--time-scale", "--seed", "--game", "--dir", "--frames", "--bench", "--headless",
    "--no-hot-reload", "--portable", "--verbose", "--quiet", "--log-level", "--set", "--list-settings", "--help-all", "--record", "--replay", "--tas", "--screenshot-at", "--server", "--connect"};

std::size_t EditDistance(std::string_view a, std::string_view b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) { row[j] = j; }
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diagonal = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0u : 1u)});
            diagonal = up;
        }
    }
    return row[b.size()];
}

/// The closest known option within 2 edits (or one that starts with what was typed), or empty.
std::string_view Suggest(std::string_view typed) {
    std::string_view best;
    std::size_t bestDistance = 3;
    for (std::string_view o : kOptions) {
        const std::size_t d = (typed.size() >= 4 && o.starts_with(typed)) ? 1 : EditDistance(typed, o);
        if (d < bestDistance) { best = o, bestDistance = d; }
    }
    return best;
}

bool ParseFloat(std::string_view text, double low, double high, double& out) {
    const std::string s(text);
    if (s.empty()) { return false; }
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size() || !std::isfinite(v) || v < low || v > high) { return false; }
    out = v;
    return true;
}

} // namespace

CommandLineResult ParseCommandLine(int argc, const char* const* argv, EngineConfig& config) {
    CommandLineResult result;
    auto fail = [&](std::string message) {
        result.action = CommandLineResult::Action::Error;
        result.message = std::move(message);
        return result;
    };
    // MACRO_SET="audio.master=5;display.vsync=off": settings for every run started from this environment (CI keeps
    // the volume low with it). Applied first, so --set on the command line still wins.
    if (const char* env = std::getenv("MACRO_SET")) {
        std::string_view rest(env);
        while (!rest.empty()) {
            const std::size_t end = rest.find(';');
            const std::string_view item = rest.substr(0, end);
            if (const std::size_t eq = item.find('='); eq != std::string_view::npos && eq > 0) {
                config.settingOverrides.emplace_back(std::string(item.substr(0, eq)), std::string(item.substr(eq + 1)));
            }
            if (end == std::string_view::npos) { break; }
            rest = rest.substr(end + 1);
        }
    }
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        std::string_view value;
        bool hasValue = false;
        if (const auto eq = arg.find('='); arg.starts_with("--") && eq != std::string_view::npos) { // --opt=value
            value = arg.substr(eq + 1);
            arg = arg.substr(0, eq);
            hasValue = true;
        }
        auto take = [&]() -> bool { // the option's value: "--opt=value" or "--opt value"
            if (hasValue) { return true; }
            if (i + 1 >= argc) { return false; }
            value = argv[++i];
            return true;
        };
        long long n = 0;
        double x = 0.0;
        if (arg == "-h" || arg == "--help") {
            result.action = CommandLineResult::Action::ShowHelp;
            return result;
        } else if (arg == "--help-all") {
            result.action = CommandLineResult::Action::ShowFullHelp;
            return result;
        } else if (arg == "--list-settings") {
            config.listSettings = true;
            if (config.logLevel < 0) { config.logLevel = 0; } // just the table (warnings still show)
        } else if (arg == "--size") { // WIDTHxHEIGHT
            if (!take()) { return fail("--size needs a value such as 1600x900"); }
            const auto x_ = value.find_first_of("xX");
            long long w = 0, h = 0;
            if (x_ == std::string_view::npos || !ParseInt(value.substr(0, x_), 160, 16384, w) || !ParseInt(value.substr(x_ + 1), 160, 16384, h)) {
                return fail(Format("--size: expected WIDTHxHEIGHT between 160 and 16384, got '{}'", value));
            }
            config.windowWidth = static_cast<int>(w);
            config.windowHeight = static_cast<int>(h);
            config.windowSizeSet = true;
        } else if (arg == "--width" || arg == "--height") {
            if (!take() || !ParseInt(value, 160, 16384, n)) { return fail(Format("{}: expected 160..16384", arg)); }
            (arg == "--width" ? config.windowWidth : config.windowHeight) = static_cast<int>(n);
            config.windowSizeSet = true;
        } else if (arg == "--fullscreen") {
            config.fullscreen = true;
            config.settingOverrides.emplace_back("display.mode", "Fullscreen");
        } else if (arg == "--windowed") {
            config.fullscreen = false;
            config.settingOverrides.emplace_back("display.mode", "Windowed");
        } else if (arg == "--renderer") {
            if (!take() || (value != "gl" && value != "gfx" && value != "software")) { return fail("--renderer: expected gl, gfx or software"); }
            config.renderer = std::string(value);
            config.settingOverrides.emplace_back("render.renderer", value == "gl" ? "OpenGL" : value == "gfx" ? "gfx" : "Software");
        } else if (arg == "--vsync") {
            config.vsync = true;
            config.settingOverrides.emplace_back("display.vsync", "on");
        } else if (arg == "--no-vsync") {
            config.vsync = false;
            config.settingOverrides.emplace_back("display.vsync", "off");
        } else if (arg == "--tas") {
            if (!take() || value.empty()) { return fail("--tas: expected a script file (Tas.hpp)"); }
            config.tasScript = std::string(value);
        } else if (arg == "--screenshot-at") { // N FILE: at frame N save the frame as PNG and quit (render validation)
            if (!take() || !ParseInt(value, 1, 100000000, n)) { return fail("--screenshot-at: expected a frame number, then a .png file"); }
            if (!take() || value.empty()) { return fail("--screenshot-at: expected a file for the image"); }
            config.screenshotAtFrame = n;
            config.screenshotFile = std::string(value);
        } else if (arg == "--record" || arg == "--replay") {
            if (!take() || value.empty()) { return fail(Format("{}: expected a file name", arg)); }
            (arg == "--record" ? config.recordReplay : config.playReplay) = std::string(value);
        } else if (arg == "--set") {
            if (!take() || value.find('=') == std::string_view::npos || value.front() == '=') { return fail("--set: expected KEY=VALUE, e.g. audio.music=50"); }
            const std::size_t eq = value.find('=');
            config.settingOverrides.emplace_back(std::string(value.substr(0, eq)), std::string(value.substr(eq + 1)));
        } else if (arg == "--terminal") {
            // The mode is optional: "--terminal", "--terminal=text" or "--terminal text".
            auto isMode = [](std::string_view m) { return m == "auto" || m == "kitty" || m == "text" || m == "ascii"; };
            if (!hasValue && i + 1 < argc && isMode(argv[i + 1])) { value = argv[++i], hasValue = true; }
            if (hasValue && !isMode(value)) { return fail("--terminal: expected auto, kitty, text or ascii"); }
            config.terminal = hasValue ? std::string(value) : "auto";
            config.renderer = "software";
        } else if (arg == "--profile") {
            config.profileOverlay = true;
        } else if (arg == "--max-fps") {
            if (!take() || !ParseInt(value, 0, 1000, n)) { return fail("--max-fps: expected 0 (unlimited) .. 1000"); }
            config.maxFps = static_cast<int>(n);
            config.settingOverrides.emplace_back("display.maxFps", std::string(value));
        } else if (arg == "--threads") {
            if (!take() || !ParseInt(value, -1, 64, n)) { return fail("--threads: expected 1 (single-threaded) .. 64 threads, main thread included, or -1 (every core)"); }
            config.workerThreads = n < 0 ? -1 : std::max(0, static_cast<int>(n) - 1); // the pool's workers + the main thread
            config.settingOverrides.emplace_back("performance.threads", n < 0 ? "0" : std::string(value));
        } else if (arg == "--threads-for") {
            const auto bad = [&] { return fail("--threads-for: expected NAME=N (N >= 1) or NAME=auto, e.g. software-render=4"); };
            if (!take()) { return bad(); }
            const auto eq = value.find('=');
            if (eq == std::string_view::npos || eq == 0) { return bad(); }
            const std::string_view count = value.substr(eq + 1);
            int threads = -1;
            if (count != "auto") {
                if (!ParseInt(count, 1, 64, n)) { return bad(); }
                threads = static_cast<int>(n);
            }
            config.threadSettings.emplace_back(std::string(value.substr(0, eq)), threads);
        } else if (arg == "--calibrate-threads") {
            config.calibrateThreads = true;
        } else if (arg == "--physics-threads") {
            if (!take() || !ParseInt(value, 0, 64, n)) { return fail("--physics-threads: expected 0 (all) .. 64 (1 = one thread, the default)"); }
            config.physicsThreads = static_cast<int>(n);
        } else if (arg == "--single-threaded") {
            config.workerThreads = 0;
            config.renderThread = false;
        } else if (arg == "--render-thread") {
            config.renderThread = true;
        } else if (arg == "--no-render-thread") {
            config.renderThread = false;
        } else if (arg == "--hz") {
            if (!take() || !ParseFloat(value, 10.0, 1000.0, x)) { return fail("--hz: expected a fixed-step rate of 10..1000"); }
            config.fixedHz = static_cast<float>(x);
        } else if (arg == "--time-scale") {
            if (!take() || !ParseFloat(value, 0.0, 16.0, x)) { return fail("--time-scale: expected 0..16"); }
            config.timeScale = static_cast<float>(x);
        } else if (arg == "--seed") {
            if (!take() || !ParseInt(value, 0, 0x7fffffffffffffffLL, n)) { return fail("--seed: expected a non-negative integer"); }
            config.seed = static_cast<std::uint64_t>(n);
        } else if (arg == "--game") {
            if (!take() || value.empty()) { return fail("--game needs a module name"); }
            config.gameModule = std::string(value);
        } else if (arg == "--dir") {
            if (!take() || value.empty()) { return fail("--dir needs a folder"); }
            config.gameDirectory = std::string(value);
        } else if (arg == "--frames") {
            if (!take() || !ParseInt(value, 1, 100000000, n)) { return fail("--frames: expected a frame count (1 .. 100000000)"); }
            config.maxFrames = n;
        } else if (arg == "--bench") {
            if (!take() || value.empty()) { return fail("--bench needs a file for the report"); }
            config.benchFile = std::string(value);
        } else if (arg == "--server") { // optional port
            config.netServerPort = 27015;
            if (hasValue || (i + 1 < argc && argv[i + 1][0] != '-' && argv[i + 1][0] != 0)) {
                if (!take() || !ParseInt(value, 1, 65535, n)) { return fail("--server: expected a port (1 .. 65535)"); }
                config.netServerPort = std::uint16_t(n);
            }
        } else if (arg == "--connect") {
            if (!take() || value.empty()) { return fail("--connect needs host:port"); }
            config.netConnect = std::string(value);
        } else if (arg == "--headless") {
            config.headless = true;
        } else if (arg == "--no-hot-reload") {
            config.hotReload = false;
        } else if (arg == "--portable") {
            config.portable = true;
        } else if (arg == "-v" || arg == "--verbose") { // -v: debug, -v -v: trace
            config.logLevel = std::min((config.logLevel < 0 ? 1 : config.logLevel) + 1, 3);
        } else if (arg == "-q" || arg == "--quiet") {
            config.logLevel = 0;
        } else if (arg == "--log-level") {
            if (!take() || !ParseInt(value, 0, 3, n)) { return fail("--log-level: expected 0 (warnings and errors) .. 3 (trace); 1 is the default"); }
            config.logLevel = static_cast<int>(n);
        } else {
            // Not fatal: games read their own options (--laps); but a typo of an engine option gets a hint.
            const std::string_view hint = arg.starts_with("-") ? Suggest(arg) : std::string_view{};
            result.message += Format("{}ignored unknown option '{}'{}{}{}", result.message.empty() ? "" : "; ", argv[i],
                                     hint.empty() ? "" : " (did you mean ", hint, hint.empty() ? "" : "?)");
        }
    }
    return result;
}

/// The --renderer line: only the renderers this build has (build.zig -Dgraphics).
std::string RendererHelp() {
    std::string gpu;
    if (MACRO_GRAPHICS_VULKAN) { gpu += "Vulkan"; }
    if (MACRO_GRAPHICS_METAL) { gpu += gpu.empty() ? "Metal" : " / Metal"; }
    if (MACRO_GRAPHICS_WEBGPU) { gpu += gpu.empty() ? "WebGPU" : " / WebGPU"; }
    std::string out = MACRO_GRAPHICS_OPENGL ? Format("  --renderer R          gl = OpenGL{}, gfx = gfx on {}{},\n", std::string_view(kDefaultRenderer) == "gl" ? " (default)" : "",
                                                     gpu.empty() ? "the GPU" : gpu, " (falls back to gl)")
                                            : Format("  --renderer R          gfx = gfx on {} (default),\n", gpu.empty() ? "the GPU" : gpu);
    return out + "                        software = gfx on the CPU, no GPU API needed\n";
}

std::string CommandLineCommonHelp() {
    return "  --size WxH            window size in pixels (default: 1280x720 scaled to the monitor)\n"
           "  --fullscreen          start fullscreen (F11 toggles at run time)\n"
           "  --no-vsync            don't wait for the display (measure the real frame rate)\n"
           + RendererHelp() +
           "  --set KEY=VALUE       change a setting for this run, e.g. --set audio.music=50\n"
           "  --list-settings       print every setting with its values and quit\n"
           "  --portable            keep saves / settings next to the program (user/)\n"
           "  -v, --verbose         more log output (-v -v: trace); -q: warnings only\n"
           "  -h, --help            this text; --help-all: every engine option (threads, simulation,\n"
           "                        networking, replays, TAS scripts, diagnostics)\n";
}

std::string CommandLineHelp(std::string_view program) {
    return Format("usage: {} [options]\n"
                  "\n"
                  "Window\n"
                  "  --size WxH            window size in pixels, the size the renderer draws (default: 1280x720 scaled to the\n                        monitor); also --width N, --height N\n"
                  "  --fullscreen          start fullscreen (F11 toggles at run time); --windowed\n"
                  "  --vsync, --no-vsync   synchronise presentation with the display (default on)\n"
                  "  --max-fps N           frame limiter, 0 = unlimited (default)\n"
                  "  --profile             show the frame-time overlay (Ctrl+Shift+O toggles, Ctrl+Shift+L saves a recording)\n"
                  "  --terminal [MODE]     draw in this terminal (software renderer): auto (default), kitty, text, ascii\n"
                  "{}"
                  "Threads\n"
                  "  --threads N           threads in the job pool, main thread included: 1 = single-threaded,\n"
                  "                        -1 = every core (default). Each part uses only what pays off (below)\n"
                  "  --threads-for NAME=N  pin one part's threads (N or auto), e.g. software-render=4; others are\n"
                  "                        calibrated during play and saved in config://threads.txt\n"
                  "  --calibrate-threads   ignore threads.txt and calibrate again\n"
                  "  --render-thread       draw on a separate render thread: more throughput when the CPU is\n"
                  "                        busy, one frame more input latency (default off)\n"
                  "  --no-render-thread    draw on the main thread\n"
                  "  --single-threaded     same as --threads 1 --no-render-thread\n"
                  "Simulation\n"
                  "  --hz N                fixed simulation rate (default 120)\n"
                  "  --time-scale X        speed up / slow down game time (default 1)\n"
                  "  --seed N              master random seed (default: time based)\n"
                  "  --headless            no window, renderer, audio or input\n"
                  "  --server [PORT]       host a network session (UDP, default 27015); with --headless: a dedicated server\n"
                  "  --connect HOST:PORT   join a network session\n"
                  "  --frames N            quit after N frames (tests, leak checks)\n"
                  "  --bench FILE          at exit write frame-time percentiles + per-system costs as JSON\n"
                  "                        (use with --frames and --no-vsync; tools/dev/bench.sh compares runs)\n"
                  "  --screenshot-at N FILE\n"
                  "                        at the end of frame N (1-based) write the rendered frame as PNG to FILE and\n"
                  "                        quit (render validation: pair with --tas and --seed for the same pose)\n"
                  "  --physics-threads N   physics solver threads: 1 (default), 0 = all, N (only for big worlds)\n"
                  "Game\n"
                  "  --game NAME           game module to load (default: the one this program was built for)\n"
                  "  --dir PATH            folder with the game library and assets (default: next to the program)\n"
                  "  --no-hot-reload       do not watch the game library and assets for changes\n"
                  "  --portable            keep saves/settings in <dir>/user instead of the OS user folders\n"
                  "  --set KEY=VALUE       change an engine setting for this run (not saved), e.g. audio.music=50;\n"
                  "                        saved settings live in config://settings.txt\n"
                  "  --list-settings       print every setting (key, values, current value, help) and quit\n"
                  "                        (MACRO_SET=\"KEY=VALUE;KEY=VALUE\" in the environment: --set for every run)\n"
                  "  --record FILE         record frame times + input of this run (a replay)\n"
                  "  --replay FILE         play a recording back exactly; reports desyncs, quits at the end\n"
                  "Diagnostics\n"
                  "  -v, --verbose         more log output (-v debug, -v -v trace); also MACRO_DEBUG=0..3\n"
                  "  -q, --quiet           warnings and errors only\n"
                  "  --log-level N         0 = warnings/errors, 1 = info (default), 2 = debug, 3 = trace\n"
                  "                        (MACRO_DEBUG=3 also prints renderer plans, 4 the generated shader code)\n"
                  "  -h, --help            the common options; --help-all: this full list\n"
                  "Options take their value as '--opt value' or '--opt=value'.\n",
                  program, RendererHelp());
}

// ------------------------------------------------------------------------------------------------- CommandLine

CommandLine::CommandLine(std::string program, std::string summary) : m_program(std::move(program)), m_summary(std::move(summary)) {}

CommandLine& CommandLine::Flag(std::string name, std::string help, bool& out) {
    return Flag(std::move(name), std::move(help), std::function<void()>([&out] { out = true; }));
}
CommandLine& CommandLine::Flag(std::string name, std::string help, std::function<void()> apply) {
    m_entries.push_back({std::move(name), {}, std::move(help), [f = std::move(apply)](std::string_view) { f(); return true; }, true});
    return *this;
}
CommandLine& CommandLine::Option(std::string name, std::string metavar, std::string help, Apply apply) {
    m_entries.push_back({std::move(name), std::move(metavar), std::move(help), std::move(apply)});
    return *this;
}
CommandLine& CommandLine::Option(std::string name, std::string metavar, std::string help, std::string& out) {
    return Option(std::move(name), std::move(metavar), std::move(help), [&out](std::string_view v) { out = std::string(v); return true; });
}
CommandLine& CommandLine::Option(std::string name, std::string metavar, std::string help, int& out, int low, int high) {
    return Option(std::move(name), std::move(metavar), std::move(help), [&out, low, high](std::string_view v) {
        long long n = 0;
        if (!ParseInt(v, low, high, n)) { return false; }
        out = static_cast<int>(n);
        return true;
    });
}
CommandLine& CommandLine::Option(std::string name, std::string metavar, std::string help, float& out, float low, float high) {
    return Option(std::move(name), std::move(metavar), std::move(help), [&out, low, high](std::string_view v) {
        double x = 0.0;
        if (!ParseFloat(v, low, high, x)) { return false; }
        out = static_cast<float>(x);
        return true;
    });
}
CommandLine& CommandLine::Choice(std::string name, std::vector<std::string> choices, std::string help, int& out) {
    std::string metavar;
    for (const std::string& c : choices) { metavar += (metavar.empty() ? "" : "|") + c; }
    return Option(std::move(name), std::move(metavar), std::move(help), [&out, choices = std::move(choices)](std::string_view v) {
        for (std::size_t i = 0; i < choices.size(); ++i) { if (choices[i] == v) { out = static_cast<int>(i); return true; } }
        long long n = 0; // or its number, from 1
        if (ParseInt(v, 1, static_cast<long long>(choices.size()), n)) { out = static_cast<int>(n - 1); return true; }
        return false;
    });
}
CommandLine& CommandLine::Positional(std::string metavar, std::string help, std::string& out, bool required) {
    m_entries.push_back({{}, std::move(metavar), std::move(help), [&out](std::string_view v) { out = std::string(v); return true; }, false, true, required});
    return *this;
}

CommandLine& CommandLine::Example(std::string arguments, std::string what) {
    m_examples.emplace_back(std::move(arguments), std::move(what));
    return *this;
}

CommandLineResult CommandLine::Parse(int argc, const char* const* argv, EngineConfig& config) const {
    std::vector<const char*> rest{argc > 0 ? argv[0] : m_program.c_str()};
    std::vector<bool> seen(m_entries.size(), false);
    auto fail = [](std::string message) { CommandLineResult r; r.action = CommandLineResult::Action::Error, r.message = std::move(message); return r; };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        bool used = false;
        for (std::size_t e = 0; e < m_entries.size() && !used; ++e) {
            const Entry& en = m_entries[e];
            if (en.positional) {
                if (!arg.starts_with("-") && !seen[e]) { en.apply(arg), seen[e] = true, used = true; }
                continue;
            }
            const bool exact = arg == en.name, joined = !en.flag && arg.size() > en.name.size() && arg.starts_with(en.name) && arg[en.name.size()] == '=';
            if (!exact && !joined) { continue; }
            used = true, seen[e] = true;
            if (en.flag) { en.apply({}); continue; }
            std::string_view value;
            if (joined) { value = arg.substr(en.name.size() + 1); }
            else if (i + 1 < argc) { value = argv[++i]; }
            else { return fail(Format("{} needs a value ({})", en.name, en.metavar)); }
            if (!en.apply(value)) { return fail(Format("{} {}: '{}' isn't valid ({})", en.name, en.metavar, value, en.help)); }
        }
        if (!used) { rest.push_back(argv[i]); }
    }
    CommandLineResult r = ParseCommandLine(static_cast<int>(rest.size()), rest.data(), config);
    if (r.action != CommandLineResult::Action::Run) { return r; }
    for (std::size_t e = 0; e < m_entries.size(); ++e) {
        if (m_entries[e].positional && m_entries[e].required && !seen[e]) { return fail(Format("missing {} (see --help)", m_entries[e].metavar)); }
    }
    return r;
}

std::string CommandLine::Help(bool full) const {
    auto row = [](std::string left, const std::string& help) {
        return "  " + left + (left.size() < 22 ? std::string(22 - left.size(), ' ') : "\n" + std::string(24, ' ')) + help + "\n";
    };
    std::string usage = "usage: " + m_program + " [options]";
    for (const Entry& e : m_entries) { if (e.positional) { usage += e.required ? " " + e.metavar : " [" + e.metavar + "]"; } }
    std::string out = usage + "\n";
    if (!m_summary.empty()) { out += "\n" + m_summary + "\n"; }
    if (!m_entries.empty()) {
        out += "\nOptions\n";
        for (const Entry& e : m_entries) { out += row(e.positional ? e.metavar : e.flag ? e.name : e.name + " " + e.metavar, e.help); }
    }
    if (!m_examples.empty()) {
        out += "\nExamples\n";
        for (const auto& [args, what] : m_examples) { out += "  " + m_program + (args.empty() ? "" : " " + args) + "\n      " + what + "\n"; }
    }
    if (!full) { return out + "\nEngine options (common)\n" + CommandLineCommonHelp(); }
    std::string engine = CommandLineHelp(m_program);
    if (const std::size_t nl = engine.find('\n'); engine.starts_with("usage:") && nl != std::string::npos) { engine = engine.substr(nl + 1); } // one usage line
    return out + "\nEngine options" + engine;
}

std::optional<int> CommandLine::Run(int argc, const char* const* argv, EngineConfig& config) const {
    const CommandLineResult r = Parse(argc, argv, config);
    if (r.action == CommandLineResult::Action::ShowHelp || r.action == CommandLineResult::Action::ShowFullHelp) {
        std::fputs(Help(r.action == CommandLineResult::Action::ShowFullHelp).c_str(), stdout);
        return 0;
    }
    if (r.action == CommandLineResult::Action::Error) { std::fprintf(stderr, "%s: %s\n", m_program.c_str(), r.message.c_str()); return 2; }
    if (!r.message.empty()) { std::fprintf(stderr, "%s: %s\n", m_program.c_str(), r.message.c_str()); }
    return std::nullopt;
}

} // namespace macro
