#pragma once
// Minimal cross-platform shared-library loader (LoadLibrary / dlopen). Not available on Web,
// where games are linked statically.
#include <string>
#include <string_view>

namespace macro {

class DynamicLibrary {
public:
    DynamicLibrary() = default;
    ~DynamicLibrary() { Close(); }
    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;
    DynamicLibrary(DynamicLibrary&& o) noexcept : m_handle(o.m_handle) { o.m_handle = nullptr; }
    DynamicLibrary& operator=(DynamicLibrary&& o) noexcept {
        if (this != &o) { Close(); m_handle = o.m_handle; o.m_handle = nullptr; }
        return *this;
    }

    bool Open(const std::string& nativePath);
    void Close();
    bool IsOpen() const noexcept { return m_handle != nullptr; }
    void* Symbol(const char* name) const;
    const std::string& LastError() const noexcept { return m_error; }

    /// "turbo_racers" -> "turbo_racers.dll" / "libturbo_racers.so" / "libturbo_racers.dylib"
    static std::string PlatformFileName(std::string_view baseName);
    static bool IsSupported() noexcept;

private:
    void* m_handle = nullptr;
    std::string m_error;
};

} // namespace macro
