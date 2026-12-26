#pragma once
// Editing state of one text field: UTF-8 text, a caret and a selection, with the keyboard behaviour people expect
// from desktop text boxes. UI widgets own one and forward keys and typed characters to it.
//
//   Left / Right            move by character;  + Ctrl (Alt on macOS): by word;  + Shift: extend the selection
//   Home / End              line start / end (+ Shift selects);  Ctrl+Home / Ctrl+End: whole text
//   Backspace / Delete      character (+ Ctrl: word); with a selection, delete it
//   Ctrl+A                  select all;  Ctrl+C / Ctrl+X / Ctrl+V: copy / cut / paste;  Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z)
//   Up / Down               multi-line: previous / next line (same column in characters)
// "Ctrl" is Cmd on macOS. Positions are byte offsets that always sit on code point boundaries.
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "macro/core/PlatformEvents.hpp"
#include "macro/core/Utf8.hpp"

namespace macro {

class IClipboard;

class TextEdit {
public:
    struct Modifiers {
        bool shift = false, ctrl = false, alt = false; ///< ctrl = the platform's command key (Cmd on macOS)
    };
    enum class Result : std::uint8_t { Ignored, Moved, Edited, Submit, Cancel };

    std::size_t maxLength = 0; ///< in code points (0 = unlimited)
    bool multiline = false;    ///< Enter inserts a newline (Ctrl+Enter submits) instead of submitting
    bool password = false;     ///< copy / cut are refused (the widget draws dots)

    const std::string& Text() const noexcept { return m_text; }
    /// Replaces everything (not undoable); caret to the end.
    void SetText(std::string text);
    std::size_t Caret() const noexcept { return m_caret; }
    std::size_t Anchor() const noexcept { return m_anchor; }
    bool HasSelection() const noexcept { return m_caret != m_anchor; }
    /// [begin, end) byte range of the selection.
    std::pair<std::size_t, std::size_t> Selection() const noexcept;
    std::string SelectedText() const;

    /// Moves the caret to byte `index` (snapped to a code point), extending the selection when `select`.
    void SetCaret(std::size_t index, bool select = false);
    void SelectAll();
    /// Double-click: selects the word (or the run of spaces / punctuation) around `index`.
    void SelectWordAt(std::size_t index);

    /// Inserts text at the caret, replacing the selection (newlines dropped unless multiline; control characters
    /// dropped; cut to maxLength). Returns false if nothing changed.
    bool Insert(std::string_view text);
    /// One typed character (consecutive typing undoes as one step).
    bool Type(char32_t codepoint);
    /// A key press (repeats included). `clipboard` may be null (copy / paste then do nothing).
    Result HandleKey(Key key, Modifiers mods, IClipboard* clipboard);

    bool Undo();
    bool Redo();

    /// Code point boundaries: the previous / next one from `index`, and word jumps (skip spaces, then a word).
    std::size_t PrevChar(std::size_t index) const noexcept;
    std::size_t NextChar(std::size_t index) const noexcept;
    std::size_t PrevWord(std::size_t index) const noexcept;
    std::size_t NextWord(std::size_t index) const noexcept;
    std::size_t LineStart(std::size_t index) const noexcept;
    std::size_t LineEnd(std::size_t index) const noexcept;

private:
    struct Snapshot { std::string text; std::size_t caret, anchor; };
    enum class Kind : std::uint8_t { Other, Typing, Deleting };
    void Record(Kind kind);
    void Erase(std::size_t begin, std::size_t end);
    std::size_t CodePoints() const noexcept;

    std::string m_text;
    std::size_t m_caret = 0, m_anchor = 0;
    std::vector<Snapshot> m_undo, m_redo;
    Kind m_lastKind = Kind::Other;
};

// AppendUtf8 (UTF-8 encode one code point): macro/core/Utf8.hpp (one definition; this header declared a second).

} // namespace macro
