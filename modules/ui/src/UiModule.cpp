#include "macro/ui/UiModule.hpp"
#include "macro/core/QrCode.hpp"
#include "macro/core/Strings.hpp"
#include <cstdlib>

#include <algorithm>
#include <cmath>
#include "macro/core/Clipboard.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/ui/Markup.hpp"

namespace macro::ui {

Document& UiScreens::Open(std::string name, int order) {
    Close(name);
    auto doc = std::make_unique<Document>();
    Document& result = *doc;
    m_screens.push_back({std::move(name), order, std::move(doc)});
    std::stable_sort(m_screens.begin(), m_screens.end(), [](const Screen& a, const Screen& b) { return a.order < b.order; });
    return result;
}

bool UiScreens::LoadFile(std::string name, const Uri& uri, int order) {
    const auto text = m_files ? m_files->ReadText(uri) : std::nullopt;
    if (!text) {
        if (m_log) { m_log->Warn("UI", "Cannot read '{}'", uri.ToString()); }
        return false;
    }
    Document& doc = Open(name, order);
    doc.SetStyleSheetLoader([files = m_files](const std::string& url) { return files->ReadText(Uri(url)); }, uri.ToString()); // (@import, <link>)
    const MarkupResult r = LoadHtml(doc, *text);
    if (!r.ok && m_log) { m_log->Warn("UI", "{}: {}", uri.ToString(), r.error); }
    return r.ok;
}

void UiScreens::Close(std::string_view name) {
    std::erase_if(m_screens, [&](const Screen& s) { return s.name == name; });
}

Document* UiScreens::Find(std::string_view name) {
    for (Screen& s : m_screens) {
        if (s.name == name) { return s.doc.get(); }
    }
    return nullptr;
}

bool UiModule::Initialize(EngineContext& ctx) {
    m_screens.m_files = ctx.files;
    m_screens.m_log = ctx.log;
    m_settings = ctx.settings;
    ctx.services->Provide<UiScreens>(&m_screens, ctx.owner);
    // The default font for every screen (unless the game sets UiScreens::font): Noto Sans from the engine's assets -
    // Latin, Greek and Cyrillic; other scripts come from the system's fonts as they are needed (Font::source).
    const Uri defaultFont("engine://fonts/NotoSans-Regular.ttf");
    m_assets = ctx.assets;
    if (ctx.assets && ctx.files && ctx.files->Exists(defaultFont)) { m_defaultFont = ctx.assets->Load<Font>("engine://fonts/NotoSans-Regular.ttf"); }
    if (IInput* input = ctx.services->Get<IInput>()) {
        using B = InputBinding;
        for (const ActionDesc& a : {
                 ActionDesc{"Ui.Up", ActionType::Button, {B::FromKey(Key::Up), B::FromKey(Key::W), B::FromGamepadButton(GamepadButton::DpadUp)}, 0.0f, 1.0f},
                 ActionDesc{"Ui.Down", ActionType::Button, {B::FromKey(Key::Down), B::FromKey(Key::S), B::FromGamepadButton(GamepadButton::DpadDown)}, 0.0f, 1.0f},
                 ActionDesc{"Ui.Left", ActionType::Button, {B::FromKey(Key::Left), B::FromKey(Key::A), B::FromGamepadButton(GamepadButton::DpadLeft)}, 0.0f, 1.0f},
                 ActionDesc{"Ui.Right", ActionType::Button, {B::FromKey(Key::Right), B::FromKey(Key::D), B::FromGamepadButton(GamepadButton::DpadRight)}, 0.0f, 1.0f},
                 ActionDesc{"Ui.Activate", ActionType::Button, {B::FromKey(Key::Enter), B::FromKey(Key::NumpadEnter), B::FromKey(Key::Space), B::FromGamepadButton(GamepadButton::South)}, 0.0f, 1.0f},
                 ActionDesc{"Ui.Back", ActionType::Button, {B::FromKey(Key::Escape), B::FromGamepadButton(GamepadButton::East)}, 0.0f, 1.0f},
             }) {
            input->DefineAction(a);
        }
    }
    // Text fields want every key press including auto-repeats, and the typed characters / pastes.
    ctx.events->Subscribe<KeyEvent>([this](const KeyEvent& e) { if (e.down && m_keys.size() < 256) { m_keys.push_back(e); } }, ctx.owner);
    // Only real characters: some backends emit control bytes for navigation keys (RGFW's keysym fallback sends 0).
    ctx.events->Subscribe<TextInputEvent>([this](const TextInputEvent& e) {
        if (m_typed.size() < 1024 && e.codepoint >= 0x20 && e.codepoint != 0x7F) { m_typed.push_back(e.codepoint); }
    }, ctx.owner);
    ctx.events->Subscribe<PasteEvent>([this](const PasteEvent& e) { if (m_pastes.size() < 8) { m_pastes.push_back(e.text); } }, ctx.owner);
    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("UI.Input", Phase::Update, [this, moduleCtx](World&, const FrameTime&) mutable { SyncReference(moduleCtx), HandleInput(moduleCtx); }, ctx.owner, -1000);
    ctx.scheduler->Add("UI.Draw", Phase::Render, [this, moduleCtx](World&, const FrameTime& frameTime) mutable {
        if (const auto unsupported = TakeUnsupportedCss(); !unsupported.empty() && moduleCtx.log) { // once per property per run
            std::string list;
            for (const std::string& p : unsupported) { list += (list.empty() ? "" : ", ") + p; }
            moduleCtx.log->Warn("UI", "CSS properties not supported (ignored): {}", list);
        }
        IRenderer2D* r = moduleCtx.services->Get<IRenderer2D>();
        if (!r) { return; }
        SyncReference(moduleCtx);
        const TextMeasure measure = Document::MeasureWith(*r, m_screens.reference, ScreenFont());
        std::int16_t layer = 200;
        for (auto& s : m_screens.m_screens) {
            { // media and the timeline: players from the engine's embed registry (video, audio, models, game views)
                Document& d = *s.doc;
                d.SetEmbeds(moduleCtx.embeds);
                d.SetMediaPaused(frameTime.deltaTime <= 0.0f && frameTime.unscaledDeltaTime > 0.0f);
                d.UpdateMedia(frameTime.deltaTime); // (scaled: a paused game pauses its scene, sound included)
                for (const Document::TimelineEvent& e : d.TakeTimelineEvents()) {
                    if (e.kind == "error" && moduleCtx.log) { moduleCtx.log->Warn("UI", "<{}> '{}': {}", d[e.node].tag, e.id, e.detail); }
                    moduleCtx.events->Publish(UiTimelineEvent{s.name, &e});
                }
            }
            if (const Localisation* loc = moduleCtx.localisation) { // translated text, current language
                Document& d = *s.doc;
                for (std::size_t i = 0; i < d.Size(); ++i) {
                    Node& n = d[NodeId(i)];
                    if (!n.l10n.empty()) { n.text = loc->Format(n.l10n); }
                }
            }
            if (moduleCtx.assets && !s.doc->FontFaces().empty() && !s.doc->HasFontResolver()) { // @font-face: load the faces on demand
                Document* doc = s.doc.get();
                AssetManager* assets = moduleCtx.assets;
                doc->SetFontResolver([this, doc, assets](std::string_view family, int weight, bool italic) -> const Font* {
                    const std::string url = doc->FontFaceUrl(family, weight, italic);
                    if (url.empty()) { return nullptr; }
                    auto [it, added] = m_fonts.try_emplace(url);
                    if (added) { it->second = assets->Load<Font>(url); }
                    return assets->Get(it->second);
                });
            }
            if (moduleCtx.assets) { // <img src>: load once per URI, fill in the texture when it is ready
                Document& d = *s.doc;
                for (std::size_t i = 0; i < d.Size(); ++i) {
                    Node& n = d[NodeId(i)];
                    auto texture = [&](const std::string& uri) -> const Texture* {
                        auto [it, added] = m_images.try_emplace(uri);
                        if (added) { it->second = moduleCtx.assets->Load<Texture>(uri); }
                        return moduleCtx.assets->Get(it->second);
                    };
                    if (!n.src.empty() && !n.image.IsValid() && !n.media && n.src.rfind("qr:", 0) == 0) { // a QR code of the text after "qr:"
                        auto [it, added] = m_qr.try_emplace(n.src);
                        if (added) {
                            QrCode code;
                            if (EncodeQr(std::string_view(n.src).substr(3), code, QrEcc::M)) {
                                const int quiet = 4, size = code.size + 2 * quiet; // (the standard's light margin)
                                std::vector<std::uint8_t> rgba(std::size_t(size * size) * 4, 255);
                                for (int y = 0; y < code.size; ++y) {
                                    for (int x = 0; x < code.size; ++x) {
                                        if (!code.Dark(x, y)) { continue; }
                                        std::uint8_t* p = &rgba[std::size_t((y + quiet) * size + x + quiet) * 4];
                                        p[0] = p[1] = p[2] = 0;
                                    }
                                }
                                TextureDesc desc;
                                desc.width = desc.height = size, desc.filter = TextureFilter::Nearest; // (sharp modules at any scale)
                                it->second = {r->CreateTexture(desc, rgba.data()), size};
                                m_qrRenderer = r;
                            }
                        }
                        if (it->second.id.IsValid()) { n.image = it->second.id, n.imageSize = {float(it->second.size), float(it->second.size)}; }
                    }
                    if (!n.src.empty() && !n.media && n.src.rfind("qr:", 0) != 0 && PlayAnimated(n, moduleCtx, r)) { continue; } // GIF / APNG / WebP that move
                    if (!n.src.empty() && !n.image.IsValid() && !n.media && n.src.rfind("qr:", 0) != 0) { // (media elements: their player gives the texture)
                        if (const Texture* t = texture(n.src)) { n.image = t->id, n.imageSize = {float(t->width), float(t->height)}; }
                    }
                    for (const BackgroundLayer& layer : n.style.backgrounds) { // background-image: url(...) (one image per node)
                        if (layer.kind != BackgroundLayer::Kind::Image || layer.url.empty()) { continue; }
                        if (layer.url != n.backgroundSrc || !n.backgroundImage.IsValid()) {
                            if (const Texture* t = texture(layer.url)) { n.backgroundSrc = layer.url, n.backgroundImage = t->id, n.backgroundImageSize = {float(t->width), float(t->height)}; }
                        }
                        break;
                    }
                }
            }
            if (IInput* input = moduleCtx.services->Get<IInput>()) { // bound input bindings show their key / button
                Document& d = *s.doc;
                const Localisation* loc = moduleCtx.localisation;
                for (std::size_t i = 0; i < d.Size(); ++i) {
                    Node& n = d[NodeId(i)];
                    if (n.id == "controls-note") { n.text = m_bindingNote; }
                    if (n.binding.empty() || n.binding.ends_with("#reset")) { continue; }
                    if (n.binding == m_capturing) {
                        n.text = loc && loc->Has("controls-press") ? loc->Format("controls-press") : std::string("Press a key or button... (Esc cancels)");
                        continue;
                    }
                    const std::size_t hash = n.binding.rfind('#');
                    const ActionDesc* a = input->FindAction(NameId{Fnv1a64(std::string_view(n.binding).substr(0, hash))});
                    const std::size_t slot = std::size_t(std::atoi(n.binding.c_str() + hash + 1));
                    n.text = a && slot < a->bindings.size() ? DescribeBinding(a->bindings[slot]) : std::string("-");
                }
            }
            if (m_settings) { // bound settings show their current value; the note shows when a restart is needed
                Document& d = *s.doc;
                for (std::size_t i = 0; i < d.Size(); ++i) {
                    Node& n = d[NodeId(i)];
                    if (!n.setting.empty()) { n.text = m_settings->Describe(n.setting); }
                    if (n.id == "settings-note") {
                        const Localisation* loc = moduleCtx.localisation;
                        n.text = !m_settings->RestartPending() ? std::string{}
                                 : loc && loc->Has("settings-restart") ? loc->Format("settings-restart") : std::string("Some changes apply after a restart.");
                    }
                }
            }
            s.doc->Layout(m_screens.reference, measure);
            s.doc->Draw(*r, m_screens.reference, layer, ScreenFont());
            layer = std::int16_t(layer + 100);
        }
    }, ctx.owner, 1000);
    return true;
}

void UiModule::Shutdown(EngineContext& ctx) {
    ctx.services->Revoke<UiScreens>();
    m_screens.m_screens.clear();
    if (m_qrRenderer && ctx.services->Get<IRenderer2D>() == m_qrRenderer) { for (auto& [src, q] : m_qr) { if (q.id.IsValid()) { m_qrRenderer->DestroyTexture(q.id); } } }
    m_qr.clear(), m_qrRenderer = nullptr;
    for (auto& [src, a] : m_animated) { if (a.decode && a.job.IsValid()) { ctx.jobs->Wait(a.job), a.job = {}; } } // (decodes still running)
    if (m_animRenderer && ctx.services->Get<IRenderer2D>() == m_animRenderer) { for (auto& [src, a] : m_animated) { if (a.id.IsValid()) { m_animRenderer->DestroyTexture(a.id); } } }
    m_animated.clear(), m_animRenderer = nullptr;
}

/// An <img> whose file has more than one frame: decoded once (all frames composited), then the frame for the time
/// since it first showed goes into its texture. False for everything else (the asset loader's still texture then).
bool UiModule::PlayAnimated(ui::Node& n, EngineContext& ctx, IRenderer2D* r) {
    const std::string_view src = n.src;
    const std::size_t dot = src.rfind('.');
    const std::string ext = dot == std::string_view::npos ? std::string() : AsciiLower(src.substr(dot + 1));
    if (ext != "gif" && ext != "png" && ext != "apng" && ext != "webp" && ext != "avif") { return false; }
    auto [it, added] = m_animated.try_emplace(n.src);
    AnimatedImage& a = it->second;
    if (added) { // decode off the main thread: a big animation must not stall the frame
        IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>();
        auto bytes = codecs && ctx.files ? ctx.files->ReadBytes(Uri{src}) : std::nullopt;
        if (bytes && (a.async = codecs->StartDecodeAnimation(*bytes, 64u << 20))) {
            // (a backend that only decodes asynchronously: the browser's WebP / AVIF)
        } else if (bytes) {
            a.decode = std::make_unique<AnimationDecode>();
            a.decode->bytes = std::move(*bytes), a.decode->codecs = codecs;
            a.job = ctx.jobs->Run([](void* p) {
                auto* d = static_cast<AnimationDecode*>(p);
                std::string error;
                d->result = d->codecs->DecodeAnimation(d->bytes, &error, 64u << 20);
                d->bytes = {};
                d->done.store(true, std::memory_order_release);
            }, a.decode.get());
        }
    }
    if (a.decode && a.decode->done.load(std::memory_order_acquire)) {
        if (a.job.IsValid()) { ctx.jobs->Wait(a.job), a.job = {}; }
        if (a.decode->result && a.decode->result->frames.size() > 1) {
            a.anim = std::move(*a.decode->result), a.animated = true;
            TextureDesc desc;
            desc.width = a.anim.width, desc.height = a.anim.height, desc.filter = TextureFilter::Linear;
            a.id = r->CreateTexture(desc, a.anim.frames[0].rgba.data()), a.shown = 0;
            m_animRenderer = r;
        }
        a.decode.reset();
    }
    if (a.async && a.async->Done()) { // (a still picture counts too: nothing else can decode it here)
        if (auto result = a.async->Take(); result && !result->frames.empty()) {
            a.anim = std::move(*result), a.animated = true;
            TextureDesc desc;
            desc.width = a.anim.width, desc.height = a.anim.height, desc.filter = TextureFilter::Linear;
            a.id = r->CreateTexture(desc, a.anim.frames[0].rgba.data()), a.shown = 0;
            m_animRenderer = r;
        }
        a.async.reset();
    }
    if (!a.animated || !a.id.IsValid()) { return false; }
    const double now = ctx.time ? ctx.time->elapsed : 0.0; // (scaled: a paused game holds its animations)
    if (a.start < 0) { a.start = now; }
    const std::size_t frame = a.anim.FrameAt((now - a.start) * 1000.0);
    if (frame != a.shown) {
        TextureDesc desc;
        desc.width = a.anim.width, desc.height = a.anim.height, desc.filter = TextureFilter::Linear;
        r->UpdateTexture(a.id, desc, a.anim.frames[frame].rgba.data());
        a.shown = frame;
    }
    n.image = a.id, n.imageSize = {float(a.anim.width), float(a.anim.height)};
    return true;
}

void UiModule::HandleInput(EngineContext& ctx) {
    std::vector<KeyEvent> keys;
    std::vector<char32_t> typed;
    std::vector<std::string> pastes;
    keys.swap(m_keys), typed.swap(m_typed), pastes.swap(m_pastes);
    if (m_screens.m_screens.empty()) { return; }
    IInput* input = ctx.services->Get<IInput>();
    IRenderer2D* r = ctx.services->Get<IRenderer2D>();
    if (!input) { return; }
    auto& top = m_screens.m_screens.back();
    Document& doc = *top.doc;
    std::string action;
    auto send = [&](std::string a) {
        if (!a.empty() && action.empty()) { action = std::move(a); }
    };
    // Pointer: window units (origin bottom-left) -> viewport pixels -> canvas -> CSS px (origin top-left).
    if (r) {
        const Vec2 window = input->WindowSize(), viewport = r->ViewportPixels();
        if (window.x > 0 && window.y > 0) {
            const Vec2 px{input->MousePosition().x * viewport.x / window.x, input->MousePosition().y * viewport.y / window.y};
            const Vec2 norm = r->Canvas().ToNorm(px);
            const Vec2 p{norm.x * m_screens.reference.x, (1.0f - norm.y) * m_screens.reference.y};
            const bool down = input->IsMouseDown(MouseButton::Left);
            if (p.x != m_lastPointer.x || p.y != m_lastPointer.y) {
                doc.PointerMove(p);
                if (down && m_mouseWasDown) { doc.PointerDrag(p); } // selecting text in a field
            }
            if (down && !m_mouseWasDown) {
                const bool shift = input->IsKeyDown(Key::LeftShift) || input->IsKeyDown(Key::RightShift);
                TextEdit* before = doc.FocusedEdit();
                const std::size_t anchor = before ? before->Anchor() : 0;
                doc.PointerDown(p);
                if (shift && before && doc.FocusedEdit() == before) { // Shift+click extends the selection
                    const std::size_t caret = before->Caret();
                    before->SetCaret(anchor), before->SetCaret(caret, true);
                }
                const double now = ctx.time ? ctx.time->elapsed : 0.0;
                const Vec2 d = p - m_lastClickPos;
                if (now - m_lastClickTime < 0.4 && d.x * d.x + d.y * d.y < 64) { doc.PointerDoubleClick(p), m_lastClickTime = -1; }
                else { m_lastClickTime = now, m_lastClickPos = p; }
            }
            if (!down && m_mouseWasDown) { send(doc.PointerUp(p)); }
            if (const float wheel = input->MouseWheel().y; wheel != 0.0f) { // one notch = 60 px
                if (doc.Scroll(p, -wheel * 60.0f) && m_screens.m_log) { m_screens.m_log->Info("UI", "scrolled by {}", -wheel * 60.0f); } // TAS scripts assert on this
            }
            m_lastPointer = p;
            m_mouseWasDown = down;
        }
    }
    auto pressed = [&](const char* name) { return input->Action(name).pressed; };
    // A focused text field takes the keyboard: editing keys, typed text and pastes go to it, and navigation keys
    // that it uses (arrows, Space, Enter, Escape) don't also move the focus.
    doc.SetTime(ctx.time ? ctx.time->elapsed : 0.0);
    bool fieldUsesKeys = false;
    if (TextEdit* edit = doc.FocusedEdit()) {
        fieldUsesKeys = true;
        const Node& field = doc[doc.Focused()];
        IClipboard* clipboard = ctx.services->Get<IClipboard>();
#if defined(__APPLE__)
        const bool command = input->IsKeyDown(Key::LeftSuper) || input->IsKeyDown(Key::RightSuper);
        const bool alt = input->IsKeyDown(Key::LeftAlt) || input->IsKeyDown(Key::RightAlt);
#else
        const bool command = input->IsKeyDown(Key::LeftControl) || input->IsKeyDown(Key::RightControl);
        const bool alt = false;
#endif
        const TextEdit::Modifiers mods{input->IsKeyDown(Key::LeftShift) || input->IsKeyDown(Key::RightShift), command, alt};
        const std::string before = edit->Text();
        bool submitted = false, cancelled = false;
        for (const KeyEvent& k : keys) {
            if (k.key == Key::Tab || (!edit->multiline && (k.key == Key::Up || k.key == Key::Down))) { continue; } // focus keys
            const TextEdit::Result result = edit->HandleKey(k.key, mods, clipboard);
            if (result != TextEdit::Result::Ignored) { doc.CaretMoved(); }
            submitted |= result == TextEdit::Result::Submit;
            cancelled |= result == TextEdit::Result::Cancel;
        }
        if (!command) {
            for (char32_t c : typed) {
                if (edit->Type(c)) { doc.CaretMoved(); }
            }
        }
        for (const std::string& p : pastes) {
            if (edit->Insert(p)) { doc.CaretMoved(); }
        }
        if (edit->Text() != before) { ctx.events->Publish(UiTextChangedEvent{top.name, field.id, edit->Text()}); }
        if (submitted) { send(field.action.empty() ? std::string("submit") : field.action); }
        if (cancelled) { doc.SetFocus(kNoNode); } // Escape leaves the field (a second Escape is "back")
    }
    if (fieldUsesKeys) {
        if (input->WasKeyPressed(Key::Tab)) { doc.FocusNext(input->IsKeyDown(Key::LeftShift) || input->IsKeyDown(Key::RightShift)); }
        TextEdit* edit = doc.FocusedEdit();
        const bool multiline = edit && edit->multiline;
        // Gamepad still navigates out of a field (its D-pad isn't a text key); keyboard Up/Down do in single-line ones.
        const GamepadState& gp = input->Gamepad(0);
        const bool padUp = gp.connected && gp.Button(GamepadButton::DpadUp), padDown = gp.connected && gp.Button(GamepadButton::DpadDown);
        if ((!multiline && input->WasKeyPressed(Key::Up)) || (padUp && !m_padUp)) { doc.FocusDirection({0, -1}); }
        if ((!multiline && input->WasKeyPressed(Key::Down)) || (padDown && !m_padDown)) { doc.FocusDirection({0, 1}); }
        // D-pad left / right leave the field from its text edges (the D-pad is not a text key; keyboard arrows are).
        const bool padLeft = gp.connected && gp.Button(GamepadButton::DpadLeft), padRight = gp.connected && gp.Button(GamepadButton::DpadRight);
        if (padLeft && !m_padLeft && edit->Caret() == 0) { doc.FocusDirection({-1, 0}); }
        if (padRight && !m_padRight && edit->Caret() >= edit->Text().size()) { doc.FocusDirection({1, 0}); }
        m_padUp = padUp, m_padDown = padDown, m_padLeft = padLeft, m_padRight = padRight;
        if (!action.empty()) { ctx.events->Publish(UiActionEvent{top.name, action}); }
        return;
    }
    if (!m_capturing.empty()) { // listening for a new binding: the input module owns the next press (Escape cancels)
        UpdateCapture(*input, ctx.localisation);
        doc.TakeClicked();
        if (m_capturing.empty()) { m_waitRelease = true; } // the press that ended it must not also navigate / click
        return;
    }
    if (m_waitRelease) { // until every UI key, pad button and mouse button from that press is up again
        doc.TakeClicked();
        bool held = input->IsMouseDown(MouseButton::Left) || input->IsMouseDown(MouseButton::Right) || input->IsMouseDown(MouseButton::Middle);
        for (const char* a : {"Ui.Up", "Ui.Down", "Ui.Left", "Ui.Right", "Ui.Activate", "Ui.Back"}) { held = held || input->Action(NameId{Fnv1a64(a)}).down; }
        m_waitRelease = held;
        return;
    }
    const NodeId clicked = doc.TakeClicked();
    if (clicked != kNoNode && !doc[clicked].setting.empty()) { StepSetting(doc[clicked].setting, 1, true); }
    if (clicked != kNoNode && !doc[clicked].binding.empty()) { ActivateBinding(*input, doc, clicked); }
    const std::string focusedSetting = doc.Focused() != kNoNode ? doc[doc.Focused()].setting : std::string{};
    if (input->WasKeyPressed(Key::Tab)) { doc.FocusNext(input->IsKeyDown(Key::LeftShift) || input->IsKeyDown(Key::RightShift)); }
    if (pressed("Ui.Up")) { doc.FocusDirection({0, -1}); }
    if (pressed("Ui.Down")) { doc.FocusDirection({0, 1}); }
    if (pressed("Ui.Left")) { focusedSetting.empty() ? doc.FocusDirection({-1, 0}) : StepSetting(focusedSetting, -1, false); }
    if (pressed("Ui.Right")) { focusedSetting.empty() ? doc.FocusDirection({1, 0}) : StepSetting(focusedSetting, 1, false); }
    if (pressed("Ui.Activate")) {
        if (!focusedSetting.empty()) { StepSetting(focusedSetting, 1, true); }
        else if (doc.Focused() != kNoNode && !doc[doc.Focused()].binding.empty()) { ActivateBinding(*input, doc, doc.Focused()); }
        else { send(doc.ActivateFocused()); }
    }
    if (pressed("Ui.Back")) { send("back"); }
    if (!action.empty()) {
        const std::string screen = top.name; // the handler may close or open screens
        ctx.events->Publish(UiActionEvent{screen, action});
    }
}

void UiModule::ActivateBinding(IInput& input, Document& doc, NodeId node) {
    const std::string& b = doc[node].binding;
    const std::size_t hash = b.rfind('#');
    if (hash == std::string::npos) { return; }
    const std::string action = b.substr(0, hash), what = b.substr(hash + 1);
    m_bindingNote.clear();
    if (what == "reset") {
        if (action == "*") {
            input.ResetAllBindings();
            if (m_screens.m_log) { m_screens.m_log->Info("UI", "all bindings reset to defaults"); } // TAS scripts assert on this
        } else {
            input.ResetBindings(NameId{Fnv1a64(action)});
            if (m_screens.m_log) { m_screens.m_log->Info("UI", "bindings of '{}' reset to defaults", action); }
        }
        return;
    }
    m_capturing = b;
    input.BeginCapture();
}

void UiModule::SyncReference(EngineContext& ctx) {
    if (!m_screens.matchWindow) { return; }
    IRenderer2D* r = ctx.services->Get<IRenderer2D>();
    IInput* input = ctx.services->Get<IInput>();
    if (!r || !input) { return; }
    const Vec2 window = input->WindowSize();
    if (window.x <= 0 || window.y <= 0) { return; }
    const float scale = std::max(m_screens.uiScale, 0.1f);
    const Vec2 ref{std::max(window.x / scale, 160.0f), std::max(window.y / scale, 120.0f)};
    if (ref.x != m_screens.reference.x || ref.y != m_screens.reference.y) {
        m_screens.reference = ref;
        r->SetReferenceResolution({ref.x, ref.y});
    }
}

void UiModule::UpdateCapture(IInput& input, const Localisation* loc) {
    const std::optional<InputBinding> got = input.TakeCapture();
    if (!got) {
        if (!input.IsCapturing()) { m_capturing.clear(); } // cancelled (Escape)
        return;
    }
    const std::size_t hash = m_capturing.rfind('#');
    const std::string action = m_capturing.substr(0, hash);
    const std::size_t slot = std::size_t(std::atoi(m_capturing.c_str() + hash + 1));
    m_capturing.clear();
    const NameId id{Fnv1a64(action)};
    const ActionDesc* desc = input.FindAction(id);
    if (!desc) { return; }
    std::vector<InputBinding> bindings = desc->bindings;
    for (std::size_t i = 0; i < bindings.size(); ++i) { // already this action's other key: leave it where it is
        if (i != slot && SameSource(bindings[i], *got)) {
            const std::string already = loc && loc->Has("controls-already") ? loc->Format("controls-already") : std::string("is already set here");
            m_bindingNote = DescribeBinding(*got) + " " + already;
            if (m_screens.m_log) { m_screens.m_log->Info("UI", "{} {}", DescribeBinding(*got), m_bindingNote); } // TAS scripts assert on this
            return;
        }
    }
    if (slot < bindings.size()) { bindings[slot] = *got; }
    else { bindings.push_back(*got); }
    input.SetBindings(id, std::move(bindings));
    if (m_screens.m_log) { m_screens.m_log->Info("UI", "bound '{}' slot {} = {}", action, slot, DescribeBinding(*got)); } // TAS scripts assert on this
    const std::vector<std::string> others = input.Conflicts(*got, id);
    if (!others.empty()) { // a warning, not a refusal: sharing a key can be intended
        std::string list;
        for (const std::string& o : others) { list += (list.empty() ? "" : ", ") + o.substr(o.rfind('.') == std::string::npos ? 0 : o.rfind('.') + 1); }
        const std::string also = loc && loc->Has("controls-also") ? loc->Format("controls-also") : std::string("is also used by");
        m_bindingNote = DescribeBinding(*got) + " " + also + ": " + list;
        if (m_screens.m_log) { m_screens.m_log->Info("UI", "{} {}", DescribeBinding(*got), m_bindingNote); } // TAS scripts assert on this
    }
}

void UiModule::StepSetting(const std::string& key, int direction, bool wrap) {
    if (!m_settings) { return; }
    const SettingInfo* info = m_settings->Info(key);
    if (!info) { return; }
    const double v = m_settings->Get(key);
    switch (info->kind) {
        case SettingKind::Toggle: m_settings->Set(key, v != 0 ? 0 : 1); break;
        case SettingKind::Choice: {
            const double n = double(info->choices.size());
            if (n > 0) { m_settings->Set(key, std::fmod(v + direction + n, n)); }
            break;
        }
        case SettingKind::Integer:
        case SettingKind::Number: {
            const double step = info->step > 0 ? info->step : (info->max - info->min) / 20.0;
            double next = v + direction * step;
            if (!info->stops.empty()) { // the next stop in that direction (values between stops land on the nearest one past them)
                next = direction > 0 ? info->stops.back() : info->stops.front();
                if (direction > 0) { for (double s : info->stops) { if (s > v + 1e-9) { next = s; break; } } }
                else { for (auto it = info->stops.rbegin(); it != info->stops.rend(); ++it) { if (*it < v - 1e-9) { next = *it; break; } } }
                if (wrap && direction > 0 && v >= info->stops.back() - 1e-9) { next = info->stops.front(); }
            }
            if (wrap && next > info->max + 1e-9) { next = info->min; }
            m_settings->Set(key, next);
            break;
        }
        case SettingKind::Text: break; // (typed, not stepped)
    }
    if (m_screens.m_log) { m_screens.m_log->Info("UI", "setting '{}' = {}", key, m_settings->Get(key)); } // TAS scripts assert on this
}

} // namespace macro::ui
