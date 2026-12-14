#include "macro/core/Subtitles.hpp"

#include <algorithm>

namespace macro {

float Subtitles::ReadingTime(std::string_view text) {
    std::size_t chars = 0;
    for (unsigned char c : text) { chars += (c & 0xC0) != 0x80; } // code points, not bytes
    return std::clamp(1.5f + 0.06f * float(chars), 2.0f, 8.0f);
}

void Subtitles::Push(Line line) {
    m_lines.push_back(std::move(line));
    while (m_lines.size() > std::max<std::size_t>(maxLines, 1)) { m_lines.erase(m_lines.begin()); }
}

void Subtitles::Say(std::string text, std::string speaker, float seconds, Color color) {
    if (mode == Mode::Off || text.empty()) { return; }
    const float t = seconds > 0 ? seconds : ReadingTime(text);
    Push({std::move(text), std::move(speaker), color, false, m_now, m_now + t});
}

void Subtitles::Caption(std::string text, float seconds) {
    if (mode != Mode::DialogueAndSounds || text.empty()) { return; }
    for (Line& l : m_lines) {
        if (l.sound && l.text == text) { l.expires = std::max(l.expires, m_now + seconds); return; }
    }
    Push({std::move(text), {}, Color::FromHex(0xBFD7EAFF), true, m_now, m_now + seconds});
}

void Subtitles::Update(double dtSeconds) {
    m_now += std::max(0.0, dtSeconds);
    std::erase_if(m_lines, [&](const Line& l) { return l.expires <= m_now; });
}

} // namespace macro
