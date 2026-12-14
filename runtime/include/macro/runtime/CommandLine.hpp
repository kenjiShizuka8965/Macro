#pragma once
// Command-line configuration of the engine: every host parses its arguments into an EngineConfig through
// this one function, so all MacroEngine programs share the same options and the same --help text.
#include <string>
#include <string_view>
#include "macro/core/Module.hpp"

namespace macro {

struct CommandLineResult {
    enum class Action { Run, ShowHelp, Error } action = Action::Run;
    std::string message; ///< the error (Action::Error); warnings for ignored options otherwise
};

/// Applies `argv` to `config`. Unknown options are reported in `message` but do not stop the program,
/// so a game can define options of its own. Values are validated (window size 160..16384, threads
/// -1..64, rate 10..1000 Hz, time scale 0..16).
CommandLineResult ParseCommandLine(int argc, const char* const* argv, EngineConfig& config);

/// The option list, for --help. `program` is the executable name shown in the usage line.
std::string CommandLineHelp(std::string_view program);

} // namespace macro
