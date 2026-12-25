#pragma once
// Crash reports: on a fatal signal (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT) or an unhandled Windows exception the
// process writes a report into a folder - what happened, the stack (addresses and symbols where the platform can
// name them), the last log lines - and, on Windows, a minidump beside it. The next start finds it (PendingReports)
// so the game can show "the last session crashed" and offer to send it. The handler only uses calls that are safe
// inside a signal handler (open / write, no allocation), and it runs on its own stack so a stack overflow still
// reports.
//
//   crash::Install(files.NativePath(Uri("logs://")), "MyGame", "1.2.0");   // once, at start
//   logger.AddSink(crash::LogTail());                                       // the last lines go into reports
//   for (auto& r : crash::PendingReports(dir)) { ...show / send...; crash::Dismiss(r); }
#include <memory>
#include <string>
#include <vector>

#include "macro/core/Log.hpp"

namespace macro::crash {

/// Installs the handlers. `folder` must exist (a native path); reports are crash-<time>.txt (+ .dmp on Windows).
/// Calling it again changes the folder / names. False where crash handling is not available (the web).
bool Install(const std::string& folder, const std::string& app, const std::string& version);
/// Removes the handlers (tests; the engine leaves them for the whole run).
void Uninstall();
/// A log sink keeping the last lines (a fixed ring, no allocation when a crash writes it out).
std::unique_ptr<ILogSink> LogTail();

struct Report {
    std::string path;    ///< the .txt
    std::string dump;    ///< the .dmp beside it, or empty
    std::string summary; ///< its first line ("SIGSEGV (segmentation fault) at 0x...")
};
/// Reports left by earlier runs in `folder`, oldest first.
std::vector<Report> PendingReports(const std::string& folder);
/// Marks a report handled: renames it to .seen (kept for the player to attach by hand) so it is not offered again.
void Dismiss(const Report& report);
/// For tests: write a report now as if `signal` had arrived (no crash). Returns the report's path.
std::string WriteTestReport(int signal);

} // namespace macro::crash
