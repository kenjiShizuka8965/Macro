#pragma once

namespace macro {

/// Base for classes that own a resource (a window, GPU objects, an audio engine, a physics world...).
/// Copying such an object would make two owners release the same handle, so it is forbidden at the
/// interface level: implementations are held by std::unique_ptr and destroyed exactly once (RAII).
class NonCopyable {
protected:
    NonCopyable() = default;
    ~NonCopyable() = default;

public:
    NonCopyable(const NonCopyable&) = delete;
    NonCopyable& operator=(const NonCopyable&) = delete;
};

} // namespace macro
