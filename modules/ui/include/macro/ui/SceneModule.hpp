#pragma once
// A whole scene from two files: an HTML stage and a Yarn script (ScenePlayer.hpp), no game code.
//
//   engine.AddModule(std::make_unique<ui::UiModule>());
//   engine.AddModule(std::make_unique<ui::SceneModule>(ui::SceneConfig{"game://scenes/park.html", {"game://scenes/park.yarn"}}));
//
// The stage opens as a UI screen; clicks / Enter on the say box advance, the option buttons choose, and the script's
// commands play the page. Commands the stage does not know are published as SceneCommandEvent for the game.
#include <memory>
#include <string>
#include <vector>
#include "macro/core/Dialogue.hpp"
#include "macro/core/Module.hpp"
#include "macro/ui/ScenePlayer.hpp"

namespace macro::ui {

struct SceneConfig {
    std::string page;                 ///< the stage (HTML)
    std::vector<std::string> scripts; ///< Yarn files (nodes from all of them)
    std::string start = "Start";      ///< the node to begin at
    std::string screen = "scene";     ///< the UI screen's name
    int order = 10;                   ///< above menus at 0, below a pause menu
};

/// A script command the stage did not handle (the game's own: <<launch rockets>>).
struct SceneCommandEvent {
    const DialogueEvent* command = nullptr;
};

/// The scene finished (the script reached its end).
struct SceneEndedEvent {
    std::string_view screen;
};

class SceneModule final : public IModule {
public:
    explicit SceneModule(SceneConfig config) : m_config(std::move(config)) {}
    std::string_view Name() const override { return "Scene"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    DialogueRunner& Runner() noexcept { return m_runner; }
    ScenePlayer* Player() noexcept { return m_player.get(); }

private:
    SceneConfig m_config;
    DialogueRunner m_runner;
    std::unique_ptr<ScenePlayer> m_player;
    bool m_started = false, m_ended = false;
    std::size_t m_logged = 0;
};

} // namespace macro::ui
