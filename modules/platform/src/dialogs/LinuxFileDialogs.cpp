// Linux / BSD file dialogs through zenity (GNOME, and the desktop portal on Flatpak / Steam Deck) or kdialog (KDE),
// the same tools tinyfiledialogs uses. Started with posix_spawnp and an argument vector - no shell, so a title
// or file name can never be interpreted as a command. Blocking: the game waits while the dialog is open.
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdlib>
#include <string>
#include <vector>
#include "macro/platform/IFileDialogs.hpp"

extern char** environ;

namespace macro {

namespace {

bool OnPath(const char* tool) {
    const char* path = std::getenv("PATH");
    if (!path) { return false; }
    std::string_view rest(path);
    while (!rest.empty()) {
        const auto colon = rest.find(':');
        const std::string dir(rest.substr(0, colon));
        if (!dir.empty() && access((dir + "/" + tool).c_str(), X_OK) == 0) { return true; }
        if (colon == std::string_view::npos) { break; }
        rest.remove_prefix(colon + 1);
    }
    return false;
}

/// Runs argv[0] with the arguments, returns its standard output, or nullopt if it failed / was cancelled.
std::optional<std::string> Run(const std::vector<std::string>& args) {
    int fds[2];
    if (pipe(fds) != 0) { return std::nullopt; }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    std::vector<char*> argv;
    for (const std::string& a : args) { argv.push_back(const_cast<char*>(a.c_str())); }
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    std::string out;
    if (rc == 0) {
        char buf[4096];
        for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) > 0;) { out.append(buf, static_cast<std::size_t>(n)); }
    }
    close(fds[0]);
    if (rc != 0) { return std::nullopt; }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { return std::nullopt; } // 1 = cancelled
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) { out.pop_back(); }
    return out;
}

std::string BaseName(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

class LinuxFileDialogs final : public IFileDialogBackend {
public:
    LinuxFileDialogs() : m_zenity(OnPath("zenity")), m_kdialog(!m_zenity && OnPath("kdialog")) {}
    bool Available() const override {
        return (m_zenity || m_kdialog) && (std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY"));
    }

    void Open(const OpenFileOptions& o, std::function<void(std::vector<ChosenFile>)> done) override {
        std::vector<std::string> args;
        if (m_zenity) {
            args = {"zenity", "--file-selection", "--title=" + o.title};
            if (o.multiple) { args.insert(args.end(), {"--multiple", "--separator=\n"}); }
            AddZenityFilters(args, o.filters);
        } else {
            args = {"kdialog", "--title", o.title};
            if (o.multiple) { args.insert(args.end(), {"--multiple", "--separate-output"}); }
            args.insert(args.end(), {"--getopenfilename", ".", KdeFilter(o.filters)});
        }
        std::vector<ChosenFile> chosen;
        if (const auto out = Run(args)) {
            std::string_view rest(*out);
            while (!rest.empty()) {
                const auto nl = rest.find('\n');
                std::string line(rest.substr(0, nl));
                if (!line.empty()) { chosen.push_back({BaseName(line), line, {}}); }
                if (nl == std::string_view::npos) { break; }
                rest.remove_prefix(nl + 1);
            }
        }
        done(std::move(chosen));
    }

    void Save(const SaveFileOptions& o, std::function<void(std::optional<ChosenFile>)> done) override {
        std::vector<std::string> args;
        if (m_zenity) {
            args = {"zenity", "--file-selection", "--save", "--confirm-overwrite", "--title=" + o.title};
            if (!o.suggestedName.empty()) { args.push_back("--filename=" + o.suggestedName); }
            AddZenityFilters(args, o.filters);
        } else {
            args = {"kdialog", "--title", o.title, "--getsavefilename", o.suggestedName.empty() ? "." : o.suggestedName, KdeFilter(o.filters)};
        }
        const auto out = Run(args);
        if (out && !out->empty()) { done(ChosenFile{BaseName(*out), *out, {}}); } else { done(std::nullopt); }
    }

private:
    static void AddZenityFilters(std::vector<std::string>& args, const std::vector<FileFilter>& filters) {
        for (const FileFilter& f : filters) {
            std::string spec = "--file-filter=" + f.name + " |";
            for (const std::string& e : f.extensions) { spec += " *." + e; }
            args.push_back(spec);
        }
    }
    static std::string KdeFilter(const std::vector<FileFilter>& filters) { // "Name (*.a *.b)\nOther (*.c)"
        std::string spec;
        for (const FileFilter& f : filters) {
            if (!spec.empty()) { spec += '\n'; }
            spec += f.name + " (";
            for (std::size_t i = 0; i < f.extensions.size(); ++i) { spec += (i ? " *." : "*.") + f.extensions[i]; }
            spec += ')';
        }
        return spec;
    }

    bool m_zenity, m_kdialog;
};

} // namespace

std::unique_ptr<IFileDialogBackend> CreateDefaultFileDialogBackend() { return std::make_unique<LinuxFileDialogs>(); }

} // namespace macro
