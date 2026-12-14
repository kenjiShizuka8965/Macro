#pragma once
// Private to the platform module.
#include <functional>
#include <memory>
#include <vector>
#include "macro/platform/IFileDialogs.hpp"

namespace macro {

class FileDialogService final : public IFileDialogs {
public:
    FileDialogService(std::unique_ptr<IFileDialogBackend> backend, VirtualFileSystem& files);
    ~FileDialogService() override;
    FileDialogService(const FileDialogService&) = delete;
    FileDialogService& operator=(const FileDialogService&) = delete;

    bool Available() const override;
    void Open(const OpenFileOptions& options, std::function<void(std::vector<Uri>)> done) override;
    void Save(const SaveFileOptions& options, std::function<void(std::optional<Uri>)> done) override;
    /// Runs the callbacks of finished dialogs (PlatformModule::BeginFrame).
    void Pump();

private:
    Uri Register(ChosenFile& file, bool writable);

    std::unique_ptr<IFileDialogBackend> m_backend;
    VirtualFileSystem& m_files;
    PickedFileMount* m_nativePicked = nullptr; ///< desktops: picked:// maps to native files
    MemoryMount* m_memoryPicked = nullptr;     ///< the Web: picked:// holds the bytes
    std::uint32_t m_next = 1;
    std::vector<std::function<void()>> m_ready;
};

std::unique_ptr<IFileDialogBackend> CreateNullFileDialogBackend();

} // namespace macro
