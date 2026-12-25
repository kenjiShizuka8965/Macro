#pragma once
#include "macro/core/media/IMediaCodecs.hpp"
// UiModule: screens (ui::Document) on top of the game, laid out and drawn every frame, driven by mouse, keyboard
// and gamepad. Activating a focusable node publishes UiActionEvent; the game decides what "start" means.
//
//   auto* screens = ctx.services->Get<ui::UiScreens>();
//   screens->LoadFile("title", Uri("game://ui/title.html"));     // or Open("title") and build in code
//   ctx.events->Subscribe<ui::UiActionEvent>([](const ui::UiActionEvent& e) { if (e.action == "start") ... });
//
// Input goes to the top screen only (highest order). Keys: Tab / Shift+Tab, arrows / WASD / D-pad move the focus,
// Enter / Space / A activate, Escape / B send "back". The mouse hovers, presses and clicks.
// Nodes bound to a setting (setting="audio.music") show its value; left/right step it, activate/click cycles it.
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "macro/core/FileSystem.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/render/Font.hpp"
#include "macro/core/render/Texture.hpp"
#include "macro/ui/Ui.hpp"

namespace macro {
class IInput;
class Localisation;
} // namespace macro

namespace macro::ui {

struct UiActionEvent {
    std::string_view screen;
    std::string_view action; ///< the node's action, or "back" (a field's action - or "submit" - on Enter)
};

/// A timed / media element of a screen began, ended, finished playing or failed (Document::TimelineEvent): scene
/// scripts wait on these ("wait intro" = until intro's "end" / "ended").
struct UiTimelineEvent {
    std::string_view screen;
    const Document::TimelineEvent* event = nullptr;
};

/// A field (<input>, <textarea>) changed: typing, deleting, cutting, pasting, undo.
struct UiTextChangedEvent {
    std::string_view screen;
    std::string_view id;    ///< the field's id attribute ("" if none)
    std::string_view value;
};

class UiScreens {
public:
    /// A new, empty screen (replaces one with the same name). Higher `order` draws on top and gets the input.
    Document& Open(std::string name, int order = 0);
    /// Open + LoadHtml from a file; false (and a log line) if it cannot be read or parsed.
    bool LoadFile(std::string name, const Uri& uri, int order = 0);
    void Close(std::string_view name);
    Document* Find(std::string_view name);
    /// Canvas size the CSS px refer to (default 1920x1080, the renderer's reference resolution).
    Vec2 reference{1920, 1080};
    /// Web-page sizing: the CSS px follow the window (one px = `uiScale` window units, i.e. CSS / point pixels)
    /// instead of a fixed 1920x1080 canvas letterboxed into it - for apps that are mostly a page (chat, tools,
    /// launchers) and whose CSS flows to the width, phones included. Sets the renderer's reference resolution.
    bool matchWindow = false;
    float uiScale = 1.0f;
    /// Font for every screen (null = the debug font).
    const Font* font = nullptr;

private:
    friend class UiModule;
    struct Screen {
        std::string name;
        int order = 0;
        std::unique_ptr<Document> doc;
    };
    std::vector<Screen> m_screens;
    VirtualFileSystem* m_files = nullptr;
    Logger* m_log = nullptr;
};

class UiModule final : public IModule {
public:
    std::string_view Name() const override { return "UI"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    UiScreens& Screens() noexcept { return m_screens; }

private:
    void HandleInput(EngineContext& ctx);
    /// Steps a bound setting: +1 / -1 step (numbers clamp, choices and toggles wrap).
    void StepSetting(const std::string& key, int direction, bool wrap);
    /// Rebinding: activate a node's `binding` (start listening, or reset); finish a capture when the input has one.
    void ActivateBinding(IInput& input, Document& doc, NodeId node);
    void SyncReference(EngineContext& ctx); ///< UiScreens::matchWindow: the CSS px follow the window
    void UpdateCapture(IInput& input, const Localisation* loc);
    std::string m_capturing;       ///< "Action#slot" being listened for ("" = none)
    std::string m_bindingNote;     ///< shown in #controls-note
    bool m_waitRelease = false;    ///< after a capture: ignore UI input until the keys / buttons are released
    std::unordered_map<std::string, AssetHandle<Texture>> m_images; ///< <img src> URIs loaded so far
    std::unordered_map<std::string, AssetHandle<Font>> m_fonts;     ///< @font-face src URIs loaded so far
    /// A background decode (the job system): the file's bytes in, the frames out, `done` set last.
    struct AnimationDecode { ByteBuffer bytes; const IMediaCodecs* codecs = nullptr; std::optional<ImageAnimation> result; std::atomic<bool> done{false}; };
    struct AnimatedImage {
        ImageAnimation anim; TextureId id{}; std::size_t shown = SIZE_MAX; double start = -1; bool animated = false;
        std::unique_ptr<AnimationDecode> decode; JobHandle job{}; ///< while decoding (the still picture shows meanwhile)
        std::unique_ptr<IMediaCodecs::AsyncImageDecode> async;     ///< (or: the browser decoding it)
    };
    std::unordered_map<std::string, AnimatedImage> m_animated; ///< <img src> GIF / APNG / WebP: decoded frames, played into a texture
    struct QrImage { TextureId id{}; int size = 0; };
    std::unordered_map<std::string, QrImage> m_qr; ///< <img src="qr:TEXT">: QR codes drawn into textures
    IRenderer2D* m_qrRenderer = nullptr;           ///< (that made m_qr's textures)
    IRenderer2D* m_animRenderer = nullptr;         ///< (that made m_animated's textures)
    bool PlayAnimated(ui::Node& n, EngineContext& ctx, IRenderer2D* r);
    AssetHandle<Font> m_defaultFont; ///< engine://fonts/NotoSans-Regular.ttf when present
    AssetManager* m_assets = nullptr;
    const Font* ScreenFont() const {
        if (m_screens.font) { return m_screens.font; }
        const Font* f = m_defaultFont.IsValid() && m_assets ? m_assets->Get(m_defaultFont) : nullptr;
        return f && !f->isFallback ? f : nullptr;
    }
    Settings* m_settings = nullptr;
    UiScreens m_screens;
    bool m_mouseWasDown = false;
    Vec2 m_lastPointer{-1, -1};
    // Text fields: raw key presses (with repeats), typed characters and pastes since the last frame.
    std::vector<KeyEvent> m_keys;
    std::vector<char32_t> m_typed;
    std::vector<std::string> m_pastes;
    double m_lastClickTime = -1;
    bool m_padUp = false, m_padDown = false, m_padLeft = false, m_padRight = false; ///< D-pad edges while a field has the focus
    Vec2 m_lastClickPos{};
};

} // namespace macro::ui
