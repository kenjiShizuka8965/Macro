#pragma once
// HTML subset for UI documents (see Ui.hpp for the CSS subset):
//   <style> ... </style>          rules for the whole document
//   <div id="menu" class="panel" style="gap: 8px">   any tag name; id, class, style
//   <button action="start">Start</button>           focusable; Activate sends "start" (also data-action, onclick)
//   <p tabindex="0">                                 tabindex makes any element focusable
//   <button setting="audio.music"></button>          shows an engine setting; left/right/activate change it
//   <input type="checkbox" setting="audio.music">    same row behaviour for checkbox / radio / range / button inputs
//   <h1 l10n="title"></h1>                           translated text (Fluent message id; data-l10n-id works too)
//   text, &amp; &lt; &gt; &quot; &#39; &#x263A;, the named entities (Latin-1 + punctuation / symbols / arrows;
//   &nbsp; is a real non-breaking space), <br>, <!-- comments -->
// An element's text is its direct text content (whitespace collapsed); it is drawn above the element's children.
// No scripts or forms - the game reacts to actions instead.
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Localisation.hpp"
#include "macro/core/Settings.hpp"
#include "macro/ui/Ui.hpp"

namespace macro {
class IInput;
} // namespace macro

namespace macro::ui {

struct MarkupResult {
    bool ok = true;
    std::string error; ///< "line 12: </div> closes <span>"
};

/// Parses `html` into children of `parent` (the root by default).
MarkupResult LoadHtml(Document& doc, std::string_view html, NodeId parent = 0);

/// An options screen built from the engine's settings: for each category (all when empty) a heading and one row per
/// setting - label + a value button bound to it - and a "Back" button (action "back"). Classes for styling:
/// .settings, .settings-category, .setting-row, .setting-label, .setting-value, .settings-note (restart hint, id
/// "settings-note"), .settings-back. Ships a default style sheet (kDefaultSettingsCss) a game can replace.
/// With `loc`, texts that have a message are translated: "settings-title", "settings-back", "settings-restart",
/// "settings-category-<Category>", "settings-<key with dots as dashes>" (e.g. settings-audio-music).
void BuildSettingsScreen(Document& doc, const Settings& settings, const std::vector<std::string>& categories = {}, NodeId parent = 0,
                         const Localisation* loc = nullptr);
extern const char* const kDefaultSettingsCss;

/// A controls screen for rebinding: one row per action (all of `input`'s actions except those starting with one of
/// `hidePrefixes`, "Ui." by default) with its name, two binding buttons (primary / secondary) and a reset button, then
/// a note line (id "controls-note": "Space is also used by: Jump"), "Reset all" and "Back" (action "back"). Same
/// classes as the settings screen (kDefaultSettingsCss styles it) plus .binding-value and .binding-reset.
/// Texts with a message in `loc`: "controls-title", "controls-reset", "controls-reset-all", "controls-press",
/// "controls-also", "controls-action-<Action with dots as dashes>".
void BuildControlsScreen(Document& doc, const IInput& input, const std::vector<std::string>& hidePrefixes = {"Ui."}, NodeId parent = 0,
                         const Localisation* loc = nullptr);

/// CSS properties the pages loaded since the last call used but the UI does not support (they are ignored, as a
/// browser ignores unknown ones), sorted. UiScreens logs them once per page.
std::vector<std::string> TakeUnsupportedCss();

/// A loading screen over everything (z-index 100): title, a progress bar that never moves backwards and a line of
/// text (a tip, or what is loading). Classes .loading, .loading-title, .loading-track,
/// .loading-fill, .loading-text, styled by kDefaultLoadingCss (add it, or your own, with AddStyleSheet).
///     const LoadingScreen screen = BuildLoadingScreen(doc, "Loading track");
///     SetLoadingProgress(doc, screen, scenes.Progress(), "Tip: brake before the corner");
///     if (!scenes.Loading()) { HideLoadingScreen(doc, screen); }
struct LoadingScreen { NodeId root = kNoNode, fill = kNoNode, text = kNoNode; };
LoadingScreen BuildLoadingScreen(Document& doc, std::string_view title, NodeId parent = 0);
void SetLoadingProgress(Document& doc, const LoadingScreen& screen, float progress, std::string_view text = {});
void HideLoadingScreen(Document& doc, const LoadingScreen& screen); ///< (display: none; show again with SetLoadingProgress)
extern const char* const kDefaultLoadingCss;

} // namespace macro::ui
