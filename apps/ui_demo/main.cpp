// ui_demo: shows an HTML/CSS screen with the UI module and logs the actions it sends.
//   ui_demo                      the built-in example
//   ui_demo --page menu.html     your own page (reloaded when the file changes)
// Engine options work too (--renderer, --size, --profile ...).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include "macro/core/Utf8Path.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/Log.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/models/ModelsModule.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/ui/SceneModule.hpp"

using namespace macro;

namespace {

constexpr const char* kExample = R"(<style>
  root    { justify-content: center; align-items: center; background: #101820 }
  .panel  { width: 720px; padding: 48px; gap: 20px; background: #1c2a38; border: 3px solid #3d5a73; border-radius: 24px; align-items: stretch }
  h1      { color: #ffd166; text-align: center }
  p       { color: #c9d6e2; font-size: 26px; text-align: center }
  .row    { flex-direction: row; gap: 20px }
  button  { flex: 1; background: #2e4a62; color: white; border: 3px solid #2e4a62; border-radius: 12px; font-size: 30px }
  button:hover  { background: #3d6283 }
  button:focus  { border: 3px solid #ffd166 }
  button:active { background: #ffd166; color: #101820 }
  .quit   { background: #6b2b2b; border-color: #6b2b2b }
  input   { font-size: 30px; color: white; border-radius: 10px }
  input:focus { border: 2px solid #ffd166 }
</style>
<div class="panel">
  <h1>MacroEngine UI</h1>
  <p>Flexbox layout, CSS rules with :hover, :focus and :active, mouse, keyboard and gamepad. Tab or the arrows move the focus; Enter activates.</p>
  <input id="name" placeholder="Your name" action="play" maxlength="24">
  <div class="row">
    <button action="play">Play</button>
    <button action="settings">Settings</button>
    <button action="controls">Controls</button>
  </div>
  <button class="quit" action="quit">Quit</button>
</div>)";

std::string ReadFile(const std::string& path) {
    std::string text;
    ReadFileUtf8(path, text); // (UTF-8 names on Windows too)
    return text;
}

/// Loads the page into the "demo" screen; watches the file for changes.
class DemoModule final : public IModule {
public:
    explicit DemoModule(std::string page) : m_page(std::move(page)) {}
    std::string_view Name() const override { return "UI demo"; }
    bool Initialize(EngineContext& ctx) override {
        m_screens = ctx.services->Get<ui::UiScreens>();
        if (!m_screens) { return false; }
        if (IInput* input = ctx.services->Get<IInput>()) { // a few game actions for the Controls screen
            using B = InputBinding;
            input->DefineAction({"Demo.Jump", ActionType::Button, {B::FromKey(Key::J), B::FromGamepadButton(GamepadButton::North)}, 0.0f, 1.0f});
            input->DefineAction({"Demo.Fire", ActionType::Button, {B::FromKey(Key::F), B::FromMouse(MouseButton::Right)}, 0.0f, 1.0f});
            input->DefineAction({"Demo.Crouch", ActionType::Button, {B::FromKey(Key::C)}, 0.0f, 1.0f});
        }
        Load(ctx);
        ctx.events->Subscribe<ui::UiActionEvent>([log = ctx.log, events = ctx.events](const ui::UiActionEvent& e) {
            log->Info("UI demo", "action '{}' from screen '{}'", e.action, e.screen);
            if (e.action == "quit") { events->Publish(QuitRequestedEvent{}); }
        }, ctx.owner);
        ctx.events->Subscribe<ui::UiTextChangedEvent>([log = ctx.log](const ui::UiTextChangedEvent& e) {
            log->Info("UI demo", "field '{}' = '{}'", e.id, e.value);
        }, ctx.owner);
        // "settings" opens the engine's settings screen on top; "back" there closes it (deferred: not mid-dispatch).
        ctx.events->Subscribe<ui::UiActionEvent>([this, settings = ctx.settings](const ui::UiActionEvent& e) {
            if (e.action == "settings" && settings) { m_openSettings = true; }
            if (e.action == "controls") { m_openControls = true; }
            if (e.action == "back" && (e.screen == "settings" || e.screen == "controls")) { m_close = std::string(e.screen); }
        }, ctx.owner);
        EngineContext c = ctx;
        ctx.scheduler->Add("UiDemo.Reload", Phase::Update, [this, c](World&, const FrameTime&) mutable {
            if (m_openSettings) {
                m_openSettings = false;
                ui::Document& doc = m_screens->Open("settings", 1);
                doc.AddStyleSheet(ui::kDefaultSettingsCss);
                ui::BuildSettingsScreen(doc, *c.settings, {}, 0, c.localisation);
                doc.FocusNext();
            }
            if (m_openControls) { // the rebinding screen: every action this app defined (Ui.* hidden)
                m_openControls = false;
                if (IInput* input = c.services->Get<IInput>()) {
                    ui::Document& doc = m_screens->Open("controls", 1);
                    doc.AddStyleSheet(ui::kDefaultSettingsCss);
                    ui::BuildControlsScreen(doc, *input, {"Ui."}, 0, c.localisation);
                    doc.FocusNext();
                }
            }
            if (!m_close.empty()) {
                m_screens->Close(m_close);
                m_close.clear();
            }
            if (ui::Document* d = m_screens->Find("demo")) { // focus + caret tracking for TAS scripts / debugging
                const ui::NodeId f = d->Focused();
                const bool focusChanged = f != m_caretNode;
                if (focusChanged) {
                    m_caretNode = f;
                    if (f != ui::kNoNode) {
                        const ui::Node& n = (*d)[f];
                        c.log->Info("UI demo", "focus '{}'", n.id.empty() ? n.tag : n.id); // the focus order, for TAS scripts
                    }
                }
                const std::size_t caret = f != ui::kNoNode && (*d)[f].edit ? (*d)[f].edit->Caret() : 0;
                if (f != ui::kNoNode && (*d)[f].edit && (focusChanged || caret != m_caret)) {
                    m_caret = caret;
                    const ui::Node& n = (*d)[f];
                    c.log->Info("UI demo", "caret '{}' = {}", n.id.empty() ? n.tag : n.id, caret);
                }
            }
            if (m_page.empty() || ++m_frames % 30 != 0) { return; }
            std::error_code ec;
            const auto stamp = std::filesystem::last_write_time(m_page, ec);
            if (!ec && stamp != m_stamp) { Load(c); }
        }, ctx.owner);
        return true;
    }
    void Shutdown(EngineContext&) override {}

private:
    void Load(EngineContext& ctx) {
        const std::string html = m_page.empty() ? std::string(kExample) : ReadFile(m_page);
        if (!m_page.empty()) {
            std::error_code ec;
            m_stamp = std::filesystem::last_write_time(m_page, ec);
        }
        ui::Document& doc = m_screens->Open("demo");
        const ui::MarkupResult r = ui::LoadHtml(doc, html);
        if (!r.ok) { ctx.log->Warn("UI demo", "{}: {}", m_page.empty() ? "example" : m_page, r.error); }
        else { ctx.log->Info("UI demo", "Loaded {} ({} nodes)", m_page.empty() ? "the example page" : m_page, doc.Size()); }
    }
    std::string m_page;
    ui::UiScreens* m_screens = nullptr;
    ui::NodeId m_caretNode = ui::kNoNode; ///< logs "[UI demo] caret 'id' = N" whenever the focused caret moves
    std::size_t m_caret = 0;
    std::filesystem::file_time_type m_stamp{};
    long long m_frames = 0;
    bool m_openSettings = false, m_openControls = false;
    std::string m_close; ///< screen to close ("settings" / "controls")
};

} // namespace

int main(int argc, char** argv) {
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "UI demo";
    std::string page, scene;
    CommandLine cli("ui_demo", "The UI module's demo and test page: HTML / CSS screens, focus, text fields, settings and key bindings.");
    cli.Option("--page", "FILE.html", "show this page instead of the built-in demo (tests/ui/*.html)", page)
        .Example("", "the demo page: Tab moves focus, Enter activates")
        .Example("--page tests/ui/coverage/interaction.html", "one of the CSS / interaction test pages")
        .Option("--scene", "FILE.yarn", "play this dialogue script on the --page stage (a code-less scene: ScenePlayer.hpp)", scene)
        .Example("--page tests/ui/scene.html --scene tests/ui/scene.yarn", "the scene demo: click or Enter to advance")
        .Example("--terminal", "the same UI drawn in this terminal (software renderer)");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    std::unique_ptr<IWindow> window = config.terminal.empty() ? CreateDefaultWindow() : CreateTerminalWindow(config.terminal);
    if (!window) { std::fprintf(stderr, "ui_demo: --terminal needs a terminal\n"); return 1; }
    engine.AddModule(std::make_unique<PlatformModule>(std::move(window)));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>()); // decodes <img> images
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice())); // <audio>, <video>'s sound
    engine.AddModule(std::make_unique<ModelsModule>()); // <model>, <splat>
    engine.AddModule(std::make_unique<ui::UiModule>());
    if (!scene.empty() && !page.empty()) { // the stage and the script through their own mounts (their relative urls resolve there)
        const std::filesystem::path pagePath = macro::PathFromUtf8(page), scriptPath = macro::PathFromUtf8(scene);
        engine.Context().files->Mount("stage", std::make_unique<DirectoryMount>(macro::Utf8FromPath(pagePath.parent_path().empty() ? "." : pagePath.parent_path())));
        engine.Context().files->Mount("script", std::make_unique<DirectoryMount>(macro::Utf8FromPath(scriptPath.parent_path().empty() ? "." : scriptPath.parent_path())));
        engine.AddModule(std::make_unique<ui::SceneModule>(ui::SceneConfig{"stage://" + macro::Utf8FromPath(pagePath.filename()), {"script://" + macro::Utf8FromPath(scriptPath.filename())}}));
    } else {
        if (!page.empty()) { // stage:// = the page's folder here too (its media: <video src="stage://clip.mp4">)
            const std::filesystem::path pagePath = macro::PathFromUtf8(page);
            engine.Context().files->Mount("stage", std::make_unique<DirectoryMount>(macro::Utf8FromPath(pagePath.parent_path().empty() ? "." : pagePath.parent_path())));
        }
        engine.AddModule(std::make_unique<DemoModule>(page));
    }
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode(); // (a failed TAS script: 1)
}
