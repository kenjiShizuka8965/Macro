#pragma once
// Scenes without code: a dialogue script (Yarn, core/Dialogue.hpp) played on an HTML page (the stage). Lines go into
// the say box, options become buttons, and the script's commands drive the page's elements and timeline.
//
//   stage (HTML):                                   script (.yarn):
//   <img id="bg" src="park.png" begin="indefinite">  <<scene bg>>
//   <img id="alice" src="alice.png"                  <<show alice happy at left>>
//        data-happy="alice-happy.png" exit="0.3s">   Alice: Lovely day!
//   <audio id="birds" src="birds.ogg" loop>          <<play birds>>
//   <video id="flash" src="flashback.mp4">           <<play flash>>  <<wait flash>>
//   <div id="say"><b id="say-name"></b>              -> Stay
//        <p id="say-text"></p></div>                     <<hide alice>>
//   <div id="choices"></div>                         -> Leave
//                                                         <<jump Leave>>
// Commands:
//   show ID [WORD...] [at POSITION]  starts ID; each WORD swaps its src to data-WORD when the element has one, else
//                                    becomes its expression class (replacing the last one); POSITION its position class
//   hide ID | scene ID               ends ID | ends everything shown so far, then shows ID
//   play | pause | stop ID, seek ID S, volume ID V, mute | unmute ID, loop ID on|off, begin | end ID, restart
//   wait SECONDS | wait ID | wait click   (ID: until it ends or its media finishes)
//   class ID add|remove|toggle NAME, text ID "words"
// Anything else goes to `onCommand` (the game's own commands). The say box gets action "advance" and the option
// buttons "choose:N": UiActionEvent / HandleAction feed them back.
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Dialogue.hpp"
#include "macro/ui/Ui.hpp"

namespace macro::ui {

class ScenePlayer {
public:
    ScenePlayer(DialogueRunner& runner, Document& stage);
    /// Starts the script at `node` (the say box and choices hide until needed).
    bool Start(std::string_view node);
    /// Runs the script until it waits (a line to read, options, a wait command). Call once a frame, after the
    /// stage's UpdateMedia.
    void Update(float dt);
    /// A timeline event of the stage (UiScreens::TakeTimelineEvents / Document::TakeTimelineEvents): ends "wait ID".
    void Notify(const Document::TimelineEvent& event);
    /// "advance" (the next line) or "choose:N"; false if it is not the player's.
    bool HandleAction(std::string_view action);
    bool Running() const noexcept { return m_state != State::Done; }
    /// Commands the stage did not know: return true when handled (else they are listed in Unhandled()).
    std::function<bool(const DialogueEvent&)> onCommand;
    const std::vector<std::string>& Unhandled() const noexcept { return m_unhandled; }
    /// What the script waits for now: "", "line", "options", "seconds", "element", "click", "done".
    std::string_view Waiting() const noexcept;

private:
    enum class State : std::uint8_t { Run, Line, Options, Seconds, Element, Click, Done };
    void Step();
    void Command(const DialogueEvent& e);
    void SetText(std::string_view id, std::string_view text);
    void ShowBox(std::string_view id, bool show);
    NodeId Choice(std::size_t index);
    DialogueRunner& m_runner;
    Document& m_doc;
    State m_state = State::Done;
    double m_waitUntil = 0;
    std::string m_waitFor;
    std::vector<NodeId> m_choices;                 ///< option buttons made so far (reused)
    std::size_t m_optionCount = 0;
    std::map<NodeId, std::string> m_expression, m_position; ///< the class `show` set last on each element
    std::vector<NodeId> m_shown;                   ///< shown by `show` / `scene` (scene ends them)
    std::vector<std::string> m_unhandled;
};

} // namespace macro::ui
