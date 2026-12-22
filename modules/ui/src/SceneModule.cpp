#include "macro/ui/SceneModule.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/ui/UiModule.hpp"

namespace macro::ui {

bool SceneModule::Initialize(EngineContext& ctx) {
    for (const std::string& file : m_config.scripts) {
        const auto text = ctx.files ? ctx.files->ReadText(Uri(file)) : std::nullopt;
        if (!text) { ctx.log->Error("Scene", "cannot read script '{}'", file); return false; }
        if (!m_runner.Load(*text, file)) {
            for (const std::string& e : m_runner.Errors()) { ctx.log->Error("Scene", "{}", e); }
            return false;
        }
    }
    ctx.events->Subscribe<UiActionEvent>([this](const UiActionEvent& e) {
        if (m_player && e.screen == m_config.screen) { m_player->HandleAction(e.action); }
    }, ctx.owner);
    ctx.events->Subscribe<UiTimelineEvent>([this](const UiTimelineEvent& e) {
        if (m_player && e.screen == m_config.screen && e.event) { m_player->Notify(*e.event); }
    }, ctx.owner);
    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Scene.Update", Phase::Update, [this, moduleCtx](World&, const FrameTime& t) mutable {
        UiScreens* screens = moduleCtx.services->Get<UiScreens>();
        if (!screens) { return; }
        if (!m_started) { // the stage opens on the first frame (the UI module is ready by then)
            m_started = true;
            if (!screens->LoadFile(m_config.screen, Uri(m_config.page), m_config.order)) { return; }
            Document* stage = screens->Find(m_config.screen);
            m_player = std::make_unique<ScenePlayer>(m_runner, *stage);
            m_player->onCommand = [events = moduleCtx.events](const DialogueEvent& e) {
                events->Publish(SceneCommandEvent{&e});
                return true; // (the game's: whether it acted on it is its business)
            };
            if (!m_player->Start(m_config.start)) { moduleCtx.log->Error("Scene", "no node '{}' in the script", m_config.start); }
        }
        if (!m_player) { return; }
        m_player->Update(t.deltaTime);
        for (std::size_t k = m_logged; k < m_player->Unhandled().size(); ++k) { moduleCtx.log->Warn("Scene", "{}", m_player->Unhandled()[k]); }
        m_logged = m_player->Unhandled().size();
        if (!m_player->Running() && !m_ended) {
            m_ended = true;
            moduleCtx.events->Publish(SceneEndedEvent{m_config.screen});
        }
    }, ctx.owner);
    return true;
}

void SceneModule::Shutdown(EngineContext& ctx) {
    (void)ctx;
    m_player.reset();
}

} // namespace macro::ui
