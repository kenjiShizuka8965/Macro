#include "macro/ui/PauseMenu.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/UiModule.hpp"

namespace macro::ui {
namespace {

constexpr const char* kPauseHtml = R"(<style>
  root    { justify-content: center; align-items: center; background: #000000a0 }
  .panel  { width: 560px; padding: 40px; gap: 18px; background: #1c2a38; border: 3px solid #3d5a73; border-radius: 24px; align-items: stretch }
  h1      { color: #ffd166; text-align: center }
  button  { background: #2e4a62; color: white; border: 3px solid #2e4a62; border-radius: 12px; font-size: 30px }
  button:hover  { background: #3d6283 }
  button:focus  { border: 3px solid #ffd166 }
  button:active { background: #ffd166; color: #101820 }
  .quit   { background: #6b2b2b; border-color: #6b2b2b }
</style>
<div class="panel">
  <h1>Paused</h1>
  <button action="resume">Resume</button>
  <button action="settings">Settings</button>
  <button action="controls">Controls</button>
  <button class="quit" action="quit">Quit</button>
</div>)";

} // namespace

bool PauseMenu::Install(EngineContext& ctx) {
    m_ctx = ctx;
    m_screens = ctx.services->Get<UiScreens>();
    if (!m_screens) { return false; }
    if (IInput* input = ctx.services->Get<IInput>()) {
        using B = InputBinding;
        input->DefineAction({"Pause.Menu", ActionType::Button, {B::FromKey(Key::Escape), B::FromGamepadButton(GamepadButton::Start)}, 0.0f, 1.0f});
    }
    ctx.events->Subscribe<UiActionEvent>([this](const UiActionEvent& e) {
        if (e.screen == "pause") {
            if (e.action == "resume" || e.action == "back") { m_pending = "close"; } // the close logs "[Pause] resume" (TAS asserts on it)
            if (e.action == "settings" || e.action == "controls") { m_pending = e.action; }
            if (e.action == "quit") {
                if (m_ctx.log) { m_ctx.log->Info("Pause", "quit"); } // TAS scripts assert on this
                m_ctx.events->Publish(QuitRequestedEvent{});
            }
        } else if ((e.screen == "settings" || e.screen == "controls") && e.action == "back") {
            m_pending = "back:" + std::string(e.screen);
        }
    }, ctx.owner);
    ctx.scheduler->Add("PauseMenu", Phase::Update, [this](World&, const FrameTime&) {
        IInput* input = m_ctx.services->Get<IInput>();
        if (!m_open && input && input->Action(NameId{Fnv1a64("Pause.Menu")}).pressed) { Open(); }
        const std::string todo = std::exchange(m_pending, {});
        if (todo == "close") { Close(); }
        if (todo.starts_with("back:")) { m_screens->Close(todo.substr(5)); }
        if (todo == "settings" && m_ctx.settings) {
            Document& doc = m_screens->Open("settings", 101);
            doc.AddStyleSheet(kDefaultSettingsCss);
            BuildSettingsScreen(doc, *m_ctx.settings, {}, 0, m_ctx.localisation);
            doc.FocusNext();
        }
        if (todo == "controls" && input) {
            Document& doc = m_screens->Open("controls", 101);
            doc.AddStyleSheet(kDefaultSettingsCss);
            BuildControlsScreen(doc, *input, {"Ui.", "Pause."}, 0, m_ctx.localisation);
            doc.FocusNext();
        }
    }, ctx.owner);
    return true;
}

void PauseMenu::Open() {
    Document& doc = m_screens->Open("pause", 100);
    LoadHtml(doc, kPauseHtml);
    doc.FocusNext();
    m_open = true;
    if (m_ctx.log) { m_ctx.log->Info("Pause", "open"); } // TAS scripts assert on this
}

void PauseMenu::Close() {
    if (m_open && m_ctx.log) { m_ctx.log->Info("Pause", "resume"); } // TAS scripts assert on this
    m_screens->Close("settings"), m_screens->Close("controls"), m_screens->Close("pause");
    m_open = false;
}

} // namespace macro::ui
