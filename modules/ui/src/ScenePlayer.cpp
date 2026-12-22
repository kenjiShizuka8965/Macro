#include "macro/ui/ScenePlayer.hpp"
#include <algorithm>
#include <cstdlib>

namespace macro::ui {

ScenePlayer::ScenePlayer(DialogueRunner& runner, Document& stage) : m_runner(runner), m_doc(stage) {}

bool ScenePlayer::Start(std::string_view node) {
    if (!m_runner.Start(node)) { m_state = State::Done; return false; }
    ShowBox("say", false), ShowBox("choices", false);
    if (const NodeId say = m_doc.FindById("say"); say != kNoNode) { m_doc[say].action = "advance", m_doc[say].focusable = true; }
    m_state = State::Run;
    return true;
}

std::string_view ScenePlayer::Waiting() const noexcept {
    switch (m_state) {
        case State::Run: return "";
        case State::Line: return "line";
        case State::Options: return "options";
        case State::Seconds: return "seconds";
        case State::Element: return "element";
        case State::Click: return "click";
        case State::Done: return "done";
    }
    return "";
}

void ScenePlayer::Update(float dt) {
    (void)dt;
    if (m_state == State::Seconds && m_doc.TimelineTime() >= m_waitUntil) { m_state = State::Run; }
    Step();
}

void ScenePlayer::Notify(const Document::TimelineEvent& e) {
    if (m_state == State::Element && e.id == m_waitFor && (e.kind == "end" || e.kind == "ended" || e.kind == "error")) { m_state = State::Run; }
}

bool ScenePlayer::HandleAction(std::string_view action) {
    if (action == "advance") {
        if (m_state == State::Line || m_state == State::Click) { m_state = State::Run; } // (the next line refills the box; options / the end hide it)
        return true;
    }
    if (action.starts_with("choose:")) {
        if (m_state != State::Options) { return true; }
        const std::size_t i = std::size_t(std::atoi(std::string(action.substr(7)).c_str()));
        if (i >= m_optionCount || !m_runner.Choose(i)) { return true; }
        ShowBox("choices", false);
        for (std::size_t k = 0; k < m_optionCount; ++k) { m_doc.End(m_choices[k]); }
        m_state = State::Run;
        return true;
    }
    return false;
}

void ScenePlayer::Step() {
    for (int guard = 0; guard < 256 && m_state == State::Run; ++guard) { // commands run back to back until something waits
        const DialogueEvent e = m_runner.Next();
        switch (e.kind) {
            case DialogueEvent::Kind::Line:
                SetText("say-name", e.speaker), SetText("say-text", e.text);
                if (const NodeId name = m_doc.FindById("say-name"); name != kNoNode) { // (narration: no name plate)
                    if (e.speaker.empty()) { m_doc.End(name); } else { m_doc.Begin(name); }
                }
                ShowBox("say", true);
                if (const NodeId say = m_doc.FindById("say"); say != kNoNode) { m_doc.SetFocus(say); } // (Enter / A advances)
                m_state = State::Line;
                break;
            case DialogueEvent::Kind::Options: {
                ShowBox("say", false);
                m_optionCount = e.options.size();
                for (std::size_t k = 0; k < e.options.size(); ++k) {
                    const NodeId b = Choice(k);
                    if (b == kNoNode) { continue; }
                    m_doc.Begin(b);
                    Node& n = m_doc[b];
                    n.action = e.options[k].available ? "choose:" + std::to_string(k) : std::string();
                    n.focusable = e.options[k].available;
                    n.classes.clear();
                    for (std::string_view w : {std::string_view("choice"), e.options[k].available ? std::string_view() : std::string_view("unavailable")}) {
                        if (!w.empty()) { n.classes.emplace_back(w); }
                    }
                    SetText(n.id, e.options[k].text);
                }
                for (std::size_t k = e.options.size(); k < m_choices.size(); ++k) { m_doc.End(m_choices[k]); }
                ShowBox("choices", true);
                if (!m_choices.empty()) { m_doc.SetFocus(m_choices[0]); }
                m_state = State::Options;
                break;
            }
            case DialogueEvent::Kind::Command: Command(e); break;
            case DialogueEvent::Kind::End:
                ShowBox("say", false), ShowBox("choices", false);
                m_state = State::Done;
                break;
        }
    }
}

void ScenePlayer::Command(const DialogueEvent& e) {
    const auto& a = e.arguments;
    const std::string& c = e.command;
    auto id = [&](std::size_t i) { return i < a.size() ? m_doc.FindById(a[i]) : kNoNode; };
    if ((c == "show" || c == "scene") && !a.empty()) {
        if (c == "scene") { for (NodeId s : m_shown) { m_doc.End(s); } m_shown.clear(); }
        const NodeId n = id(0);
        if (n == kNoNode) { m_unhandled.push_back(c + " " + a[0] + ": no such element"); return; }
        for (std::size_t i = 1; i < a.size(); ++i) {
            if (a[i] == "at" && i + 1 < a.size()) { // position class
                auto& cls = m_doc[n].classes;
                if (auto it = m_position.find(n); it != m_position.end()) { std::erase(cls, it->second); }
                cls.push_back(a[i + 1]), m_position[n] = a[i + 1];
                ++i;
                continue;
            }
            std::string swap; // data-WORD: another picture of the same element
            for (const auto& [k, v] : m_doc[n].attributes) { if (k == "data-" + a[i]) { swap = v; } }
            if (!swap.empty()) {
                if (m_doc[n].src != swap) { m_doc[n].src = swap, m_doc[n].image = {}; } // (UiModule loads it)
            } else {
                auto& cls = m_doc[n].classes;
                if (auto it = m_expression.find(n); it != m_expression.end()) { std::erase(cls, it->second); }
                cls.push_back(a[i]), m_expression[n] = a[i];
            }
        }
        const bool active = m_doc[n].media && m_doc[n].media->active && !m_doc[n].media->exiting;
        if (!active) { m_doc.Begin(n); }
        if (std::find(m_shown.begin(), m_shown.end(), n) == m_shown.end()) { m_shown.push_back(n); }
        return;
    }
    if (c == "hide" && !a.empty()) {
        if (const NodeId n = id(0); n != kNoNode) { m_doc.End(n), std::erase(m_shown, n); }
        else { m_unhandled.push_back("hide " + a[0] + ": no such element"); }
        return;
    }
    if (c == "wait") {
        if (a.empty() || a[0] == "click") { m_state = State::Click; return; }
        char* end = nullptr;
        const double s = std::strtod(a[0].c_str(), &end);
        if (end && *end == '\0' && !a[0].empty()) { m_waitUntil = m_doc.TimelineTime() + s, m_state = State::Seconds; return; }
        if (std::string_view(end ? end : "") == "s" && end != a[0].c_str()) { m_waitUntil = m_doc.TimelineTime() + s, m_state = State::Seconds; return; }
        const NodeId n = id(0);
        if (n == kNoNode) { m_unhandled.push_back("wait " + a[0] + ": no such element"); return; }
        const auto& m = m_doc[n].media;
        if (m && ((m->timed && m->endAt >= 0) || m->ended || !m->error.empty())) { return; } // (already over)
        m_waitFor = a[0], m_state = State::Element;
        return;
    }
    if (c == "class" && a.size() >= 3) {
        const NodeId n = id(0);
        if (n == kNoNode) { m_unhandled.push_back("class " + a[0] + ": no such element"); return; }
        auto& cls = m_doc[n].classes;
        const bool has = std::find(cls.begin(), cls.end(), a[2]) != cls.end();
        if ((a[1] == "add" || (a[1] == "toggle" && !has)) && !has) { cls.push_back(a[2]); }
        else if (a[1] == "remove" || a[1] == "toggle") { std::erase(cls, a[2]); }
        return;
    }
    if (c == "text" && a.size() >= 2) {
        std::string t;
        for (std::size_t i = 1; i < a.size(); ++i) { t += (i > 1 ? " " : "") + a[i]; }
        SetText(a[0], t);
        return;
    }
    std::string line = c;
    for (const std::string& s : a) { line += " " + s; }
    if (m_doc.Command(line)) { return; } // play / pause / stop / seek / volume / mute / unmute / loop / begin / end / restart
    if (onCommand && onCommand(e)) { return; }
    m_unhandled.push_back(line);
}

void ScenePlayer::SetText(std::string_view id, std::string_view text) {
    const NodeId n = m_doc.FindById(id);
    if (n == kNoNode) { return; }
    if (!m_doc.StandardsMode()) { m_doc[n].text = std::string(text); return; }
    for (NodeId c : m_doc[n].children) { // standards mode: the text lives in a #text child
        if (m_doc[c].tag == "#text") { m_doc[c].text = std::string(text); return; }
    }
    m_doc.Add(n, "#text", std::string(text));
}

void ScenePlayer::ShowBox(std::string_view id, bool show) {
    const NodeId n = m_doc.FindById(id);
    if (n == kNoNode) { return; }
    const auto& m = m_doc[n].media;
    const bool active = !m || (m->active && !m->exiting);
    if (show && !active) { m_doc.Begin(n); }
    if (!show && active) { m_doc.End(n); }
}

NodeId ScenePlayer::Choice(std::size_t index) {
    const NodeId box = m_doc.FindById("choices");
    if (box == kNoNode) { return kNoNode; }
    while (m_choices.size() <= index) {
        const NodeId b = m_doc.Add(box, "button");
        m_doc[b].id = "choice-" + std::to_string(m_choices.size());
        m_choices.push_back(b);
    }
    return m_choices[index];
}

} // namespace macro::ui
