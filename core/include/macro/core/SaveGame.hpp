#pragma once
// Save games: slots in save://saves/, each one JSON document with a header (format version, game build, time, play
// time, label, the content packs it uses) and the game's data. Writing never destroys the last good save: the new one
// is written to <slot>.tmp first, the old one kept as <slot>.bak, and a checksum over the data lets loading fall back
// to the backup when the file is damaged. Old saves are brought up to date by migrations (version N -> N+1) the game
// registers; saves from a newer build are refused rather than misread. Autosaves rotate through a few slots. A cloud
// copy goes through IOnlineService when one is given.
//
//   save::SaveSystem saves(files, {.version = 3, .build = "1.4.0", .cloud = online});
//   saves.AddMigration(1, [](const Json& v1) { ...return v2; });   // and 2 -> 3
//   saves.Save("slot1", save::WorldToJson(world), {.label = "Harbour", .playSeconds = t, .content = {"dlc.islands"}});
//   if (auto s = saves.Load("slot1", &error, mountedPacks)) { save::JsonToWorld(world, s->data); ... s->missingContent }
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Ecs.hpp"
#include "macro/core/Json.hpp"

namespace macro {
class VirtualFileSystem;
class IOnlineService;
}

namespace macro::save {

struct Info {
    std::string slot;
    std::string label;                ///< what the slot list shows ("Harbour, day 3")
    std::string build;                ///< the game build that wrote it (filled by Save)
    int version = 0;                  ///< the save format version (filled by Save; after Load: the version it was written in)
    std::int64_t time = 0;            ///< unix seconds (filled by Save)
    double playSeconds = 0;
    std::vector<std::string> content; ///< content packs (DLC ids) objects in the save come from
    bool autosave = false;
};

struct Options {
    int version = 1;            ///< the current format version (bump with a migration when the data's shape changes)
    std::string build;
    std::size_t autosaves = 3;  ///< autosave-0 .. autosave-(n-1), the oldest replaced
    IOnlineService* cloud = nullptr; ///< also write / read <slot>.save in the cloud
};

struct Loaded {
    Json data;
    Info info;
    std::vector<std::string> missingContent; ///< packs in info.content that are not mounted now (keep their objects as placeholders)
    bool fromBackup = false;                 ///< the slot was damaged: this is the previous save
};

class SaveSystem {
public:
    SaveSystem(VirtualFileSystem& files, Options options);
    /// The migration from `fromVersion` to fromVersion + 1 (the whole data document in, the new one out).
    void AddMigration(int fromVersion, std::function<Json(const Json&)> migrate);
    /// Slot names: letters, digits, '-' and '_' (1..64). False with `error` on a bad name or a write failure.
    bool Save(std::string_view slot, const Json& data, Info info = {}, std::string* error = nullptr);
    /// Writes the next autosave slot (rotating); returns its name ("" on failure).
    std::string Autosave(const Json& data, Info info = {}, std::string* error = nullptr);
    std::optional<Loaded> Load(std::string_view slot, std::string* error = nullptr, std::span<const std::string> mountedContent = {}) const;
    /// Every slot with its header, newest first.
    std::vector<Info> List() const;
    bool Delete(std::string_view slot);
    /// Cloud: copies the cloud's version of `slot` over the local one when it is newer. True if it did.
    bool PullFromCloud(std::string_view slot);
    const Options& GetOptions() const { return m_options; }

private:
    std::optional<Json> ReadChecked(const std::string& uri, std::string* error) const;
    VirtualFileSystem& m_files;
    Options m_options;
    std::vector<std::function<Json(const Json&)>> m_migrations; ///< index = from version
};

/// The world's entities with reflected components (scene format, macro/core/SceneFile.hpp) as save data.
Json WorldToJson(const World& world, const std::vector<Entity>* entities = nullptr);
/// Adds the saved entities to `world` (clear it first to replace). False on a damaged document.
bool JsonToWorld(World& world, const Json& data, std::string* error = nullptr);

/// CRC-32 (IEEE), the checksum the save files use.
std::uint32_t Crc32(std::string_view bytes);

} // namespace macro::save
