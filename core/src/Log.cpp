#include <algorithm>
#include "macro/core/Utf8Path.hpp"
#include "macro/core/Log.hpp"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <string>
#if defined(_WIN32)
#include <io.h>
#define MACRO_ISATTY(f) _isatty(_fileno(f))
#elif defined(__wasm__)
#define MACRO_ISATTY(f) 0
#else
#include <unistd.h>
#define MACRO_ISATTY(f) isatty(fileno(f))
#endif

namespace macro {

std::string LinkPath(std::string_view path) {
    const bool plain = std::all_of(path.begin(), path.end(), [](char c) { return c > ' ' && static_cast<unsigned char>(c) < 0x80; });
    if (plain || path.empty()) { return std::string(path); }
    std::string out = "file://";
    const bool drive = path.size() >= 2 && path[1] == ':'; // C:\... -> file:///C:/...
    if (drive || path.starts_with("\\")) { out += '/'; }
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (char ch : path) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '\\') { out += '/'; }
        else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || c == ':') { out += char(c); }
        else { out += '%', out += kHex[c >> 4], out += kHex[c & 15]; }
    }
    return out;
}

std::string_view ToString(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warning: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "?";
}

void Logger::AddSink(std::unique_ptr<ILogSink> sink) {
    if (sink) { m_sinks.push_back(std::move(sink)); }
}

void Logger::Write(LogLevel level, std::string_view category, std::string_view message) {
    if (level < m_minLevel) { return; }
    for (auto& sink : m_sinks) { sink->Write(level, category, message); }
    if (level >= LogLevel::Error) { Flush(); }
}

void Logger::Flush() {
    for (auto& sink : m_sinks) { sink->Flush(); }
}

ConsoleLogSink::~ConsoleLogSink() {
    m_holdBack = false;
    for (const Line& l : m_held) { Write(l.level, l.category, l.message); }
}

void ConsoleLogSink::Write(LogLevel level, std::string_view category, std::string_view message) {
    if (m_holdBack && MACRO_ISATTY(level >= LogLevel::Warning ? stderr : stdout)) {
        if (m_held.size() < 10000) { m_held.push_back({level, std::string(category), std::string(message)}); }
        return;
    }
    static constexpr const char* kColors[] = {"\x1b[90m", "\x1b[36m", "\x1b[0m", "\x1b[33m", "\x1b[31m", "\x1b[41m"};
    std::FILE* out = level >= LogLevel::Warning ? stderr : stdout;
    // Pad after the closing bracket ("[INFO]  [Engine]") so the columns still line up.
    const std::string_view name = ToString(level);
    const int pad = 5 - static_cast<int>(name.size());
    // ANSI colours only on a terminal (not when redirected to a file or pipe).
    const bool color = MACRO_ISATTY(out) != 0;
    std::fprintf(out, "%s[%.*s]%*s [%.*s] %.*s%s\n", color ? kColors[static_cast<int>(level)] : "",
                 static_cast<int>(name.size()), name.data(), pad > 0 ? pad : 0, "",
                 static_cast<int>(category.size()), category.data(),
                 static_cast<int>(message.size()), message.data(), color ? "\x1b[0m" : "");
    std::fflush(out);
}

FileLogSink::FileLogSink(std::string path) : m_path(std::move(path)), m_file(OpenFileUtf8(m_path, "w")) {}

FileLogSink::~FileLogSink() = default;

void FileLogSink::Write(LogLevel level, std::string_view category, std::string_view message) {
    if (!m_file) { return; }
    std::fprintf(m_file.get(), "[%.*s] [%.*s] %.*s\n",
                 static_cast<int>(ToString(level).size()), ToString(level).data(),
                 static_cast<int>(category.size()), category.data(),
                 static_cast<int>(message.size()), message.data());
}

void FileLogSink::Flush() {
    if (m_file) { std::fflush(m_file.get()); }
}

namespace {
std::atomic<Logger*> g_defaultLogger{nullptr};
}

Logger* DefaultLogger() noexcept { return g_defaultLogger.load(std::memory_order_acquire); }
void SetDefaultLogger(Logger* logger) noexcept { g_defaultLogger.store(logger, std::memory_order_release); }

void LogPrintf(LogLevel level, const char* format, ...) {
    char buffer[2048];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (n < 0) { return; }
    std::string_view text(buffer, std::min<std::size_t>(std::size_t(n), sizeof(buffer) - 1));
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) { text.remove_suffix(1); }
    std::string_view category = "gfx";
    if (text.size() > 2 && text.front() == '[') {
        if (const std::size_t close = text.find("] "); close != std::string_view::npos && close < 24) { category = text.substr(1, close - 1), text.remove_prefix(close + 2); }
    }
    if (level == LogLevel::Warning && (text.find("failed") != std::string_view::npos || text.find("lost") != std::string_view::npos ||
                                       text.find("error") != std::string_view::npos)) { level = LogLevel::Error; }
    if (Logger* logger = DefaultLogger()) { logger->Write(level, category, text); return; }
    std::fprintf(stderr, "[%.*s] %.*s\n", int(category.size()), category.data(), int(text.size()), text.data());
}

} // namespace macro
