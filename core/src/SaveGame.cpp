// Save games (see SaveGame.hpp).
#include "macro/core/SaveGame.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <ctime>

#include "macro/core/FileSystem.hpp"
#include "macro/core/SceneFile.hpp"
#include "macro/core/online/IOnlineService.hpp"

namespace macro::save {

std::uint32_t Crc32(std::string_view bytes) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) { c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (const char ch : bytes) { c = table[(c ^ std::uint8_t(ch)) & 0xFF] ^ (c >> 8); }
    return c ^ 0xFFFFFFFFu;
}

namespace {
bool GoodSlot(std::string_view s) {
    if (s.empty() || s.size() > 64) { return false; }
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });
}
std::string SlotUri(std::string_view slot, std::string_view ext = ".save") { return "save://saves/" + std::string(slot) + std::string(ext); }

std::string Escape(std::string_view s) { return Json::MakeString(std::string(s)).Dump(); }

/// The file: a header object and the data, with the checksum over the data's compact text.
std::string Compose(const Info& info, const std::string& dataText) {
    std::string content = "[";
    for (std::size_t i = 0; i < info.content.size(); ++i) { content += (i ? "," : "") + Escape(info.content[i]); }
    content += "]";
    char head[160];
    std::snprintf(head, sizeof head, "{\"format\":\"macro-save\",\"version\":%d,\"time\":%lld,\"play\":%.3f,\"autosave\":%s,\"crc\":%u,", info.version,
                  (long long)info.time, info.playSeconds, info.autosave ? "true" : "false", Crc32(dataText));
    return std::string(head) + "\"build\":" + Escape(info.build) + ",\"label\":" + Escape(info.label) + ",\"content\":" + content + ",\n\"data\":" + dataText + "}\n";
}

Info HeaderOf(const Json& doc, std::string_view slot) {
    Info i;
    i.slot = std::string(slot), i.label = std::string(doc["label"].String("")), i.build = std::string(doc["build"].String(""));
    i.version = doc["version"].Int(0), i.time = std::int64_t(doc["time"].Number(0)), i.playSeconds = doc["play"].Number(0), i.autosave = doc["autosave"].Bool(false);
    for (const Json& c : doc["content"].Items()) { i.content.emplace_back(c.String("")); }
    return i;
}
} // namespace

SaveSystem::SaveSystem(VirtualFileSystem& files, Options options) : m_files(files), m_options(std::move(options)) {}

void SaveSystem::AddMigration(int fromVersion, std::function<Json(const Json&)> migrate) {
    if (fromVersion < 0) { return; }
    if (m_migrations.size() <= std::size_t(fromVersion)) { m_migrations.resize(std::size_t(fromVersion) + 1); }
    m_migrations[std::size_t(fromVersion)] = std::move(migrate);
}

bool SaveSystem::Save(std::string_view slot, const Json& data, Info info, std::string* error) {
    if (!GoodSlot(slot)) { if (error) { *error = "bad slot name"; } return false; }
    info.slot = std::string(slot), info.version = m_options.version, info.build = m_options.build, info.time = std::int64_t(std::time(nullptr));
    const std::string text = Compose(info, data.Dump());
    const std::string final = SlotUri(slot), tmp = SlotUri(slot, ".tmp"), bak = SlotUri(slot, ".bak");
    // 1) the new save beside the old one, read back; 2) the old one kept as the backup; 3) the new one in place
    if (!m_files.WriteText(Uri(tmp), text)) { if (error) { *error = "cannot write " + tmp; } return false; }
    const auto check = m_files.ReadText(Uri(tmp));
    if (!check || *check != text) { if (error) { *error = "the written save reads back differently"; } return false; }
    if (const auto old = m_files.ReadText(Uri(final)); old && ReadChecked(final, nullptr)) { m_files.WriteText(Uri(bak), *old); }
    if (!m_files.WriteText(Uri(final), text)) { if (error) { *error = "cannot write " + final; } return false; }
    m_files.Remove(Uri(tmp));
    if (m_options.cloud) { m_options.cloud->CloudWrite(std::string(slot) + ".save", std::as_bytes(std::span<const char>(text.data(), text.size()))); }
    return true;
}

std::string SaveSystem::Autosave(const Json& data, Info info, std::string* error) {
    // the slot to replace: an empty one, else the oldest autosave
    std::string pick;
    std::int64_t oldest = INT64_MAX;
    for (std::size_t i = 0; i < std::max<std::size_t>(m_options.autosaves, 1); ++i) {
        const std::string slot = "autosave-" + std::to_string(i);
        const auto doc = ReadChecked(SlotUri(slot), nullptr);
        if (!doc) { pick = slot; break; }
        const std::int64_t t = std::int64_t((*doc)["time"].Number(0));
        if (t < oldest) { oldest = t, pick = slot; }
    }
    info.autosave = true;
    return Save(pick, data, std::move(info), error) ? pick : std::string();
}

std::optional<Json> SaveSystem::ReadChecked(const std::string& uri, std::string* error) const {
    const auto text = m_files.ReadText(Uri(uri));
    if (!text) { if (error) { *error = "no such save"; } return std::nullopt; }
    std::string why;
    Json doc = Json::Parse(*text, &why);
    if (!doc.IsObject() || doc["format"].String("") != "macro-save") { if (error) { *error = why.empty() ? "not a save file" : why; } return std::nullopt; }
    if (std::uint32_t(doc["crc"].Number(-1)) != Crc32(doc["data"].Dump())) { if (error) { *error = "damaged (checksum)"; } return std::nullopt; }
    return doc;
}

std::optional<Loaded> SaveSystem::Load(std::string_view slot, std::string* error, std::span<const std::string> mountedContent) const {
    if (!GoodSlot(slot)) { if (error) { *error = "bad slot name"; } return std::nullopt; }
    Loaded out;
    std::string why;
    std::optional<Json> doc = ReadChecked(SlotUri(slot), &why);
    if (!doc) { // damaged or missing: a finished .tmp (crash between steps), then the backup
        if ((doc = ReadChecked(SlotUri(slot, ".tmp"), nullptr))) {}
        else if ((doc = ReadChecked(SlotUri(slot, ".bak"), nullptr))) { out.fromBackup = true; }
    }
    if (!doc) { if (error) { *error = why; } return std::nullopt; }
    out.info = HeaderOf(*doc, slot);
    if (out.info.version > m_options.version) {
        if (error) { *error = "made by a newer version of the game (save format " + std::to_string(out.info.version) + ")"; }
        return std::nullopt;
    }
    out.data = (*doc)["data"];
    for (int v = out.info.version; v < m_options.version; ++v) { // bring it up to date, one version at a time
        if (std::size_t(v) >= m_migrations.size() || !m_migrations[std::size_t(v)]) { if (error) { *error = "no migration from save format " + std::to_string(v); } return std::nullopt; }
        out.data = m_migrations[std::size_t(v)](out.data);
    }
    for (const std::string& c : out.info.content) {
        if (std::find(mountedContent.begin(), mountedContent.end(), c) == mountedContent.end()) { out.missingContent.push_back(c); }
    }
    return out;
}

std::vector<Info> SaveSystem::List() const {
    std::vector<Info> out;
    for (const std::string& name : m_files.List(Uri("save://saves"))) {
        if (!name.ends_with(".save")) { continue; }
        const std::string slot = name.substr(name.find_last_of('/') + 1, std::string::npos);
        const std::string bare = slot.substr(0, slot.size() - 5);
        auto doc = ReadChecked(SlotUri(bare), nullptr);
        if (!doc) { doc = ReadChecked(SlotUri(bare, ".tmp"), nullptr); }
        if (!doc) { doc = ReadChecked(SlotUri(bare, ".bak"), nullptr); } // (damaged: listed as what Load would give)
        if (doc) { out.push_back(HeaderOf(*doc, bare)); }
    }
    std::sort(out.begin(), out.end(), [](const Info& a, const Info& b) { return a.time > b.time; });
    return out;
}

bool SaveSystem::Delete(std::string_view slot) {
    if (!GoodSlot(slot)) { return false; }
    const bool ok = m_files.Remove(Uri(SlotUri(slot)));
    m_files.Remove(Uri(SlotUri(slot, ".bak"))), m_files.Remove(Uri(SlotUri(slot, ".tmp")));
    return ok;
}

bool SaveSystem::PullFromCloud(std::string_view slot) {
    if (!m_options.cloud || !GoodSlot(slot)) { return false; }
    const auto remote = m_options.cloud->CloudRead(std::string(slot) + ".save");
    if (!remote) { return false; }
    const std::string text(reinterpret_cast<const char*>(remote->data()), remote->size());
    std::string why;
    const Json doc = Json::Parse(text, &why);
    if (!doc.IsObject() || std::uint32_t(doc["crc"].Number(-1)) != Crc32(doc["data"].Dump())) { return false; }
    const auto local = ReadChecked(SlotUri(slot), nullptr);
    if (local && (*local)["time"].Number(0) >= doc["time"].Number(0)) { return false; }
    if (const auto old = m_files.ReadText(Uri(SlotUri(slot))); old) { m_files.WriteText(Uri(SlotUri(slot, ".bak")), *old); }
    return m_files.WriteText(Uri(SlotUri(slot)), text);
}

Json WorldToJson(const World& world, const std::vector<Entity>* entities) {
    return Json::Parse(scene::Save(world, entities));
}

bool JsonToWorld(World& world, const Json& data, std::string* error) {
    return scene::Load(world, data.Dump(), nullptr, error);
}

} // namespace macro::save
