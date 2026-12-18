#pragma once
#include "macro/core/NonCopyable.hpp"
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Format.hpp"

namespace macro {

enum class LogLevel : std::uint8_t { Trace, Debug, Info, Warning, Error, Fatal };

std::string_view ToString(LogLevel level) noexcept;

/// A file path for a log line that terminals can open with a click: as it is when it has no spaces or non-ASCII
/// characters, else a file:// URI with %20 escapes and forward slashes (Windows terminals cut "C:\Program Files\x"
/// at the space). Use it for every path the engine prints.
std::string LinkPath(std::string_view nativePath);

/// Output target for log messages (console, file, HTML, in-game overlay, ...).
class ILogSink : public NonCopyable {
public:
    virtual ~ILogSink() = default;
    virtual void Write(LogLevel level, std::string_view category, std::string_view message) = 0;
    virtual void Flush() {}
};

/// Fan-out logger: formats once, forwards to every registered sink at or above the minimum level.
class Logger {
public:
    void AddSink(std::unique_ptr<ILogSink> sink);
    void SetMinimumLevel(LogLevel level) noexcept { m_minLevel = level; }
    LogLevel MinimumLevel() const noexcept { return m_minLevel; }

    void Write(LogLevel level, std::string_view category, std::string_view message);
    void Flush();

    template <typename... Args>
    void Log(LogLevel level, std::string_view category, FormatString<std::type_identity_t<Args>...> fmt, Args&&... args) {
        if (level < m_minLevel) { return; }
        std::string text;
        const FormatArg erased[sizeof...(Args) + 1] = {MakeFormatArg(args)...};
        FormatErasedTo(text, fmt.text, std::span<const FormatArg>(erased, sizeof...(Args)));
        Write(level, category, text);
    }
    template <typename... Args>
    void Info(std::string_view category, FormatString<std::type_identity_t<Args>...> fmt, Args&&... args) {
        Log(LogLevel::Info, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Warn(std::string_view category, FormatString<std::type_identity_t<Args>...> fmt, Args&&... args) {
        Log(LogLevel::Warning, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Error(std::string_view category, FormatString<std::type_identity_t<Args>...> fmt, Args&&... args) {
        Log(LogLevel::Error, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Debug(std::string_view category, FormatString<std::type_identity_t<Args>...> fmt, Args&&... args) {
        Log(LogLevel::Debug, category, fmt, std::forward<Args>(args)...);
    }

private:
    std::vector<std::unique_ptr<ILogSink>> m_sinks;
    LogLevel m_minLevel = LogLevel::Info;
};

/// Coloured stdout/stderr sink. holdBack: while the terminal itself is the game's screen (--terminal), lines meant
/// for it are kept and printed when the sink is destroyed (redirected output is still written at once).
class ConsoleLogSink final : public ILogSink {
public:
    explicit ConsoleLogSink(bool holdBack = false) : m_holdBack(holdBack) {}
    ~ConsoleLogSink() override;
    void Write(LogLevel level, std::string_view category, std::string_view message) override;

private:
    struct Line { LogLevel level; std::string category, message; };
    bool m_holdBack = false;
    std::vector<Line> m_held;
};

/// Plain-text file sink.
class FileLogSink final : public ILogSink {
public:
    explicit FileLogSink(std::string path);
    ~FileLogSink() override;
    void Write(LogLevel level, std::string_view category, std::string_view message) override;
    void Flush() override;

private:
    struct FileCloser { void operator()(std::FILE* f) const noexcept { std::fclose(f); } };
    std::string m_path;
    std::unique_ptr<std::FILE, FileCloser> m_file; ///< closed automatically (RAII)
};

/// The process's logger, for code that has no EngineContext (graphics backends, windows, the VR runtime): the engine
/// sets it while it lives. Null before and after: LogPrintf then writes to stderr.
Logger* DefaultLogger() noexcept;
void SetDefaultLogger(Logger* logger) noexcept;
/// A printf-style line to the default logger. A "[category] " prefix becomes the category ("gfx" otherwise); a
/// Warning whose text says failed / lost / error is raised to an Error. A trailing newline is dropped.
void LogPrintf(LogLevel level, const char* format, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

} // namespace macro
