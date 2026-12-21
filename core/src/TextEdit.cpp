#include "macro/core/TextEdit.hpp"

#include <algorithm>
#include <tuple>

#include "macro/core/Clipboard.hpp"

namespace macro {

namespace {
constexpr std::size_t kUndoLimit = 200;
bool IsContinuation(unsigned char c) { return (c & 0xC0) == 0x80; }
/// Word characters: letters, digits, '_' and anything non-ASCII (accented letters, CJK).
bool IsWordByte(unsigned char c) { return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool IsSpace(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
} // namespace

void AppendUtf8(std::string& s, char32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFD; }
    if (cp < 0x80) { s += char(cp); }
    else if (cp < 0x800) { s += char(0xC0 | (cp >> 6)), s += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { s += char(0xE0 | (cp >> 12)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F)); }
    else { s += char(0xF0 | (cp >> 18)), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F)); }
}

void TextEdit::SetText(std::string text) {
    m_text = std::move(text);
    m_caret = m_anchor = m_text.size();
    m_lastKind = Kind::Other;
}

std::pair<std::size_t, std::size_t> TextEdit::Selection() const noexcept { return {std::min(m_caret, m_anchor), std::max(m_caret, m_anchor)}; }

std::string TextEdit::SelectedText() const {
    const auto [b, e] = Selection();
    return m_text.substr(b, e - b);
}

std::size_t TextEdit::PrevChar(std::size_t i) const noexcept {
    i = std::min(i, m_text.size());
    if (i == 0) { return 0; }
    --i;
    while (i > 0 && IsContinuation(static_cast<unsigned char>(m_text[i]))) { --i; }
    return i;
}

std::size_t TextEdit::NextChar(std::size_t i) const noexcept {
    if (i >= m_text.size()) { return m_text.size(); }
    ++i;
    while (i < m_text.size() && IsContinuation(static_cast<unsigned char>(m_text[i]))) { ++i; }
    return i;
}

std::size_t TextEdit::PrevWord(std::size_t i) const noexcept {
    // Back over spaces, then over one run of word (or of punctuation) characters.
    while (i > 0 && IsSpace(static_cast<unsigned char>(m_text[i - 1]))) { --i; }
    if (i == 0) { return 0; }
    const bool word = IsWordByte(static_cast<unsigned char>(m_text[i - 1]));
    while (i > 0 && !IsSpace(static_cast<unsigned char>(m_text[i - 1])) && IsWordByte(static_cast<unsigned char>(m_text[i - 1])) == word) { --i; }
    return i;
}

std::size_t TextEdit::NextWord(std::size_t i) const noexcept {
    const std::size_t n = m_text.size();
    if (i >= n) { return n; }
    if (!IsSpace(static_cast<unsigned char>(m_text[i]))) {
        const bool word = IsWordByte(static_cast<unsigned char>(m_text[i]));
        while (i < n && !IsSpace(static_cast<unsigned char>(m_text[i])) && IsWordByte(static_cast<unsigned char>(m_text[i])) == word) { ++i; }
    }
    while (i < n && IsSpace(static_cast<unsigned char>(m_text[i])) && m_text[i] != '\n') { ++i; }
    return i;
}

std::size_t TextEdit::LineStart(std::size_t i) const noexcept {
    i = std::min(i, m_text.size());
    while (i > 0 && m_text[i - 1] != '\n') { --i; }
    return i;
}

std::size_t TextEdit::LineEnd(std::size_t i) const noexcept {
    while (i < m_text.size() && m_text[i] != '\n') { ++i; }
    return i;
}

std::size_t TextEdit::CodePoints() const noexcept {
    std::size_t n = 0;
    for (unsigned char c : m_text) { n += !IsContinuation(c); }
    return n;
}

void TextEdit::SetCaret(std::size_t index, bool select) {
    index = std::min(index, m_text.size());
    while (index > 0 && index < m_text.size() && IsContinuation(static_cast<unsigned char>(m_text[index]))) { --index; }
    m_caret = index;
    if (!select) { m_anchor = index; }
    m_lastKind = Kind::Other;
}

void TextEdit::SelectAll() {
    m_anchor = 0, m_caret = m_text.size();
    m_lastKind = Kind::Other;
}

void TextEdit::SelectWordAt(std::size_t index) {
    index = std::min(index, m_text.size());
    if (m_text.empty()) { return; }
    std::size_t probe = index < m_text.size() ? index : PrevChar(index);
    const auto cls = [&](std::size_t i) {
        const auto c = static_cast<unsigned char>(m_text[i]);
        return IsSpace(c) ? 0 : IsWordByte(c) ? 1 : 2;
    };
    const int k = cls(probe);
    std::size_t b = probe, e = probe;
    while (b > 0 && cls(b - 1) == k && m_text[b - 1] != '\n') { --b; }
    while (e < m_text.size() && cls(e) == k && m_text[e] != '\n') { ++e; }
    while (b > 0 && IsContinuation(static_cast<unsigned char>(m_text[b]))) { --b; }
    m_anchor = b, m_caret = e;
    m_lastKind = Kind::Other;
}

void TextEdit::Record(Kind kind) {
    // Typing (or deleting) characters in a row is one undo step; anything else starts a new one.
    if (kind != Kind::Other && kind == m_lastKind && !m_undo.empty()) { return; }
    m_undo.push_back({m_text, m_caret, m_anchor});
    if (m_undo.size() > kUndoLimit) { m_undo.erase(m_undo.begin()); }
    m_redo.clear();
    m_lastKind = kind;
}

void TextEdit::Erase(std::size_t begin, std::size_t end) {
    m_text.erase(begin, end - begin);
    m_caret = m_anchor = begin;
}

bool TextEdit::Insert(std::string_view input) {
    // Clean the input: no control characters, newlines only in multi-line fields, valid UTF-8 kept as is.
    std::string clean;
    clean.reserve(input.size());
    for (char ch : input) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '\r') { continue; }
        if (c == '\n') {
            if (multiline) { clean += '\n'; }
            else if (!clean.empty() && clean.back() != ' ') { clean += ' '; }
            continue;
        }
        if (c == '\t') { clean += multiline ? '\t' : ' '; continue; }
        if (c < 0x20 || c == 0x7F) { continue; }
        clean += ch;
    }
    const auto [b, e] = Selection();
    if (maxLength > 0) {
        std::size_t removed = 0;
        for (std::size_t i = b; i < e; ++i) { removed += !IsContinuation(static_cast<unsigned char>(m_text[i])); }
        const std::size_t room = maxLength + removed > CodePoints() ? maxLength + removed - CodePoints() : 0;
        std::size_t cut = 0, count = 0;
        while (cut < clean.size() && count < room) {
            ++count, ++cut;
            while (cut < clean.size() && IsContinuation(static_cast<unsigned char>(clean[cut]))) { ++cut; }
        }
        clean.resize(cut);
    }
    if (clean.empty() && b == e) { return false; }
    Record(clean.size() <= 4 && b == e ? Kind::Typing : Kind::Other);
    m_text.replace(b, e - b, clean);
    m_caret = m_anchor = b + clean.size();
    return true;
}

bool TextEdit::Type(char32_t cp) {
    // Controls, and what platforms send for non-text keys: macOS gives the arrows / F-keys / Home / End as characters
    // U+F700..U+F8FF (NSUpArrowFunctionKey...), which inserted invisible text on every arrow press.
    if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || (cp >= 0xD800 && cp <= 0xDFFF) || (cp >= 0xF700 && cp <= 0xF8FF) || cp == 0xFFFE || cp == 0xFFFF || cp > 0x10FFFF) {
        return false;
    }
    std::string s;
    AppendUtf8(s, cp);
    const bool word = cp == ' ';
    const bool changed = Insert(s);
    if (word) { m_lastKind = Kind::Other; } // a new undo step per word
    return changed;
}

bool TextEdit::Undo() {
    if (m_undo.empty()) { return false; }
    m_redo.push_back({m_text, m_caret, m_anchor});
    const Snapshot s = std::move(m_undo.back());
    m_undo.pop_back();
    m_text = s.text, m_caret = s.caret, m_anchor = s.anchor;
    m_lastKind = Kind::Other;
    return true;
}

bool TextEdit::Redo() {
    if (m_redo.empty()) { return false; }
    m_undo.push_back({m_text, m_caret, m_anchor});
    const Snapshot s = std::move(m_redo.back());
    m_redo.pop_back();
    m_text = s.text, m_caret = s.caret, m_anchor = s.anchor;
    m_lastKind = Kind::Other;
    return true;
}

TextEdit::Result TextEdit::HandleKey(Key key, Modifiers m, IClipboard* clipboard) {
    const auto move = [&](std::size_t to) {
        // Without Shift a selection collapses to its side first (like every text box).
        if (!m.shift && HasSelection() && (key == Key::Left || key == Key::Right) && !m.ctrl) {
            const auto [b, e] = Selection();
            SetCaret(key == Key::Left ? b : e);
            return Result::Moved;
        }
        SetCaret(to, m.shift);
        return Result::Moved;
    };
    const bool word = m.ctrl || m.alt;
    switch (key) {
    case Key::Left: return move(word ? PrevWord(m_caret) : PrevChar(m_caret));
    case Key::Right: return move(word ? NextWord(m_caret) : NextChar(m_caret));
    case Key::Home: return move(m.ctrl ? 0 : LineStart(m_caret));
    case Key::End: return move(m.ctrl ? m_text.size() : LineEnd(m_caret));
    case Key::Up:
    case Key::Down: {
        if (!multiline) { return move(key == Key::Up ? 0 : m_text.size()); }
        const std::size_t start = LineStart(m_caret);
        std::size_t column = 0;
        for (std::size_t i = start; i < m_caret; i = NextChar(i)) { ++column; }
        std::size_t target;
        if (key == Key::Up) {
            if (start == 0) { return move(0); }
            target = LineStart(start - 1);
        } else {
            const std::size_t end = LineEnd(m_caret);
            if (end >= m_text.size()) { return move(m_text.size()); }
            target = end + 1;
        }
        const std::size_t lineEnd = LineEnd(target);
        while (column-- > 0 && target < lineEnd) { target = NextChar(target); }
        return move(target);
    }
    case Key::Backspace:
    case Key::Delete: {
        std::size_t b, e;
        if (HasSelection()) { std::tie(b, e) = Selection(); }
        else if (key == Key::Backspace) { b = word ? PrevWord(m_caret) : PrevChar(m_caret), e = m_caret; }
        else { b = m_caret, e = word ? NextWord(m_caret) : NextChar(m_caret); }
        if (b == e) { return Result::Ignored; }
        Record(HasSelection() || word ? Kind::Other : Kind::Deleting);
        Erase(b, e);
        return Result::Edited;
    }
    case Key::Enter:
    case Key::NumpadEnter:
        if (multiline && !m.ctrl) { return Insert("\n") ? Result::Edited : Result::Ignored; }
        return Result::Submit;
    case Key::Escape: return Result::Cancel;
    default: break;
    }
    if (!m.ctrl) { return Result::Ignored; }
    switch (key) {
    case Key::A: SelectAll(); return Result::Moved;
    case Key::C:
        if (clipboard && HasSelection() && !password) { clipboard->SetText(SelectedText()); }
        return Result::Moved;
    case Key::X: {
        if (!HasSelection() || password) { return Result::Ignored; }
        if (clipboard) { clipboard->SetText(SelectedText()); }
        Record(Kind::Other);
        const auto [b, e] = Selection();
        Erase(b, e);
        return Result::Edited;
    }
    case Key::V:
        if (clipboard && clipboard->CanRead()) {
            m_lastKind = Kind::Other;
            const bool changed = Insert(clipboard->GetText());
            m_lastKind = Kind::Other;
            return changed ? Result::Edited : Result::Ignored;
        }
        return Result::Ignored; // web / terminal: the text arrives as a PasteEvent
    case Key::Z: return (m.shift ? Redo() : Undo()) ? Result::Edited : Result::Ignored;
    case Key::Y: return Redo() ? Result::Edited : Result::Ignored;
    default: return Result::Ignored;
    }
}

} // namespace macro
