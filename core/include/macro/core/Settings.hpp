#pragma once
// Engine settings: every built-in setting described once (key, label, range, default, when it applies), so a game's
// options menu is built from data instead of hand-written per setting. The engine and its modules define their
// settings in Initialize; a game shows the categories it wants and may define its own settings the same way.
//
//   ctx.settings->Define({.key = "audio.music", .label = "Music volume", .category = "Audio",
//                         .kind = SettingKind::Number, .defaultValue = 80, .min = 0, .max = 100, .step = 5, .unit = "%"});
//   ctx.settings->Set("audio.music", 60);          // clamped + snapped, saved, SettingChangedEvent published
//   float v = ctx.settings->Get("audio.music");
//
// Values are numbers: toggles are 0/1, choices are the index into `choices` (saved by name, so reordering choices
// keeps saved files valid). Saved in config://settings.txt ("key = value", only values that differ from the
// default). A value given on the command line (--renderer vulkan) wins for that run and is not saved.
// Restart settings take effect on the next start; RestartPending() tells a menu to say so.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/NonCopyable.hpp"

namespace macro {

class EventBus;

enum class SettingKind : std::uint8_t { Toggle, Number, Choice };
enum class SettingApply : std::uint8_t { Live, Restart };

struct SettingInfo {
    std::string key;      ///< "display.mode" - category prefix + name
    std::string label;    ///< "Display mode"
    std::string category; ///< "Display", "Graphics", "Audio", "Performance" - menus group by this
    std::string help;     ///< one line for a tooltip
    SettingKind kind = SettingKind::Toggle;
    SettingApply apply = SettingApply::Live;
    double defaultValue = 0, min = 0, max = 1, step = 1;
    std::vector<std::string> choices; ///< Choice: display names (also the saved names)
    std::string unit;                 ///< Number: "%", "fps", ...
    /// Number: the values the arrow keys / gamepad step through instead of `step` (ascending), for scales where
    /// even steps are wrong - a frame-rate cap goes 0 (off) -> 30 -> 60 -> ..., not 0 -> 1 fps.
    std::vector<double> stops;
    std::string zeroText; ///< Number: shown instead of "0 unit" when 0 means something else ("Unlimited", "Auto")
};

/// Published when a setting's effective value changes (Set, or a definition picking up a saved value).
struct SettingChangedEvent {
    std::string_view key;
    double value = 0;
};

class Settings : public NonCopyable {
public:
    explicit Settings(EventBus* events = nullptr) : m_events(events) {}
    void SetEventBus(EventBus* events) noexcept { m_events = events; }

    /// Adds a setting (the first definition of a key wins; later ones are ignored and return false). Its value is the
    /// command-line override, else the saved value, else the default.
    bool Define(SettingInfo info);
    bool Has(std::string_view key) const noexcept { return Find(key) != nullptr; }
    const SettingInfo* Info(std::string_view key) const noexcept;
    /// Effective value (the default of an unknown key is 0).
    double Get(std::string_view key) const noexcept;
    bool GetBool(std::string_view key) const noexcept { return Get(key) != 0.0; }
    /// Choice settings: the chosen name ("" when not a choice).
    std::string_view GetChoice(std::string_view key) const noexcept;
    /// User change: clamped to the range, snapped to the step, saved, event published. False for unknown keys.
    bool Set(std::string_view key, double value);
    /// Choice by name (case-insensitive).
    bool SetChoice(std::string_view key, std::string_view name);
    /// Choice settings whose options come and go (audio devices, displays): replaces the list. The user's choice is
    /// kept by name; when it is missing (a microphone unplugged) the default is used until it comes back, and the
    /// preference stays saved. Publishes SettingChangedEvent when the effective choice changes.
    bool SetChoices(std::string_view key, std::vector<std::string> choices);
    /// Back to the default (and forgotten in the saved file).
    bool Reset(std::string_view key);
    /// Command line: the value for this run only, never saved. Works before or after Define.
    void Override(std::string_view key, std::string_view text);
    bool IsOverridden(std::string_view key) const noexcept;

    /// Keys in definition order (menus show them in this order within a category).
    std::vector<const SettingInfo*> All() const;
    std::vector<const SettingInfo*> InCategory(std::string_view category) const;
    /// Some Restart setting differs from the value this run started with.
    bool RestartPending() const noexcept;
    /// "Off"/"On", "75 %", "Vulkan": the value as a menu shows it.
    std::string Describe(std::string_view key) const;
    /// Every setting as a table for people (--list-settings): by category, the key, what --set takes, the current
    /// value (marked when --set overrides it or it needs a restart) and the help line.
    std::string Listing() const;

    void Load(std::string_view text);
    std::string Save() const;
    /// Changed since the last Save() (the engine writes the file at the end of a frame).
    bool Dirty() const noexcept { return m_dirty; }

private:
    struct Entry {
        SettingInfo info;
        double value = 0;              ///< effective
        std::optional<double> saved;   ///< the user's value (saved file)
        double startValue = 0;         ///< at definition (Restart settings)
        bool overridden = false;
        std::string missingChoice;     ///< Choice: the user's saved choice while it is not among the choices
    };
    struct Pending {
        std::string key, text;
    };
    Entry* Find(std::string_view key) noexcept;
    const Entry* Find(std::string_view key) const noexcept;
    double Normalise(const SettingInfo& info, double value) const noexcept;
    std::optional<double> Parse(const SettingInfo& info, std::string_view text) const;
    void Publish(const Entry& e);

    EventBus* m_events = nullptr;
    std::vector<Entry> m_entries;
    std::vector<Pending> m_loaded;    ///< saved values for keys not defined yet
    std::vector<Pending> m_overrides; ///< command-line values for keys not defined yet
    bool m_dirty = false;
};

} // namespace macro
