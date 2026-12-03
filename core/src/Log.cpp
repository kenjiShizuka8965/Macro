#include "macro/core/Log.hpp"
#include <cstdio>

namespace macro {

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

void ConsoleLogSink::Write(LogLevel level, std::string_view category, std::string_view message) {
    static constexpr const char* kColors[] = {"\x1b[90m", "\x1b[36m", "\x1b[0m", "\x1b[33m", "\x1b[31m", "\x1b[41m"};
    std::FILE* out = level >= LogLevel::Warning ? stderr : stdout;
    std::fprintf(out, "%s[%-5.*s] [%.*s] %.*s\x1b[0m\n", kColors[static_cast<int>(level)],
                 static_cast<int>(ToString(level).size()), ToString(level).data(),
                 static_cast<int>(category.size()), category.data(),
                 static_cast<int>(message.size()), message.data());
    std::fflush(out);
}

FileLogSink::FileLogSink(std::string path) : m_path(std::move(path)) {
    m_file = std::fopen(m_path.c_str(), "w");
}

FileLogSink::~FileLogSink() {
    if (m_file) { std::fclose(m_file); }
}

void FileLogSink::Write(LogLevel level, std::string_view category, std::string_view message) {
    if (!m_file) { return; }
    std::fprintf(m_file, "[%.*s] [%.*s] %.*s\n",
                 static_cast<int>(ToString(level).size()), ToString(level).data(),
                 static_cast<int>(category.size()), category.data(),
                 static_cast<int>(message.size()), message.data());
}

void FileLogSink::Flush() {
    if (m_file) { std::fflush(m_file); }
}

} // namespace macro
