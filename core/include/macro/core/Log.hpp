#pragma once
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace macro {

enum class LogLevel : std::uint8_t { Trace, Debug, Info, Warning, Error, Fatal };

std::string_view ToString(LogLevel level) noexcept;

/// Output target for log messages (console, file, HTML, in-game overlay, ...).
class ILogSink {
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
    void Log(LogLevel level, std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        if (level < m_minLevel) { return; }
        Write(level, category, std::format(fmt, std::forward<Args>(args)...));
    }
    template <typename... Args>
    void Info(std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        Log(LogLevel::Info, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Warn(std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        Log(LogLevel::Warning, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Error(std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        Log(LogLevel::Error, category, fmt, std::forward<Args>(args)...);
    }
    template <typename... Args>
    void Debug(std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        Log(LogLevel::Debug, category, fmt, std::forward<Args>(args)...);
    }

private:
    std::vector<std::unique_ptr<ILogSink>> m_sinks;
    LogLevel m_minLevel = LogLevel::Info;
};

/// Coloured stdout/stderr sink.
class ConsoleLogSink final : public ILogSink {
public:
    void Write(LogLevel level, std::string_view category, std::string_view message) override;
};

/// Plain-text file sink.
class FileLogSink final : public ILogSink {
public:
    explicit FileLogSink(std::string path);
    ~FileLogSink() override;
    void Write(LogLevel level, std::string_view category, std::string_view message) override;
    void Flush() override;

private:
    std::string m_path;
    std::FILE* m_file = nullptr;
};

} // namespace macro
