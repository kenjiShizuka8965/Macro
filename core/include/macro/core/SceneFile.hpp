#pragma once
// Scene files: entities and their reflected components as JSON (macro/core/Reflect.hpp). Entity references inside
// components (Parent, targets...) are written as file-local ids and remapped on load, so a file can be loaded any
// number of times (prefabs) next to whatever the world already holds.
//
//   std::string text = scene::Save(world);                  // every entity with a reflected component
//   scene::LoadResult r; scene::Load(world, text, &r);      // adds entities; r.created in file order
//
//   {"format": "macro-scene", "version": 1, "entities": [
//      {"id": 1, "components": {"Name": {"text": "Player"}, "Transform3D": {"position": [0, 1, 0], ...}}},
//      {"id": 2, "components": {"Parent": {"entity": 1}, ...}}]}
// Unknown component names are skipped with a warning (a game without that module can still open the file).
//
// Prefab instances stay linked to their file: an entity made by Instantiate() (or loaded from an instance entry) is
// saved as the prefab's path plus only what differs from it, so later edits to the prefab reach every instance:
//
//   {"id": 7, "prefab": "prefabs/Tree.json", "ids": [7, 8],            // scene ids of the prefab's entities
//    "overrides": {"1": {"Transform3D": {"position": [4, 0, 2]}}},       // prefab entity 1 (its root): changed fields
//    "removed": {"2": ["Marker"]}, "deleted": [3]}                      // components / entities taken away
//
// Entity references inside overrides are prefab ids (1 = the prefab's first entity) or, with "generation" 1 in the
// packed value, scene ids. Options::readPrefab turns a path into the prefab's text; without it, instances are saved
// as plain entities (the link is lost) and instance entries cannot load.
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Ecs.hpp"

namespace macro::scene {

/// On the root of a prefab instance: the prefab's path (as given to the reader).
struct PrefabInstance {
    std::array<char, 128> path{};
    std::string_view View() const noexcept;
};
/// On every entity of a prefab instance (its root too): the instance root and the entity's place in the prefab file.
struct PrefabMember {
    Entity root{};
    std::uint32_t index = 0;
};

struct Options {
    std::function<std::optional<std::string>(std::string_view path)> readPrefab; ///< prefab text, or nothing
};

/// Entities to save (null = every entity that has at least one reflected component; the resource entity never).
std::string Save(const World& world, const std::vector<Entity>* entities = nullptr, const Options* options = nullptr);

struct LoadResult {
    std::vector<Entity> created;
    std::vector<std::string> warnings;
};
/// Adds the file's entities to `world`. False (and nothing added) on a parse error or a wrong format.
bool Load(World& world, std::string_view text, LoadResult* result = nullptr, std::string* error = nullptr, const Options* options = nullptr);

/// Adds a linked instance of the prefab at `path`; returns its root (null, with `error`, if it cannot be read).
Entity Instantiate(World& world, std::string_view path, const Options& options, std::string* error = nullptr, LoadResult* result = nullptr);
/// What an instance changes from its prefab, one line per component ("Root: Transform3D.position", "Moon: -Marker").
std::vector<std::string> Overrides(const World& world, Entity instanceRoot, const Options& options);
/// Breaks the link: the instance's entities become ordinary ones.
void Unpack(World& world, Entity instanceRoot);

/// Every entity of `world` in the subtree of `root` (Parent links), root first - what a prefab saves.
std::vector<Entity> Subtree(const World& world, Entity root);

} // namespace macro::scene
