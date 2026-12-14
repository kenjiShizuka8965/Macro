#pragma once
// Letting the person choose files: open / save dialogs, provided by the platform module as a service.
//
//   auto* dialogs = ctx.services->Get<IFileDialogs>();
//   dialogs->Save({.title = "Export replay", .suggestedName = "race.json", .filters = {{"Replay", {"json"}}}},
//                 [&files](std::optional<Uri> where) { if (where) files.WriteText(*where, json); });
//
// Results are URIs, never OS paths: a chosen file is mounted as picked://<n>/<name> (read-only when opened,
// writable when chosen for saving). On the Web, "open" uses the browser's file picker and copies the bytes into
// memory; "save" cannot choose a folder, so it returns exports://<name> and writing it starts a download.
// Callbacks always run on the main thread at the start of a frame (dialogs are asynchronous on the Web), and
// receive nullopt / an empty list when the person cancels or no dialog is available (headless, no zenity).
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "macro/core/FileSystem.hpp"

namespace macro {

struct FileFilter {
    std::string name;                    ///< "PNG image"
    std::vector<std::string> extensions; ///< {"png"} - without dots
};

struct OpenFileOptions {
    std::string title = "Open";
    std::vector<FileFilter> filters;     ///< empty = any file
    bool multiple = false;
};

struct SaveFileOptions {
    std::string title = "Save";
    std::string suggestedName;           ///< "screenshot.png"
    std::vector<FileFilter> filters;
};

class IFileDialogs {
public:
    virtual ~IFileDialogs() = default;
    /// False where no dialog can be shown (headless, Linux without zenity/kdialog): callbacks get "cancelled".
    virtual bool Available() const = 0;
    virtual void Open(const OpenFileOptions& options, std::function<void(std::vector<Uri>)> done) = 0;
    virtual void Save(const SaveFileOptions& options, std::function<void(std::optional<Uri>)> done) = 0;
};

// ---- backend side (one per OS; the module wraps it into IFileDialogs) ----------------------

/// A file chosen in a native dialog: a native path on desktops, the bytes themselves on the Web.
struct ChosenFile {
    std::string name;
    std::string nativePath;
    ByteBuffer data;
};

class IFileDialogBackend {
public:
    virtual ~IFileDialogBackend() = default;
    virtual bool Available() const = 0;
    /// May call `done` immediately (blocking native dialogs) or later (the Web); the module queues it either way.
    virtual void Open(const OpenFileOptions& options, std::function<void(std::vector<ChosenFile>)> done) = 0;
    /// Desktop: the chosen native path. Web: only `name` is set (the file becomes a download when written).
    virtual void Save(const SaveFileOptions& options, std::function<void(std::optional<ChosenFile>)> done) = 0;
};

/// Win32 IFileDialog, macOS NSOpenPanel/NSSavePanel, Linux zenity/kdialog, Web <input type=file>.
std::unique_ptr<IFileDialogBackend> CreateDefaultFileDialogBackend();

} // namespace macro
