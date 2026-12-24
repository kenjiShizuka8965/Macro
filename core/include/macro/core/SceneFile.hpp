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
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Ecs.hpp"

namespace macro::scene {

/// Entities to save (null = every entity that has at least one reflected component; the resource entity never).
std::string Save(const World& world, const std::vector<Entity>* entities = nullptr);

struct LoadResult {
    std::vector<Entity> created;
    std::vector<std::string> warnings;
};
/// Adds the file's entities to `world`. False (and nothing added) on a parse error or a wrong format.
bool Load(World& world, std::string_view text, LoadResult* result = nullptr, std::string* error = nullptr);

/// Every entity of `world` in the subtree of `root` (Parent links), root first - what a prefab saves.
std::vector<Entity> Subtree(const World& world, Entity root);

} // namespace macro::scene
