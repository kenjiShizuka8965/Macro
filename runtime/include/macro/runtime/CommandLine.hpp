#pragma once
// Command-line configuration of the engine: every host parses its arguments into an EngineConfig through
// this one function, so all MacroEngine programs share the same options and the same --help text.
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Module.hpp"

namespace macro {

struct CommandLineResult {
    enum class Action { Run, ShowHelp, ShowFullHelp, Error } action = Action::Run; ///< ShowFullHelp: --help-all
    std::string message; ///< the error (Action::Error); warnings for ignored options otherwise
};

/// Applies `argv` to `config`. Unknown options are reported in `message` but do not stop the program,
/// so a game can define options of its own. Values are validated (window size 160..16384, threads
/// -1..64, rate 10..1000 Hz, time scale 0..16).
CommandLineResult ParseCommandLine(int argc, const char* const* argv, EngineConfig& config);

/// Every engine option, for --help-all. `program` is the executable name shown in the usage line.
std::string CommandLineHelp(std::string_view program);
/// The engine options most runs need (window, renderer, settings, logging), for --help.
std::string CommandLineCommonHelp();

/// An app's own options on top of the engine's, declared like argparse: Parse takes them out of argv (as
/// "--name value" or "--name=value"), hands the rest to ParseCommandLine and builds one --help text.
///
///   CommandLine cli("vr_lab", "Test scenes for headsets");
///   bool vr = false; float scale = 1;
///   cli.Flag("--vr", "use the headset (OpenXR)", vr)
///      .Option("--vr-scale", "F", "eye resolution scale (0.25..2)", scale, 0.25f, 2.0f);
///   if (const auto exit = cli.Run(argc, argv, config)) { return *exit; } // --help printed, or an error reported
class CommandLine {
public:
    /// Applies a value; false = a bad value (the error names the option and its metavar).
    using Apply = std::function<bool(std::string_view)>;
    explicit CommandLine(std::string program, std::string summary = {});
    CommandLine& Flag(std::string name, std::string help, bool& out);
    CommandLine& Flag(std::string name, std::string help, std::function<void()> apply);
    CommandLine& Option(std::string name, std::string metavar, std::string help, Apply apply);
    CommandLine& Option(std::string name, std::string metavar, std::string help, std::string& out);
    CommandLine& Option(std::string name, std::string metavar, std::string help, int& out, int low, int high);
    CommandLine& Option(std::string name, std::string metavar, std::string help, float& out, float low, float high);
    /// One of `choices` by name; `out` = its index.
    CommandLine& Choice(std::string name, std::vector<std::string> choices, std::string help, int& out);
    /// A bare argument (the first one not starting with '-'); `required`: missing -> an error.
    CommandLine& Positional(std::string metavar, std::string help, std::string& out, bool required = false);
    /// A usage example for --help: the arguments after the program name, and what they do.
    CommandLine& Example(std::string arguments, std::string what);

    CommandLineResult Parse(int argc, const char* const* argv, EngineConfig& config) const;
    /// The app's options and examples, then the common engine options (`full`: every engine option).
    std::string Help(bool full = false) const;
    /// Parse, then: --help prints Help() (exit 0); an error goes to stderr (exit 2); warnings (unknown options) go
    /// to stderr and the program runs (nullopt).
    std::optional<int> Run(int argc, const char* const* argv, EngineConfig& config) const;

private:
    struct Entry { std::string name, metavar, help; Apply apply; bool flag = false, positional = false, required = false; };
    std::string m_program, m_summary;
    std::vector<Entry> m_entries;
    std::vector<std::pair<std::string, std::string>> m_examples;
};

} // namespace macro
