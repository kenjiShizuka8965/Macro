#pragma once
// Subtitles and sound captions (accessibility). Games queue lines; the render module draws them at the bottom of
// the screen in the player's chosen size and background; settings: accessibility.subtitles / .subtitleSize /
// .subtitleBackground.
//
//   ctx.subtitles->Say(ctx.localisation->Format("intro-1"), "Coach");  // dialogue (shown unless subtitles are off)
//   ctx.subtitles->Caption("[engine roars]");                          // a sound (shown with "Dialogue + sounds")
//
// Sounds caption themselves: playing game://sounds/crash.wav shows the Fluent message "sound-crash" when the
// game's locale defines it (so captions are translated like everything else).
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math.hpp"

namespace macro {

class Subtitles {
public:
    enum class Mode : std::uint8_t { Off, Dialogue, DialogueAndSounds };
    struct Line {
        std::string text, speaker;
        Color color = Color::White();
        bool sound = false;
        double shown = 0.0, expires = 0.0;
    };

    Mode mode = Mode::Dialogue;
    float scale = 1.0f;       ///< text size multiplier (accessibility.subtitleSize)
    float background = 0.6f;  ///< backdrop opacity 0..1 (accessibility.subtitleBackground)
    std::size_t maxLines = 3; ///< oldest lines give way

    /// Dialogue. seconds <= 0: reading time from the length (1.5 s + 60 ms per character, 2..8 s).
    void Say(std::string text, std::string speaker = {}, float seconds = 0.0f, Color color = Color::White());
    /// A sound caption ("[tyres screech]"). The same text again just extends the one on screen.
    void Caption(std::string text, float seconds = 2.0f);
    void Clear() noexcept { m_lines.clear(); }

    /// Advances the clock (real seconds; the engine calls this every frame) and drops expired lines.
    void Update(double dtSeconds);
    /// Lines to show now (oldest first), already filtered by `mode`.
    std::span<const Line> Visible() const noexcept { return m_lines; }
    double Now() const noexcept { return m_now; }

    static float ReadingTime(std::string_view text);

private:
    void Push(Line line);
    std::vector<Line> m_lines;
    double m_now = 0.0;
};

} // namespace macro
