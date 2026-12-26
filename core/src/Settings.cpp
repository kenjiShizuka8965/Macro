#include "macro/core/Settings.hpp"
#include "macro/core/Strings.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include "macro/core/Events.hpp"

namespace macro {

namespace {


bool SameText(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) { return false; }
    }
    return true;
}

std::string Number(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), "%g", v);
    return text;
}

} // namespace

Settings::Entry* Settings::Find(std::string_view key) noexcept {
    const auto it = m_index.find(key);
    return it == m_index.end() ? nullptr : &m_entries[it->second];
}

std::int64_t Settings::GetInt(std::string_view key) const noexcept { return std::int64_t(std::llround(Get(key))); }

const Settings::Entry* Settings::Find(std::string_view key) const noexcept { return const_cast<Settings*>(this)->Find(key); }

double Settings::Normalise(const SettingInfo& info, double value) const noexcept {
    if (!std::isfinite(value)) { value = info.defaultValue; }
    switch (info.kind) {
        case SettingKind::Toggle: return value != 0.0 ? 1.0 : 0.0;
        case SettingKind::Choice: {
            if (info.choices.empty()) { return 0.0; }
            return std::clamp(std::round(value), 0.0, double(info.choices.size() - 1));
        }
        case SettingKind::Text: return 0.0;
        case SettingKind::Integer: {
            const double step = info.step >= 1 ? std::round(info.step) : 1.0;
            const double lo = std::ceil(info.min), hi = std::floor(info.max);
            value = std::clamp(value, lo, hi);
            return std::clamp(lo + std::round((value - lo) / step) * step, lo, hi);
        }
        case SettingKind::Number: {
            value = std::clamp(value, info.min, info.max);
            if (info.step > 0) { value = std::clamp(info.min + std::round((value - info.min) / info.step) * info.step, info.min, info.max); }
            return value;
        }
    }
    return value;
}

std::optional<double> Settings::Parse(const SettingInfo& info, std::string_view text) const {
    text = TrimAscii(text);
    if (info.kind == SettingKind::Text) { return 0.0; } // (any text: the string is kept apart)
    if (info.kind == SettingKind::Choice) {
        for (std::size_t i = 0; i < info.choices.size(); ++i) {
            if (SameText(text, info.choices[i])) { return double(i); }
        }
    }
    if (info.kind == SettingKind::Toggle) {
        if (SameText(text, "on") || SameText(text, "true") || SameText(text, "yes")) { return 1.0; }
        if (SameText(text, "off") || SameText(text, "false") || SameText(text, "no")) { return 0.0; }
    }
    double v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc() || end != text.data() + text.size() || !std::isfinite(v)) { return std::nullopt; }
    return v;
}

void Settings::Publish(const Entry& e) {
    if (m_events) { m_events->Publish(SettingChangedEvent{e.info.key, e.value}); }
}

bool Settings::Define(SettingInfo info) {
    if (info.key.empty() || Find(info.key)) { return false; }
    Entry e;
    e.info = std::move(info);
    e.info.defaultValue = Normalise(e.info, e.info.defaultValue);
    e.value = e.info.defaultValue;
    e.text = e.info.defaultText;
    for (const Pending& p : m_loaded) {
        if (p.key == e.info.key && e.info.kind == SettingKind::Text) { e.savedText = p.text, e.text = p.text; continue; }
        if (p.key == e.info.key) {
            if (auto v = Parse(e.info, p.text)) { e.saved = Normalise(e.info, *v), e.value = *e.saved; }
            else if (e.info.kind == SettingKind::Choice) { e.missingChoice = p.text; } // e.g. a device not plugged in yet
        }
    }
    for (const Pending& p : m_overrides) {
        if (p.key == e.info.key && e.info.kind == SettingKind::Text) { e.text = p.text, e.overridden = true; continue; }
        if (p.key == e.info.key) {
            if (auto v = Parse(e.info, p.text)) { e.value = Normalise(e.info, *v), e.overridden = true; }
        }
    }
    e.startValue = e.value, e.startText = e.text;
    m_index.emplace(e.info.key, m_entries.size());
    m_entries.push_back(std::move(e));
    return true;
}

const SettingInfo* Settings::Info(std::string_view key) const noexcept {
    const Entry* e = Find(key);
    return e ? &e->info : nullptr;
}

double Settings::Get(std::string_view key) const noexcept {
    const Entry* e = Find(key);
    return e ? e->value : 0.0;
}

std::string_view Settings::GetChoice(std::string_view key) const noexcept {
    const Entry* e = Find(key);
    if (!e || e->info.kind != SettingKind::Choice || e->info.choices.empty()) { return {}; }
    return e->info.choices[std::size_t(e->value)];
}

const std::string& Settings::GetText(std::string_view key) const noexcept {
    static const std::string kEmpty;
    const Entry* e = Find(key);
    return e && e->info.kind == SettingKind::Text ? e->text : kEmpty;
}

bool Settings::SetText(std::string_view key, std::string_view text) {
    Entry* e = Find(key);
    if (!e || e->info.kind != SettingKind::Text) { return false; }
    const bool changed = text != e->text;
    e->text = std::string(text), e->overridden = false;
    e->savedText = e->text == e->info.defaultText ? std::nullopt : std::optional<std::string>(e->text);
    m_dirty = true;
    if (changed) { Publish(*e); }
    return true;
}

bool Settings::Set(std::string_view key, double value) {
    Entry* e = Find(key);
    if (!e) { return false; }
    value = Normalise(e->info, value);
    const bool changed = value != e->value;
    e->value = value;
    e->overridden = false; // the user chose it in a menu: that is the value now, and it is saved
    e->missingChoice.clear();
    e->saved = value == e->info.defaultValue ? std::nullopt : std::optional<double>(value);
    m_dirty = true;
    if (changed) { Publish(*e); }
    return true;
}

bool Settings::SetChoices(std::string_view key, std::vector<std::string> choices) {
    Entry* e = Find(key);
    if (!e || e->info.kind != SettingKind::Choice || choices.empty()) { return false; }
    const std::string before = std::string(GetChoice(key));
    // The user's preference by name: the saved choice, or the one remembered while it was missing.
    std::string preferred = !e->missingChoice.empty() ? e->missingChoice : e->saved && std::size_t(*e->saved) < e->info.choices.size() ? e->info.choices[std::size_t(*e->saved)] : std::string();
    const std::string defaultName = std::size_t(e->info.defaultValue) < e->info.choices.size() ? e->info.choices[std::size_t(e->info.defaultValue)] : std::string(); // (no options yet)
    e->info.choices = std::move(choices);
    double defaultIndex = 0;
    for (std::size_t i = 0; i < e->info.choices.size(); ++i) {
        if (SameText(e->info.choices[i], defaultName)) { defaultIndex = double(i); }
    }
    e->info.defaultValue = defaultIndex;
    e->missingChoice.clear();
    if (!preferred.empty()) {
        const auto found = Parse(e->info, preferred);
        if (found) { e->saved = *found; }
        else { e->saved.reset(), e->missingChoice = preferred; } // keep wanting it; use the default meanwhile
    }
    if (!e->overridden) { e->value = e->saved ? *e->saved : defaultIndex; }
    e->value = Normalise(e->info, e->value);
    if (GetChoice(key) != before) { Publish(*e); }
    return true;
}

bool Settings::SetChoice(std::string_view key, std::string_view name) {
    const Entry* e = Find(key);
    if (!e) { return false; }
    const auto v = Parse(e->info, name);
    return v && Set(key, *v);
}

bool Settings::Reset(std::string_view key) {
    const Entry* e = Find(key);
    return e && Set(key, e->info.defaultValue);
}

void Settings::Override(std::string_view key, std::string_view text) {
    if (Entry* e = Find(key)) {
        if (e->info.kind == SettingKind::Text) {
            const bool changed = TrimAscii(text) != e->text;
            e->text = std::string(TrimAscii(text)), e->overridden = true;
            if (changed) { Publish(*e); }
            return;
        }
        if (auto v = Parse(e->info, text)) {
            const double value = Normalise(e->info, *v);
            const bool changed = value != e->value;
            e->value = value, e->overridden = true;
            if (changed) { Publish(*e); }
        }
        return;
    }
    std::erase_if(m_overrides, [&](const Pending& p) { return p.key == key; });
    m_overrides.push_back({std::string(key), std::string(text)});
}

bool Settings::IsOverridden(std::string_view key) const noexcept {
    const Entry* e = Find(key);
    if (e) { return e->overridden; }
    return std::any_of(m_overrides.begin(), m_overrides.end(), [&](const Pending& p) { return p.key == key; });
}

std::vector<const SettingInfo*> Settings::All() const {
    std::vector<const SettingInfo*> out;
    for (const Entry& e : m_entries) { out.push_back(&e.info); }
    return out;
}

std::vector<const SettingInfo*> Settings::InCategory(std::string_view category) const {
    std::vector<const SettingInfo*> out;
    for (const Entry& e : m_entries) {
        if (e.info.category == category) { out.push_back(&e.info); }
    }
    return out;
}

bool Settings::RestartPending() const noexcept {
    for (const Entry& e : m_entries) {
        if (e.info.apply == SettingApply::Restart && e.saved.value_or(e.info.defaultValue) != e.startValue && !e.overridden) { return true; }
        if (e.info.apply == SettingApply::Restart && e.info.kind == SettingKind::Text && e.savedText.value_or(e.info.defaultText) != e.startText && !e.overridden) { return true; }
    }
    return false;
}

std::string Settings::Describe(std::string_view key) const {
    const Entry* e = Find(key);
    if (!e) { return {}; }
    switch (e->info.kind) {
        case SettingKind::Toggle: return e->value != 0.0 ? "On" : "Off";
        case SettingKind::Choice: return std::string(GetChoice(key));
        case SettingKind::Text: return e->text.empty() ? "(none)" : e->text;
        case SettingKind::Integer:
        case SettingKind::Number:
            if (e->value == 0.0 && !e->info.zeroText.empty()) { return e->info.zeroText; }
            return e->info.unit.empty() ? Number(e->value) : Number(e->value) + " " + e->info.unit;
    }
    return {};
}

std::string Settings::Listing() const {
    std::vector<const SettingInfo*> all = All();
    std::stable_sort(all.begin(), all.end(), [](const SettingInfo* a, const SettingInfo* b) { return a->category < b->category; });
    std::string out, category = "\x01";
    for (const SettingInfo* info : all) {
        if (info->category != category) {
            category = info->category;
            out += (out.empty() ? "" : "\n") + (category.empty() ? std::string("Other") : category) + "\n";
        }
        std::string values; // what --set KEY=... takes
        switch (info->kind) {
            case SettingKind::Toggle: values = "on|off"; break;
            case SettingKind::Choice:
                for (const std::string& c : info->choices) { values += (values.empty() ? "" : "|") + c; }
                if (values.size() > 90 && info->choices.size() > 2) { // device lists: the first two and a count
                    values = info->choices[0] + "|" + info->choices[1] + "|... (" + std::to_string(info->choices.size()) + " choices, see the settings menu)";
                }
                break;
            case SettingKind::Text: values = "text"; break;
            case SettingKind::Integer:
            case SettingKind::Number: values = Number(info->min) + ".." + Number(info->max) + (info->unit.empty() ? "" : " " + info->unit); break;
        }
        std::string line = "  " + info->key;
        line += std::string(line.size() < 36 ? 36 - line.size() : 1, ' ') + Describe(info->key);
        if (IsOverridden(info->key)) { line += " (--set)"; }
        out += line + "\n      " + values + (info->apply == SettingApply::Restart ? "  (needs a restart)" : "") + (info->help.empty() ? "" : "  - " + info->help) + "\n";
    }
    if (!out.empty()) { out += "\nChange one for a run: --set KEY=VALUE (e.g. --set audio.music=50). Saved choices live in config://settings.txt.\n"; }
    return out;
}

void Settings::Load(std::string_view text) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) { end = text.size(); }
        const std::string_view line = TrimAscii(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line.front() == '#') { continue; }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) { continue; }
        const std::string key(TrimAscii(line.substr(0, eq)));
        const std::string value(TrimAscii(line.substr(eq + 1)));
        if (key.empty()) { continue; }
        std::erase_if(m_loaded, [&](const Pending& p) { return p.key == key; });
        m_loaded.push_back({key, value});
        if (Entry* e = Find(key); e && e->info.kind == SettingKind::Text) {
            e->savedText = value;
            if (!e->overridden && value != e->text) { e->text = value, Publish(*e); }
        } else if (e) {
            if (auto v = Parse(e->info, value)) {
                e->saved = Normalise(e->info, *v);
                if (!e->overridden && *e->saved != e->value) {
                    e->value = *e->saved;
                    Publish(*e);
                }
            }
        }
    }
}

std::string Settings::Save() const {
    std::string out = "# Engine settings (changed in the game's options or edited here). Only values that differ from the\n"
                      "# default are listed; delete a line to go back to the default.\n";
    std::vector<std::string> written;
    for (const Entry& e : m_entries) {
        if (e.info.kind == SettingKind::Text) {
            if (e.savedText) { out += e.info.key + " = " + *e.savedText + "\n", written.push_back(e.info.key); }
            continue;
        }
        if (!e.missingChoice.empty()) { out += e.info.key + " = " + e.missingChoice + "\n", written.push_back(e.info.key); continue; }
        if (!e.saved) { continue; }
        out += e.info.key + " = ";
        out += e.info.kind == SettingKind::Choice ? e.info.choices[std::size_t(*e.saved)] : e.info.kind == SettingKind::Toggle ? (*e.saved != 0 ? "on" : "off") : Number(*e.saved);
        out += '\n';
        written.push_back(e.info.key);
    }
    for (const Pending& p : m_loaded) { // settings of modules not loaded this run (another renderer, a game's own)
        if (!Find(p.key)) { out += p.key + " = " + p.text + "\n"; }
    }
    const_cast<Settings*>(this)->m_dirty = false;
    return out;
}

} // namespace macro
