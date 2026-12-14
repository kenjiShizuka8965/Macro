#pragma once
// A window as plain OS handles: how the platform module hands a window to a renderer without either side depending
// on the other (or on a windowing library).
#include <cstdint>

namespace macro {

struct NativeWindow {
    enum class System : std::uint8_t { None, X11, Wayland, Win32, Cocoa, Web, Terminal }; ///< Web: the canvas given to MacroWebGpu.init; Terminal: only blitRgba8
    System system = System::None;
    void* display = nullptr;   ///< X11: Display*, Wayland: wl_display*, Win32: HINSTANCE (may be null), Cocoa: unused
    void* window = nullptr;    ///< X11: Window (the XID, cast), Wayland: wl_surface*, Win32: HWND, Cocoa: NSView*
    std::uint32_t width = 0, height = 0; ///< in pixels
    /// For CPU renderers: copies an image to the window. RGBA8, sRGB-encoded, top row first, width x height pixels
    /// (normally the window's size). Null where the window cannot show CPU pixels.
    void (*blitRgba8)(void* user, const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height) = nullptr;
    void* blitUser = nullptr;
    /// blitRgba8 takes B,G,R,A byte order instead: the window's own layout (X11, Win32, Wayland), so it copies without a
    /// per-pixel swizzle.
    bool blitBgra = false;
};

} // namespace macro
