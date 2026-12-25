// Crash reports (see CrashReport.hpp). Everything reached from the handlers uses fixed buffers and raw write().
#include "macro/core/CrashReport.hpp"
#include "macro/core/Utf8Path.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <io.h>
#include <fcntl.h>
#elif !defined(__wasi__)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#define MACRO_HAS_BACKTRACE 1
#endif
#endif

namespace macro::crash {

namespace {
constexpr std::size_t kPath = 1024, kTailLines = 64, kLine = 256;
char g_folder[kPath] = {};
char g_app[128] = {};
char g_version[64] = {};
std::atomic<bool> g_installed{false};
// the log tail: a ring of fixed lines, written by the sink, read by the handler
char g_tail[kTailLines][kLine] = {};
std::atomic<std::uint32_t> g_tailNext{0};

void Copy(char* dst, std::size_t cap, const std::string& s) {
    const std::size_t n = std::min(cap - 1, s.size());
    std::memcpy(dst, s.data(), n), dst[n] = 0;
}

// -- async-signal-safe writing --
#if defined(_WIN32)
using Fd = int;
int RawWrite(Fd fd, const char* s, std::size_t n) { return _write(fd, s, unsigned(n)); }
#elif !defined(__wasi__)
using Fd = int;
int RawWrite(Fd fd, const char* s, std::size_t n) { return int(::write(fd, s, n)); }
#endif

#if !defined(__wasi__)
void Put(Fd fd, const char* s) { RawWrite(fd, s, std::strlen(s)); }
void PutHex(Fd fd, std::uintptr_t v) {
    char b[2 + 16 + 1];
    b[0] = '0', b[1] = 'x';
    for (int i = 0; i < 16; ++i) { const int d = int((v >> ((15 - i) * 4)) & 15); b[2 + i] = char(d < 10 ? '0' + d : 'a' + d - 10); }
    b[18] = 0;
    Put(fd, b);
}
/// crash-<unix seconds>-<pid> into `out` (folder/crash-N + ext)
void ReportPath(char* out, std::size_t cap, unsigned long long stamp, const char* ext) {
    out[0] = 0;
    std::size_t at = 0;
    auto add = [&](const char* s) { while (*s && at + 1 < cap) { out[at++] = *s++; } out[at] = 0; };
    add(g_folder);
    add("/crash-");
    char num[24];
    int i = 23;
    num[i] = 0;
    do { num[--i] = char('0' + stamp % 10), stamp /= 10; } while (stamp && i > 0);
    add(num + i);
    // -<process id>: two crashes in one second (or two processes) do not overwrite each other
#if defined(_WIN32)
    unsigned long long pid = GetCurrentProcessId();
#else
    unsigned long long pid = (unsigned long long)getpid();
#endif
    add("-");
    i = 23;
    do { num[--i] = char('0' + pid % 10), pid /= 10; } while (pid && i > 0);
    add(num + i);
    add(ext);
}
const char* SignalName(int s) {
    switch (s) {
#if !defined(_WIN32)
    case SIGSEGV: return "SIGSEGV (segmentation fault)";
    case SIGBUS: return "SIGBUS (bus error)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    case SIGABRT: return "SIGABRT (abort)";
#endif
    default: return "fatal error";
    }
}
void WriteBody(Fd fd, const char* what, std::uintptr_t address, void* const* frames, int count) {
    Put(fd, what), Put(fd, " at "), PutHex(fd, address), Put(fd, "\n");
    Put(fd, "app: "), Put(fd, g_app), Put(fd, " "), Put(fd, g_version), Put(fd, "\n");
    Put(fd, "\nstack:\n");
    for (int i = 0; i < count; ++i) { Put(fd, "  "), PutHex(fd, std::uintptr_t(frames[i])), Put(fd, "\n"); }
#if defined(MACRO_HAS_BACKTRACE)
    if (count > 0) { Put(fd, "\nsymbols:\n"); backtrace_symbols_fd(frames, count, fd); } // (writes straight to fd, no malloc)
#endif
    Put(fd, "\nlast log lines:\n");
    const std::uint32_t next = g_tailNext.load(std::memory_order_relaxed);
    for (std::uint32_t k = next > kTailLines ? next - kTailLines : 0; k < next; ++k) { Put(fd, g_tail[k % kTailLines]), Put(fd, "\n"); }
}
#endif

#if !defined(_WIN32) && !defined(__wasi__)
struct sigaction g_old[32];
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
alignas(16) char g_altStack[64 * 1024];

void Handler(int sig, siginfo_t* info, void*) {
    char path[kPath + 32];
    ReportPath(path, sizeof path, (unsigned long long)std::time(nullptr), ".txt");
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        void* frames[64];
        int count = 0;
#if defined(MACRO_HAS_BACKTRACE)
        count = backtrace(frames, 64);
#endif
        WriteBody(fd, SignalName(sig), info ? std::uintptr_t(info->si_addr) : 0, frames, count);
        ::close(fd);
        Put(2, "\n*** crashed: report written to "), Put(2, path), Put(2, "\n");
    }
    // hand over to the previous handler (or the default: core dump / exit status), once
    for (std::size_t i = 0; i < std::size(kSignals); ++i) { if (kSignals[i] == sig) { sigaction(sig, &g_old[i], nullptr); } }
    raise(sig);
}
#endif

#if defined(_WIN32)
LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
LONG WINAPI Filter(EXCEPTION_POINTERS* ex) {
    const unsigned long long stamp = (unsigned long long)std::time(nullptr);
    char path[kPath + 32];
    ReportPath(path, sizeof path, stamp, ".dmp");
    const HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) { // (dbghelp, loaded here: not linked, so a missing DLL costs only the dump)
        using WriteDump = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
        if (const HMODULE dbghelp = LoadLibraryA("dbghelp.dll")) {
            if (const auto write = reinterpret_cast<WriteDump>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")))) {
                MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), ex, FALSE};
                write(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &info, nullptr, nullptr);
            }
        }
        CloseHandle(file);
    }
    ReportPath(path, sizeof path, stamp, ".txt");
    const int fd = _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0644);
    if (fd >= 0) {
        void* frames[62];
        const int count = int(CaptureStackBackTrace(0, 62, frames, nullptr));
        char what[48];
        std::snprintf(what, sizeof what, "exception 0x%08lx", ex && ex->ExceptionRecord ? ex->ExceptionRecord->ExceptionCode : 0ul);
        WriteBody(fd, what, ex && ex->ExceptionRecord ? std::uintptr_t(ex->ExceptionRecord->ExceptionAddress) : 0, frames, count);
        _close(fd);
    }
    return g_previous ? g_previous(ex) : EXCEPTION_CONTINUE_SEARCH;
}
#endif

class TailSink final : public ILogSink {
public:
    void Write(LogLevel level, std::string_view category, std::string_view message) override {
        static constexpr const char* kLevel[] = {"trace", "debug", "info", "warn", "error", "fatal"};
        const std::uint32_t k = g_tailNext.load(std::memory_order_relaxed);
        char* line = g_tail[k % kTailLines];
        std::snprintf(line, kLine, "[%s] %.*s: %.*s", kLevel[std::min<std::size_t>(std::size_t(level), 5)], int(category.size()), category.data(), int(message.size()), message.data());
        g_tailNext.store(k + 1, std::memory_order_release);
    }
};
} // namespace

bool Install(const std::string& folder, const std::string& app, const std::string& version) {
    Copy(g_folder, sizeof g_folder, folder), Copy(g_app, sizeof g_app, app), Copy(g_version, sizeof g_version, version);
#if defined(__wasi__)
    return false;
#elif defined(_WIN32)
    if (!g_installed.exchange(true)) { g_previous = SetUnhandledExceptionFilter(Filter); }
    return true;
#else
    if (g_installed.exchange(true)) { return true; }
    stack_t ss{};
    ss.ss_sp = g_altStack, ss.ss_size = sizeof g_altStack;
    sigaltstack(&ss, nullptr); // (a stack overflow still has a stack to report on)
    struct sigaction sa{};
    sa.sa_sigaction = Handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
#if defined(MACRO_HAS_BACKTRACE)
    { void* warm[1]; backtrace(warm, 1); } // (loads libgcc's unwinder now: the first call may allocate)
#endif
    for (std::size_t i = 0; i < std::size(kSignals); ++i) { sigaction(kSignals[i], &sa, &g_old[i]); }
    return true;
#endif
}

void Uninstall() {
    if (!g_installed.exchange(false)) { return; }
#if defined(_WIN32)
    SetUnhandledExceptionFilter(g_previous);
#elif !defined(__wasi__)
    for (std::size_t i = 0; i < std::size(kSignals); ++i) { sigaction(kSignals[i], &g_old[i], nullptr); }
#endif
}

std::unique_ptr<ILogSink> LogTail() { return std::make_unique<TailSink>(); }

std::vector<Report> PendingReports(const std::string& folder) {
    std::vector<Report> out;
#if !defined(__wasi__)
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(PathFromUtf8(folder), ec)) {
        const std::string name = Utf8FromPath(e.path().filename());
        if (!name.starts_with("crash-") || e.path().extension() != ".txt") { continue; }
        Report r;
        r.path = Utf8FromPath(e.path());
        std::filesystem::path dmp = e.path();
        dmp.replace_extension(".dmp");
        if (std::filesystem::exists(dmp, ec)) { r.dump = Utf8FromPath(dmp); }
        if (FILE* f = OpenFileUtf8(r.path, "rb")) {
            char line[256] = {};
            if (std::fgets(line, sizeof line, f)) { r.summary = line; while (!r.summary.empty() && (r.summary.back() == '\n' || r.summary.back() == '\r')) { r.summary.pop_back(); } }
            std::fclose(f);
        }
        out.push_back(std::move(r));
    }
    std::sort(out.begin(), out.end(), [](const Report& a, const Report& b) { return a.path < b.path; });
#else
    (void)folder;
#endif
    return out;
}

void Dismiss(const Report& report) {
#if !defined(__wasi__)
    std::error_code ec;
    std::filesystem::rename(PathFromUtf8(report.path), PathFromUtf8(report.path + ".seen"), ec);
    if (!report.dump.empty()) { std::filesystem::rename(PathFromUtf8(report.dump), PathFromUtf8(report.dump + ".seen"), ec); }
#else
    (void)report;
#endif
}

std::string WriteTestReport(int signal) {
#if defined(__wasi__)
    (void)signal;
    return {};
#else
    char path[kPath + 32];
    ReportPath(path, sizeof path, (unsigned long long)std::time(nullptr), ".txt");
#if defined(_WIN32)
    const int fd = _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0644);
#else
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
    if (fd < 0) { return {}; }
    void* frames[64];
    int count = 0;
#if defined(MACRO_HAS_BACKTRACE)
    count = backtrace(frames, 64);
#elif defined(_WIN32)
    count = int(CaptureStackBackTrace(0, 62, frames, nullptr));
#endif
    WriteBody(fd, SignalName(signal), 0, frames, count);
#if defined(_WIN32)
    _close(fd);
#else
    ::close(fd);
#endif
    return path;
#endif
}

} // namespace macro::crash
