#pragma once
#include <memory>
#include "macro/core/Module.hpp"
#include "macro/platform/IWindow.hpp"
#include "macro/platform/IFileDialogs.hpp"

namespace macro {

class FileDialogService;

/// Owns the window backend; publishes IWindow, IGraphicsContext and IFileDialogs as services; pumps events
/// (and finished file dialogs) at BeginFrame.
class PlatformModule final : public IModule {
public:
    explicit PlatformModule(std::unique_ptr<IWindow> window, WindowDesc desc = {});
    ~PlatformModule() override;
    std::string_view Name() const override { return "Platform"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    void BeginFrame(EngineContext& ctx) override;
    void EndFrame(EngineContext& ctx) override;

private:
    std::unique_ptr<IWindow> m_window;
    std::unique_ptr<FileDialogService> m_dialogs;
    std::unique_ptr<LocalClipboard> m_localClipboard; ///< when the window has no system clipboard
    WindowDesc m_desc;
    Vec2 m_lastSize{};
    Vec2 m_infoSize{-1.0f, -1.0f}; ///< display info last sent to the profiler
    bool m_infoFullscreen = false;
    bool m_pumping = false; ///< a nested frame is running inside a blocked OS call (see IWindow::SetBlockedPump)
    void* m_framePool = nullptr; ///< macOS: the frame's autorelease pool
};

} // namespace macro
