#pragma once
// Mods: folders (or store UGC items) that add or override a game's content and, optionally, behaviour. Content is
// layered onto the virtual file system (a mod's files shadow the game's, in load order); behaviour runs in the
// engine's scripting runtime with the permissions the manifest asks for and the player grants - never native code
// unless the player opts in for that mod. Design notes: docs/design/LaterSystems.md#mods.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace macro {

struct ModManifest {
    std::string id, name, version, author, description;
    std::string gameVersion;                 ///< semver range of the game it targets ("^1.2")
    std::vector<std::string> dependencies;   ///< "id@range"
    std::vector<std::string> conflicts;
    std::vector<std::string> permissions;    ///< "files:read", "net", "native"... (granted by the player)
    std::string entryScript;                 ///< optional behaviour: a .wasm module, relative to the mod folder
    std::string profile;                     ///< the game's mod profile it targets ("cosmetic", "gameplay"...)
    std::string authorKey, signature;        ///< optional Ed25519 public key / signature over the mod's files (hex)
};

struct ModInfo {
    ModManifest manifest;
    std::string folder;
    bool enabled = false;
    std::uint64_t ugcId = 0;                 ///< store item, 0 = local folder
    std::vector<std::string> problems;       ///< missing dependency, version mismatch, conflict...
    enum class Signature : std::uint8_t { Unsigned, Valid, Invalid, Unchecked } signature = Signature::Unchecked;
};

class IModSystem {
public:
    virtual ~IModSystem() = default;
    /// Finds mods in the mods folder(s) and the store's subscribed items; reads manifests.
    virtual void Scan() = 0;
    virtual std::vector<ModInfo> Mods() const = 0;
    virtual bool SetEnabled(std::string_view id, bool enabled) = 0;
    /// Load order (later overrides earlier); resolved from dependencies first, then the player's order.
    virtual std::vector<std::string> LoadOrder() const = 0;
    virtual void SetLoadOrder(std::vector<std::string> order) = 0;
    /// Mounts the enabled mods' content over the game's and starts their scripts. Needs a restart of the game state
    /// (not of the process) when the set changes; returns problems that stopped a mod.
    virtual std::vector<std::string> Apply() = 0;
    /// A replay / multiplayer session must match: a hash of the enabled mods and versions.
    virtual std::uint64_t Fingerprint() const = 0;
};

} // namespace macro
