#pragma once
// ModsModule: mods in a running game. Scans the mod folders, applies the player's saved choices
// (user://mods.json: which mods are on, their order), layers the enabled mods' files over game:// and runs their
// WebAssembly every frame (Phase::Update) within each profile's budget. The ModManager is the IModSystem service,
// so a mod menu can list, enable, reorder and Apply(); SaveChoices() keeps the player's picks for next time.
//
//   ModManagerConfig mods;
//   mods.profiles = {ModProfile::Cosmetic(), ModProfile::Gameplay()};  // what this game allows (ModApi.hpp)
//   mods.api = &myApi;                                                  // AddCoreApi(api) + the game's own functions
//   mods.verifySignature = net::VerifyModSignature;                     // optional (net module)
//   engine.AddModule(std::make_unique<mods::ModsModule>(std::move(mods)));
//
// Mod folders when the config names none: <game folder>/mods and user://mods; plus the install folders of Workshop
// items the player subscribed to, when an IOnlineService (modules/steam) was added before this module. Problems (bad manifests, missing
// dependencies, traps, budget overruns) go to the log; a broken mod never stops the game.
#include <memory>
#include <optional>
#include "macro/core/Module.hpp"
#include "macro/mods/ModManager.hpp"

namespace macro::mods {

class ModsModule final : public IModule {
public:
    explicit ModsModule(ModManagerConfig config) : m_config(std::move(config)) {}
    std::string_view Name() const override { return "Mods"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

    ModManager* Manager() { return m_manager.get(); }
    /// Writes the enabled set and load order to user://mods.json.
    bool SaveChoices();
    /// Re-applies after the player changed the selection: restarts mod code and re-layers game:// content.
    void Reapply();

private:
    void Layer();
    ModManagerConfig m_config;
    std::unique_ptr<ModManager> m_manager;
    std::optional<EngineContext> m_ctx; ///< (a copy: Initialize's context is a temporary)
    std::unique_ptr<IMount> m_game; ///< game:// as it was before mods
    std::size_t m_reported = 0;     ///< runtime problems already logged
};

} // namespace macro::mods
