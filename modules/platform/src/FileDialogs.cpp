// FileDialogService: turns what a native dialog returns into URIs and delivers callbacks at frame start.
#include "FileDialogs.hpp"
#include <memory>
#include <utility>

namespace macro {

FileDialogService::FileDialogService(std::unique_ptr<IFileDialogBackend> backend, VirtualFileSystem& files)
    : m_backend(std::move(backend)), m_files(files) {
#if defined(__wasm__)
    auto picked = std::make_unique<MemoryMount>();
    m_memoryPicked = picked.get();
#else
    auto picked = std::make_unique<PickedFileMount>();
    m_nativePicked = picked.get();
#endif
    m_files.Mount("picked", std::move(picked));
}

FileDialogService::~FileDialogService() { m_files.Unmount("picked"); }

bool FileDialogService::Available() const { return m_backend && m_backend->Available(); }

Uri FileDialogService::Register(ChosenFile& file, bool writable) {
    if (m_nativePicked && !file.nativePath.empty()) { return m_nativePicked->Add(std::move(file.nativePath), writable); }
    if (m_memoryPicked) {
        const auto safe = Uri::NormalizePath(file.name);
        const std::string path = std::to_string(m_next++) + "/" + (safe && !safe->empty() ? *safe : std::string("file"));
        m_memoryPicked->Restore(path, file.data);
        return Uri("picked://" + path);
    }
    return {};
}

void FileDialogService::Open(const OpenFileOptions& options, std::function<void(std::vector<Uri>)> done) {
    if (!Available()) {
        m_ready.push_back([done = std::move(done)] { done({}); });
        return;
    }
    m_backend->Open(options, [this, done = std::move(done)](std::vector<ChosenFile> chosen) mutable {
        std::vector<Uri> uris;
        for (ChosenFile& f : chosen) {
            if (Uri u = Register(f, false); u.IsValid()) { uris.push_back(std::move(u)); }
        }
        m_ready.push_back([done = std::move(done), uris = std::move(uris)]() mutable { done(std::move(uris)); });
    });
}

void FileDialogService::Save(const SaveFileOptions& options, std::function<void(std::optional<Uri>)> done) {
    if (!Available()) {
        m_ready.push_back([done = std::move(done)] { done(std::nullopt); });
        return;
    }
    m_backend->Save(options, [this, done = std::move(done)](std::optional<ChosenFile> chosen) mutable {
        std::optional<Uri> uri;
        if (chosen && !chosen->nativePath.empty()) {
            uri = Register(*chosen, true);
        } else if (chosen) { // the Web: no folder to choose; writing exports://<name> downloads the file
            const auto safe = Uri::NormalizePath(chosen->name);
            uri = Uri("exports://" + (safe && !safe->empty() ? *safe : std::string("download")));
        }
        m_ready.push_back([done = std::move(done), uri = std::move(uri)]() mutable { done(std::move(uri)); });
    });
}

void FileDialogService::Pump() {
    // Callbacks may open another dialog: swap first so new requests land in the next frame.
    std::vector<std::function<void()>> ready;
    ready.swap(m_ready);
    for (auto& f : ready) { f(); }
}

// ---- no dialogs (headless, unknown platforms) ----------------------------------------------

namespace {
class NullFileDialogBackend final : public IFileDialogBackend {
public:
    bool Available() const override { return false; }
    void Open(const OpenFileOptions&, std::function<void(std::vector<ChosenFile>)> done) override { done({}); }
    void Save(const SaveFileOptions&, std::function<void(std::optional<ChosenFile>)> done) override { done(std::nullopt); }
};
} // namespace

std::unique_ptr<IFileDialogBackend> CreateNullFileDialogBackend() { return std::make_unique<NullFileDialogBackend>(); }

} // namespace macro
