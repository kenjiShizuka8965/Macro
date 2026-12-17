#pragma once
// The Esc menu the demos share: Esc (or gamepad Start) opens Resume / Settings / Controls / Quit over the game; Esc
// again goes back a level. One call after the UI module is registered:
//     m_pause.Install(ctx);            // in your module's Initialize
//     if (m_pause.IsOpen()) { ... }    // skip game input while it is open
#include <string>
#include "macro/core/Module.hpp"

namespace macro::ui {

class UiScreens;

class PauseMenu {
public:
    /// False without the UI module (no menu then; the game still runs).
    bool Install(EngineContext& ctx);
    bool IsOpen() const noexcept { return m_open; }

private:
    void Open(), Close();
    EngineContext m_ctx{};
    UiScreens* m_screens = nullptr;
    bool m_open = false;
    std::string m_pending; ///< what to do this frame (actions arrive mid-dispatch): "settings", "controls", "close", "back:<screen>"
};

/// PauseMenu as a module, for apps that just want the menu: engine.AddModule(std::make_unique<ui::PauseMenuModule>())
/// after the UI module.
class PauseMenuModule final : public IModule {
public:
    std::string_view Name() const override { return "Pause menu"; }
    bool Initialize(EngineContext& ctx) override { m_menu.Install(ctx); return true; }
    void Shutdown(EngineContext&) override {}
    const PauseMenu& Menu() const noexcept { return m_menu; }

private:
    PauseMenu m_menu;
};

} // namespace macro::ui
