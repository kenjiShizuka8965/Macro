// Web file dialogs. Open: a hidden <input type=file> (the page reads the chosen files and hands the bytes back
// through macro_web_picked_file / macro_web_picked_done). Browsers only open pickers shortly after a user
// gesture (a key or click), which is when games open them anyway. Save: browsers cannot choose a folder without
// the Chromium-only File System Access API, so the name is returned at once and writing exports://<name>
// downloads the file.
#include <cstdint>
#include <map>
#include <string>
#include "macro/platform/IFileDialogs.hpp"

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))
__attribute__((import_module("macro"), import_name("file_open"))) void macro_web_file_open(int request, const char* accept, int acceptLength, int multiple);

namespace macro {

namespace {

struct Pending {
    std::function<void(std::vector<ChosenFile>)> done;
    std::vector<ChosenFile> files;
};
std::map<int, Pending> g_pending;
int g_nextRequest = 1;

class WebFileDialogs final : public IFileDialogBackend {
public:
    ~WebFileDialogs() override { g_pending.clear(); } // late answers from the page are dropped
    bool Available() const override { return true; }

    void Open(const OpenFileOptions& o, std::function<void(std::vector<ChosenFile>)> done) override {
        std::string accept; // ".png,.jpg"
        for (const FileFilter& f : o.filters) {
            for (const std::string& e : f.extensions) { accept += (accept.empty() ? "." : ",.") + e; }
        }
        const int id = g_nextRequest++;
        g_pending[id] = Pending{std::move(done), {}};
        macro_web_file_open(id, accept.c_str(), static_cast<int>(accept.size()), o.multiple ? 1 : 0);
    }

    void Save(const SaveFileOptions& o, std::function<void(std::optional<ChosenFile>)> done) override {
        done(ChosenFile{o.suggestedName.empty() ? std::string("download") : o.suggestedName, {}, {}});
    }
};

} // namespace

std::unique_ptr<IFileDialogBackend> CreateDefaultFileDialogBackend() { return std::make_unique<WebFileDialogs>(); }

} // namespace macro

MACRO_WASM_EXPORT(macro_web_picked_file) void macro_web_picked_file(int request, const char* name, int nameLength, const void* data, int size) {
    auto it = macro::g_pending.find(request);
    if (it == macro::g_pending.end() || !name || nameLength <= 0 || size < 0 || (size > 0 && !data)) { return; }
    const auto* bytes = static_cast<const std::byte*>(data);
    it->second.files.push_back({std::string(name, static_cast<std::size_t>(nameLength)), {}, macro::ByteBuffer(bytes, bytes + size)});
}

/// The page calls this once per request, also when the person cancelled (then without files).
MACRO_WASM_EXPORT(macro_web_picked_done) void macro_web_picked_done(int request) {
    auto it = macro::g_pending.find(request);
    if (it == macro::g_pending.end()) { return; }
    macro::Pending p = std::move(it->second);
    macro::g_pending.erase(it);
    if (p.done) { p.done(std::move(p.files)); }
}
