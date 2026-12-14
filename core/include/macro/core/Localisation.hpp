#pragma once
// Localisation with a Fluent subset (Project Fluent, projectfluent.org - the format Firefox and several game engines
// use). Translators write natural sentences; plurals, numbers and variants are handled per language in the file, so
// the code never glues words together:
//
//   # en/menu.ftl
//   -brand = Turbo Racers
//   menu-start = Start
//       .tooltip = Race against five opponents
//   laps-left = { $count ->
//       [one] Final lap!
//      *[other] { $count } laps to go
//   }
//   welcome = Welcome to { -brand }, { $name }!
//
//   loc.Add("en", text);                    // or LoadFolder: game://locale/<lang>/*.ftl
//   loc.SetLanguage("en-GB");               // falls back to "en", then the default language
//   loc.Format("laps-left", {{"count", 3}}) // "3 laps to go"
//   loc.Format("menu-start.tooltip")        // attributes are id.name
//
// Supported: messages, terms (-name), attributes (.name), placeables ({ $var }, { message }, { -term },
// { "literal" }), select expressions on variables and on NUMBER() (plural categories from CLDR for the common
// languages, exact numbers like [0]), NUMBER($x, minimumFractionDigits: 1, maximumFractionDigits: 2), multi-line
// values, comments. Not supported: term arguments, DATETIME, functions of the game's own.
//
// A message that is missing in every language formats as its id (and is reported once in Missing()), so a gap is
// visible in the game instead of an empty string.
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace macro {

class VirtualFileSystem;

/// A variable for Format: a number (plural selection, number formatting) or text.
struct LocArg {
    std::string name;
    std::variant<double, std::string> value;
    LocArg(std::string n, double v) : name(std::move(n)), value(v) {}
    LocArg(std::string n, int v) : name(std::move(n)), value(double(v)) {}
    LocArg(std::string n, std::string v) : name(std::move(n)), value(std::move(v)) {}
    LocArg(std::string n, const char* v) : name(std::move(n)), value(std::string(v)) {}
};

/// CLDR plural category of `n` in `language` ("one", "few", "many", "other", ...): the selector keys a file uses.
std::string_view PluralCategory(std::string_view language, double n);

class Localisation {
public:
    Localisation();
    ~Localisation();
    Localisation(Localisation&&) noexcept;
    Localisation& operator=(Localisation&&) noexcept;

    /// Parses Fluent text into `language`'s bundle (several files per language are fine). Returns the syntax errors
    /// ("line 12: expected '=' after the message id"); entries before and after an error still load.
    std::vector<std::string> Add(std::string_view language, std::string_view fluent);
    /// Every *.ftl in <folder>/<language>/ for every language folder (e.g. game://locale). Returns the errors.
    std::vector<std::string> LoadFolder(VirtualFileSystem& files, std::string_view folderUri);

    /// The language to show ("en-GB"); lookups fall back to its base ("en") and then the default language.
    void SetLanguage(std::string language);
    const std::string& Language() const noexcept { return m_language; }
    void SetDefaultLanguage(std::string language) { m_default = std::move(language); }
    /// Languages with at least one message, sorted.
    std::vector<std::string> Languages() const;

    bool Has(std::string_view id) const;
    std::string Format(std::string_view id, const std::vector<LocArg>& args = {}) const;
    /// Ids that were asked for but exist in no language of the fallback chain.
    const std::vector<std::string>& Missing() const noexcept { return m_missing; }

    struct Bundle; ///< (Localisation.cpp)

private:
    const Bundle* Find(std::string_view language) const;
    std::map<std::string, std::unique_ptr<Bundle>, std::less<>> m_bundles;
    std::string m_language = "en", m_default = "en";
    mutable std::vector<std::string> m_missing;
};

} // namespace macro
