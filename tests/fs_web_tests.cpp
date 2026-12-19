// Web storage tests (tools/web/fs_web_tests.html, headless Chrome in CI): files written through the engine's
// save:// mirror survive a page reload, and removals stay removed. The page (macro_web.js's storage object)
// mirrors every save:// change to IndexedDB (or localStorage with the ?noidb flag) and restores the files into
// this module's mount before calling fs_web_test_run() - the same wiring as apps/web/web_main.cpp's save://.
//   first load: nothing stored yet -> write a binary file, a Unicode-named file and a canary, remove one file,
//               print FS-WRITE-OK; the page reloads itself
//   second load: the files are restored from storage -> verify all of it, print FS-RELOAD-OK
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>
#include "macro/core/FileSystem.hpp"

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))
#define MACRO_WASM_IMPORT(name) __attribute__((import_module("macro"), import_name(#name)))

extern "C" MACRO_WASM_IMPORT(storage_put) void macro_web_storage_put(const char* key, int keyLength, const void* data, int size, int removed);

namespace {

macro::VirtualFileSystem g_vfs; // (constructed on first use: static init order with malloc'd memory is fine here)

macro::VirtualFileSystem& Vfs() {
    static bool init = false;
    if (!init) {
        init = true;
        g_vfs.Mount("save", std::make_unique<macro::MemoryMount>(macro::FileVisibility::Internal,
            [](std::string_view path, const std::byte* data, std::size_t size, bool removed) {
                const std::string key = "save://" + std::string(path);
                macro_web_storage_put(key.c_str(), static_cast<int>(key.size()), data, static_cast<int>(size), removed ? 1 : 0);
            }));
    }
    return g_vfs;
}

std::vector<std::byte> Pattern(std::size_t size) {
    std::vector<std::byte> data(size);
    for (std::size_t i = 0; i < size; i += 4096) { data[i] = std::byte(i & 0xff); }
    return data;
}

} // namespace

extern "C" MACRO_WASM_EXPORT(macro_web_alloc) void* macro_web_alloc(int size) { return size > 0 ? std::malloc(static_cast<std::size_t>(size)) : nullptr; }
extern "C" MACRO_WASM_EXPORT(macro_web_free) void macro_web_free(void* p) { std::free(p); }
extern "C" MACRO_WASM_EXPORT(macro_web_restore_file) void macro_web_restore_file(const char* uri, int uriLength, const void* data, int size) {
    // The page hands back the files it loaded from IndexedDB / localStorage (key "save://<path>").
    const std::string_view key(uri, static_cast<std::size_t>(uriLength));
    if (!key.starts_with("save://")) { return; }
    Vfs().Write(macro::Uri(key), data, size > 0 ? static_cast<std::size_t>(size) : std::size_t(0));
}

extern "C" MACRO_WASM_EXPORT(fs_web_test_run) int fs_web_test_run() {
    macro::VirtualFileSystem& vfs = Vfs();
    const std::vector<std::byte> binary = Pattern(1u << 20);
    const char* unicodeName = "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xf0\x9f\x99\x82.txt"; // "日本語 🙂.txt"
    if (vfs.Exists(macro::Uri("save://fs-canary.txt"))) { // second load: everything came back from storage
        const auto read = vfs.ReadBytes(macro::Uri("save://fs-binary.bin"));
        const bool binaryOk = read.has_value() && *read == binary;
        const bool unicodeOk = vfs.ReadText(macro::Uri(std::string("save://") + unicodeName)).value_or("") == unicodeName; // the content was written as the name: both must round-trip
        const bool removedOk = !vfs.Exists(macro::Uri("save://fs-removed.txt"));
        const bool canaryOk = vfs.ReadText(macro::Uri("save://fs-canary.txt")).value_or("") == "kept";
        std::printf("verify: binary %d, unicode %d, removal %d, canary %d\n", binaryOk, unicodeOk, removedOk, canaryOk);
        if (binaryOk && unicodeOk && removedOk && canaryOk) { std::printf("FS-RELOAD-OK\nFS TESTS PASSED\n"); return 0; }
        std::printf("FS TESTS FAILED\n");
        return 1;
    }
    // first load: nothing stored yet - write through save:// (mirrored to IndexedDB / localStorage by the page)
    const bool binaryOk = vfs.Write(macro::Uri("save://fs-binary.bin"), binary.data(), binary.size());
    const bool unicodeOk = vfs.WriteText(macro::Uri(std::string("save://") + unicodeName), unicodeName);
    const bool removedOk = vfs.WriteText(macro::Uri("save://fs-removed.txt"), "gone soon") && vfs.Remove(macro::Uri("save://fs-removed.txt"));
    const bool canaryOk = vfs.WriteText(macro::Uri("save://fs-canary.txt"), "kept");
    std::printf("write: binary %d, unicode %d, removal %d, canary %d\n", binaryOk, unicodeOk, removedOk, canaryOk);
    if (binaryOk && unicodeOk && removedOk && canaryOk) { std::printf("FS-WRITE-OK\n"); return 0; }
    std::printf("FS TESTS FAILED\n");
    return 1;
}
