#pragma once
// SteamModule: Steamworks as the IOnlineService service (identity, friends + avatars, achievements, stats,
// leaderboards, cloud saves, rich presence, the overlay, lobbies, Workshop items), and a network transport over Steam
// Networking Messages (NAT punching and Valve's relays, peers addressed by SteamID).
//
// The Steam API library is loaded at run time (DynamicLibrary): ship steam_api64.dll / libsteam_api.so /
// libsteam_api.dylib next to the game (Valve allows redistributing it; no SDK header or file is in this repository:
// modules/steam/src/SteamApi.hpp declares the flat API itself). Without the library or a running, signed-in Steam
// client the service is OfflineOnlineService and the game runs the same (achievements and stats in the save folder).
//
//   engine.AddModule(std::make_unique<steam::SteamModule>(steam::SteamConfig{.appId = 480}));  // before ModsModule
//   auto* online = engine.Services().Get<IOnlineService>();          // steam, or offline
//   online->UnlockAchievement("ACH_WIN_ONE_GAME"); online->StoreStats();
//   auto transport = steamModule->CreateTransport();                // nullptr without Steam; then PeerTransport
//
// Development: put steam_appid.txt (the app id) next to the executable, or set `appId` (written there for you when
// `writeAppIdFile` is on). Workshop items the player subscribed to are offered to the mods module as mod folders.
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "macro/core/Module.hpp"
#include "macro/core/online/IOnlineService.hpp"
#include "macro/core/Pack.hpp"

namespace macro::net { class INetTransport; }

namespace macro::steam {

struct SteamConfig {
    std::uint32_t appId = 480;        ///< 480 = Spacewar (Valve's test app)
    bool restartThroughSteam = false; ///< release builds: relaunch through Steam when started directly
    bool writeAppIdFile = true;       ///< development: create steam_appid.txt next to the executable if missing
    /// DLC: content ids (as in ContentLayer::contentId) and their Steam app ids. The module provides an Entitlements
    /// service (Pack.hpp) answering from BIsSubscribedApp; without Steam, nothing is owned unless `ownAllOffline`.
    std::vector<std::pair<std::string, std::uint32_t>> dlc;
    bool ownAllOffline = false;       ///< development builds: test every DLC without Steam
};

class SteamModule final : public IModule {
public:
    explicit SteamModule(SteamConfig config = {});
    ~SteamModule() override;
    std::string_view Name() const override { return "Steam"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;

    /// True when the Steam client is running and the API is up (the service is then the Steam one).
    bool SteamRunning() const;
    IOnlineService* Service() { return m_service.get(); }
    /// A transport over Steam Networking Messages ("steam:<SteamID64>" addresses; Listen accepts any session), or
    /// nullptr without Steam. It must not outlive the module.
    std::unique_ptr<net::INetTransport> CreateTransport();

    struct State; ///< (implementation)
private:
    SteamConfig m_config;
    std::unique_ptr<State> m_state;
    std::unique_ptr<IOnlineService> m_service;
    std::unique_ptr<Entitlements> m_entitlements;
};

} // namespace macro::steam
