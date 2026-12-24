#pragma once
// Store / platform online services (Steamworks first; later Epic, GOG, consoles), behind one interface so a game never
// names a store. Implemented by a module (modules/steam, after Turbo Racers) that loads the store SDK at run time;
// without one, Services hold the offline implementation (achievements and stats in the save folder, no lobbies).
// Design notes: docs/design/LaterSystems.md#online.
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace macro {

struct OnlineUser {
    std::uint64_t id = 0;   ///< the store's account id (SteamID64...)
    std::string name;       ///< display name (persona)
};

struct LeaderboardEntry {
    OnlineUser user;
    std::int32_t rank = 0, score = 0;
    std::vector<std::int32_t> details; ///< game-defined (lap splits, car id...)
};

/// A file in the store's cloud storage (save sync).
struct CloudFile {
    std::string name;
    std::uint64_t size = 0, modified = 0; ///< bytes, unix seconds
};

/// A friend in the store's friends list.
struct OnlineFriend {
    OnlineUser user;
    enum class State : std::uint8_t { Offline, Online, Busy, Away, Snooze, LookingToTrade, LookingToPlay, Invisible } state = State::Offline;
};

/// An avatar picture (RGBA8, rows top to bottom).
struct OnlineAvatar {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

/// User-generated content (Steam Workshop items): what IModSystem installs.
struct UgcItem {
    std::uint64_t id = 0;
    std::string title, folder; ///< folder: where the store installed it (empty until downloaded)
    std::uint64_t updated = 0;
};

class IOnlineService {
public:
    virtual ~IOnlineService() = default;
    /// "steam", "offline"... and whether the store's client is running and signed in.
    virtual std::string_view Name() const = 0;
    virtual bool Available() const = 0;
    virtual OnlineUser LocalUser() const = 0;
    /// Pumps callbacks (once per frame, main thread). Results below arrive through the callbacks passed in.
    virtual void Update() = 0;

    // Achievements and stats (stored locally when offline, synced when a store is present).
    virtual void UnlockAchievement(std::string_view id) = 0;
    virtual bool AchievementUnlocked(std::string_view id) const = 0;
    virtual void SetStat(std::string_view id, std::int32_t value) = 0;
    virtual std::optional<std::int32_t> Stat(std::string_view id) const = 0;
    virtual void StoreStats() = 0; ///< commit (stores rate-limit this: call at checkpoints)

    // Leaderboards (time trials): keep the best score; ranges are inclusive.
    virtual void UploadScore(std::string_view board, std::int32_t score, std::span<const std::int32_t> details, std::function<void(bool ok)> done) = 0;
    virtual void DownloadScores(std::string_view board, std::int32_t firstRank, std::int32_t lastRank, bool friendsOnly,
                                std::function<void(std::vector<LeaderboardEntry>)> done) = 0;

    // Cloud saves.
    virtual std::vector<CloudFile> CloudFiles() const = 0;
    virtual bool CloudWrite(std::string_view name, std::span<const std::byte> data) = 0;
    virtual std::optional<std::vector<std::byte>> CloudRead(std::string_view name) const = 0;

    // Presence, overlay, invites.
    virtual void SetRichPresence(std::string_view key, std::string_view value) = 0;
    virtual bool OverlayActive() const = 0; ///< pause the game while the store overlay is up
    virtual void OpenOverlay(std::string_view page) = 0; ///< "friends", "achievements", a store / web URL

    // Lobbies for peer-to-peer or dedicated-server matchmaking (the transport is the engine's networking module).
    virtual void CreateLobby(int maxMembers, std::function<void(std::uint64_t lobby)> done) = 0;
    virtual void JoinLobby(std::uint64_t lobby, std::function<void(bool ok)> done) = 0;
    virtual void LeaveLobby() = 0;
    virtual void SetLobbyData(std::string_view key, std::string_view value) = 0;

    /// The current lobby (0: none), its members and data, and the public lobbies (`done` gets their ids).
    virtual std::uint64_t CurrentLobby() const { return 0; }
    virtual std::vector<OnlineUser> LobbyMembers() const { return {}; }
    virtual std::string LobbyData(std::string_view key) const { (void)key; return {}; }
    virtual void FindLobbies(std::function<void(std::vector<std::uint64_t>)> done) { if (done) { done({}); } }
    /// Opens the store's invite dialog for the current lobby.
    virtual void InviteFriends() {}

    // Friends and avatars (avatars may arrive a few frames later: nullopt until then).
    virtual std::vector<OnlineFriend> Friends() const { return {}; }
    virtual std::optional<OnlineAvatar> Avatar(std::uint64_t user) const { (void)user; return std::nullopt; }

    // User-generated content (mods): subscribed items, and their install folders once downloaded.
    virtual std::vector<UgcItem> SubscribedItems() const = 0;
    virtual void PublishItem(std::string_view folder, std::string_view title, std::function<void(std::uint64_t id)> done) = 0;
};

} // namespace macro
