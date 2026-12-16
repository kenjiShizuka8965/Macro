#pragma once
// Dialogue runtime: Yarn Spinner 2-style scripts (a subset of Yarn's syntax, so writers can use its tools and docs),
// for visual novels, NPC conversations and the mascot's scripted layer.
//
//   title: Start
//   ---
//   Ada: Hello, {$name}! #line:greet
//   <<set $met to true>>
//   -> Ask about the engine
//       Ada: It runs on watts, not wishes.
//   -> Leave <<if $met>>
//       <<jump Goodbye>>
//   <<show ada happy>>          // any other command goes to the game
//   ===
//
// Supported: nodes (title / tags headers), lines with "Speaker:" and #tags, {expression} interpolation, options
// (-> with indented bodies and <<if>> conditions), <<set>>, <<declare>>, <<if>> / <<elseif>> / <<else>> / <<endif>>,
// <<jump>>, <<stop>>, <<wait n>> (a command), custom commands, // comments, expressions (numbers, strings, booleans,
// $variables, + - * / %, comparisons, and / or / not, parentheses, visited("Node"), visited_count("Node")).
// Not yet: <<detour>>, line groups (=>), smart variables, markup ([b]...[/b] passes through as text).
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace macro {

using DialogueValue = std::variant<double, std::string, bool>;

struct DialogueEvent {
    enum class Kind : std::uint8_t { Line, Options, Command, End };
    Kind kind = Kind::End;
    std::string speaker, text;             ///< Line (text interpolated; speaker empty for narration)
    std::vector<std::string> tags;         ///< Line / option tags without '#' ("line:greet")
    struct Option { std::string text; std::vector<std::string> tags; bool available = true; };
    std::vector<Option> options;           ///< Options: unavailable ones (failed <<if>>) are listed, greyed out
    std::string command;                   ///< Command name ("show", "wait"...)
    std::vector<std::string> arguments;    ///< Command arguments (interpolated, split on spaces; "quoted text" kept)
};

class DialogueRunner {
public:
    DialogueRunner();
    ~DialogueRunner();
    DialogueRunner(DialogueRunner&&) noexcept;
    DialogueRunner& operator=(DialogueRunner&&) noexcept;

    /// Adds a script's nodes (call for each file). False + errors ("file:line: message") on syntax errors.
    bool Load(std::string_view script, std::string_view fileName = "script");
    const std::vector<std::string>& Errors() const;
    std::vector<std::string> Nodes() const;

    /// Starts at a node (stops any conversation in progress).
    bool Start(std::string_view node);
    /// Runs until the next line, option set, command or the end. After Options, call Choose() before Next().
    DialogueEvent Next();
    bool Choose(std::size_t option);
    bool Running() const;

    /// Variables ("$name"), shared across nodes and conversations; Save / Restore for save games.
    void Set(std::string_view variable, DialogueValue value);
    DialogueValue Get(std::string_view variable) const;
    const std::map<std::string, DialogueValue, std::less<>>& Variables() const;
    std::uint32_t VisitCount(std::string_view node) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

/// A value as display text (numbers without trailing zeros, true / false).
std::string DialogueToString(const DialogueValue& v);

} // namespace macro
