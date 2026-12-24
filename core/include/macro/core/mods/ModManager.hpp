#pragma once
// ModManager: finds mods, resolves their load order, layers their content over the game's files and runs their
// WebAssembly behaviour under the profile the game assigns.
//
//   mods/<folder>/mod.json   {"id": "better-trees", "name": "...", "version": "1.2.0", "game": "^1.0",
//                             "profile": "cosmetic", "dependencies": ["tree-lib@^2"], "conflicts": [...],
//                             "permissions": ["net"], "entry": "mod.wasm", "authorKey": hex, "signature": hex}
//   Load order: the player's order, then dependencies first (topological, stable). A mod with a problem (missing or
//   wrong-version dependency, conflict, wrong game version, unknown profile, failed signature) is not loaded and
//   neither is anything that depends on it; problems are reported, never fatal.
//   Behaviour: exports mod_init(), mod_update(f32 dt), mod_shutdown() (all optional). Every call runs with the
//   profile's fuel and time budget; a trap disables that mod (reported) and the game carries on.
//   Sharing: Pack() makes one file of a mod folder (send it with the P2P blob transfer); Install() unpacks it
//   safely (no absolute paths, no "..", size caps).
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/FileSystem.hpp"
#include "macro/core/mods/IModSystem.hpp"
#include "macro/core/mods/ModApi.hpp"
#include "macro/core/mods/Wasm.hpp"

namespace macro::mods {

struct LoadedMod {
    std::string id;
    const ModProfile* profile = nullptr;
    std::vector<std::string> granted;      ///< optional capabilities the player granted
    std::unique_ptr<wasm::Instance> instance;
    std::uint64_t rng = 0;                 ///< per-mod seeded random (core API)
    double simTime = 0.0;
    std::int64_t frame = 0;
    std::vector<std::string> log;          ///< recent log lines from the mod (also sent to the engine log)
    void* game = nullptr;                  ///< for the game's own host functions
};

/// Semantic versions and ranges ("1.2.3", "^1.2", "~1.4", ">=1.0 <2", "1.x", "*", a || b).
bool VersionSatisfies(std::string_view version, std::string_view range);

struct ModManagerConfig {
    std::vector<std::string> modFolders;           ///< native folders holding one sub-folder per mod
    std::string gameVersion = "1.0.0";
    std::vector<ModProfile> profiles;              ///< what this game allows; a mod names one
    const ModApi* api = nullptr;                   ///< the host functions (AddCoreApi + the game's)
    std::uint64_t seed = 0;                        ///< mixed into each mod's random seed (match it in netplay)
    bool requireSignatures = false;                ///< refuse unsigned mods
    /// Ed25519 check of a mod's files (the net module provides one: VerifyModSignature). Null: not checked.
    std::function<bool(std::span<const std::uint8_t> message, std::string_view keyHex, std::string_view signatureHex)> verifySignature;
};

class ModManager final : public IModSystem {
public:
    explicit ModManager(ModManagerConfig config);
    ~ModManager() override;

    void Scan() override;
    std::vector<ModInfo> Mods() const override { return m_mods; }
    bool SetEnabled(std::string_view id, bool enabled) override;
    std::vector<std::string> LoadOrder() const override;
    void SetLoadOrder(std::vector<std::string> order) override { m_order = std::move(order); }
    std::vector<std::string> Apply() override;
    std::uint64_t Fingerprint() const override;

    /// The player's answer to a mod asking for an optional capability ("net"...). Takes effect at Apply().
    void Grant(std::string_view id, std::string capability);

    /// Game content with the enabled mods layered on top (last in load order wins). Valid after Apply().
    std::unique_ptr<IMount> ContentMount(std::unique_ptr<IMount> game) const;

    /// Calls mod_update(dt) on every running mod (with budgets). Mods that trap are stopped and reported.
    void Update(float dt);
    /// Calls an export with no arguments on every running mod that has it (events: "on_level_start"...).
    void Broadcast(std::string_view exportName);
    /// Stops every running mod (mod_shutdown first).
    void Shutdown();
    const std::vector<std::unique_ptr<LoadedMod>>& Running() const { return m_running; }
    /// Problems raised while mods ran (traps, budget overruns), newest last.
    const std::vector<std::string>& RuntimeProblems() const { return m_runtimeProblems; }

    /// The bytes a signature covers: every file's relative path, size and contents, sorted by path ("mod.json" with
    /// its "signature" member removed, so signing does not change what is signed).
    static std::vector<std::uint8_t> SignedMessage(const std::string& folder);
    /// One file for a mod folder / unpacking it into `modsFolder/<id>`. Install fails on unsafe paths or sizes.
    static bool Pack(const std::string& folder, std::vector<std::uint8_t>& out, std::string* error = nullptr);
    static bool Install(std::span<const std::uint8_t> packed, const std::string& modsFolder, std::string* id = nullptr, std::string* error = nullptr);

private:
    void Resolve();
    bool CallExport(LoadedMod& mod, std::string_view name, std::span<const wasm::Value> args);

    ModManagerConfig m_config;
    std::vector<ModInfo> m_mods;
    std::vector<std::string> m_order;
    std::vector<std::pair<std::string, std::string>> m_grants;
    std::vector<std::string> m_resolved;   ///< load order of the mods that will load
    std::vector<std::unique_ptr<LoadedMod>> m_running;
    std::vector<std::string> m_applied;    ///< folders of the mods whose content is layered (load order)
    std::vector<std::string> m_runtimeProblems;
};

} // namespace macro::mods
