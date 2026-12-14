// Windows file dialogs: the Common Item Dialog (IFileOpenDialog / IFileSaveDialog, Vista+), the modern
// Explorer-style dialog that also supports long and non-ASCII paths. Blocking while open.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <string>
#include <vector>
#include "macro/platform/IFileDialogs.hpp"

namespace macro {

namespace {

std::wstring Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(n > 0 ? static_cast<std::size_t>(n - 1) : 0u, L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n); }
    return out;
}

std::string Utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? static_cast<std::size_t>(n - 1) : 0u, '\0');
    if (n > 1) { WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr); }
    return out;
}

std::string BaseName(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

/// Releases a COM pointer at scope exit.
template <typename T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) { p->Release(); } }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
};

struct Filters { // keeps the wide strings alive while the dialog uses the spec array
    std::vector<std::wstring> names, specs;
    std::vector<COMDLG_FILTERSPEC> items;
    explicit Filters(const std::vector<FileFilter>& filters) {
        for (const FileFilter& f : filters) {
            std::string spec;
            for (const std::string& e : f.extensions) { spec += (spec.empty() ? "*." : ";*.") + e; }
            names.push_back(Wide(f.name)), specs.push_back(Wide(spec));
        }
        for (std::size_t i = 0; i < names.size(); ++i) { items.push_back({names[i].c_str(), specs[i].c_str()}); }
    }
};

std::string ItemPath(IShellItem* item) {
    PWSTR path = nullptr;
    std::string out;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { out = Utf8(path); }
    CoTaskMemFree(path);
    return out;
}

class Win32FileDialogs final : public IFileDialogBackend {
public:
    Win32FileDialogs() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        m_uninit = SUCCEEDED(hr); // RPC_E_CHANGED_MODE: someone else initialised COM differently - still usable
    }
    ~Win32FileDialogs() override { if (m_uninit) { CoUninitialize(); } }
    bool Available() const override { return true; }

    void Open(const OpenFileOptions& o, std::function<void(std::vector<ChosenFile>)> done) override {
        std::vector<ChosenFile> chosen;
        Com<IFileOpenDialog> dlg;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            Filters filters(o.filters);
            if (!filters.items.empty()) { dlg->SetFileTypes(static_cast<UINT>(filters.items.size()), filters.items.data()); }
            dlg->SetTitle(Wide(o.title).c_str());
            FILEOPENDIALOGOPTIONS opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (o.multiple ? FOS_ALLOWMULTISELECT : 0));
            Com<IShellItemArray> items;
            if (SUCCEEDED(dlg->Show(GetActiveWindow())) && SUCCEEDED(dlg->GetResults(&items))) {
                DWORD count = 0;
                items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i) {
                    Com<IShellItem> item;
                    if (SUCCEEDED(items->GetItemAt(i, &item))) {
                        if (std::string path = ItemPath(item.p); !path.empty()) { chosen.push_back({BaseName(path), path, {}}); }
                    }
                }
            }
        }
        done(std::move(chosen));
    }

    void Save(const SaveFileOptions& o, std::function<void(std::optional<ChosenFile>)> done) override {
        std::optional<ChosenFile> chosen;
        Com<IFileSaveDialog> dlg;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            Filters filters(o.filters);
            if (!filters.items.empty()) { dlg->SetFileTypes(static_cast<UINT>(filters.items.size()), filters.items.data()); }
            if (!o.filters.empty() && !o.filters[0].extensions.empty()) { dlg->SetDefaultExtension(Wide(o.filters[0].extensions[0]).c_str()); }
            dlg->SetTitle(Wide(o.title).c_str());
            if (!o.suggestedName.empty()) { dlg->SetFileName(Wide(o.suggestedName).c_str()); }
            FILEOPENDIALOGOPTIONS opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);
            Com<IShellItem> item;
            if (SUCCEEDED(dlg->Show(GetActiveWindow())) && SUCCEEDED(dlg->GetResult(&item))) {
                if (std::string path = ItemPath(item.p); !path.empty()) { chosen = ChosenFile{BaseName(path), path, {}}; }
            }
        }
        done(std::move(chosen));
    }

private:
    bool m_uninit = false;
};

} // namespace

std::unique_ptr<IFileDialogBackend> CreateDefaultFileDialogBackend() { return std::make_unique<Win32FileDialogs>(); }

} // namespace macro
