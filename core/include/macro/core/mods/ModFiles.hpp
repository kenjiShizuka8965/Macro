#pragma once
// A mod folder's files, as the mod manager and mod signing (net module) both read them - kept in core so signing
// does not need the mods module.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace macro::mods {

/// The whole file (C stdio, UTF-8 path); false if it cannot be read.
bool ReadFile(const std::filesystem::path& path, std::vector<std::uint8_t>& out);
/// Every regular file under `root`, relative ("a/b.png"), sorted. Empty on the web build (no directory listing).
std::vector<std::string> SortedFiles(const std::filesystem::path& root);
/// mod.json without its "signature" member, compact (what a signature covers).
std::string UnsignedManifest(const std::vector<std::uint8_t>& bytes);
/// What a mod's signature covers: each file (sorted; mod.json without "signature") as "path\nsize\n" + bytes.
std::vector<std::uint8_t> ModSignedMessage(const std::string& folder);

} // namespace macro::mods
