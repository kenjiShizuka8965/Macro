#pragma once
// IOnlineService without a store: achievements, stats and leaderboards kept in the save folder (user://online.json),
// cloud files in user://cloud/, no lobbies, friends or workshop. Games behave the same with or without a store.
#include <map>
#include <string>
#include "macro/core/online/IOnlineService.hpp"

namespace macro {

class VirtualFileSystem;

class OfflineOnlineService final : public IOnlineService {
public:
    /// `files` may be null (nothing persists); `userName` is the local player's display name.
    explicit OfflineOnlineService(VirtualFileSystem* files, std::string userName = "Player");

    std::string_view Name() const override { return "offline"; }
    bool Available() const override { return false; }
    OnlineUser LocalUser() const override { return {0, m_userName}; }
    void Update() override {}

    void UnlockAchievement(std::string_view id) override;
    bool AchievementUnlocked(std::string_view id) const override;
    void SetStat(std::string_view id, std::int32_t value) override;
    std::optional<std::int32_t> Stat(std::string_view id) const override;
    void StoreStats() override;

    void UploadScore(std::string_view board, std::int32_t score, std::span<const std::int32_t> details, std::function<void(bool ok)> done) override;
    void DownloadScores(std::string_view board, std::int32_t firstRank, std::int32_t lastRank, bool friendsOnly,
                        std::function<void(std::vector<LeaderboardEntry>)> done) override;

    std::vector<CloudFile> CloudFiles() const override;
    bool CloudWrite(std::string_view name, std::span<const std::byte> data) override;
    std::optional<std::vector<std::byte>> CloudRead(std::string_view name) const override;

    void SetRichPresence(std::string_view key, std::string_view value) override { m_presence[std::string(key)] = std::string(value); }
    bool OverlayActive() const override { return false; }
    void OpenOverlay(std::string_view) override {}

    void CreateLobby(int, std::function<void(std::uint64_t)> done) override { if (done) { done(0); } }
    void JoinLobby(std::uint64_t, std::function<void(bool)> done) override { if (done) { done(false); } }
    void LeaveLobby() override {}
    void SetLobbyData(std::string_view, std::string_view) override {}

    std::vector<UgcItem> SubscribedItems() const override { return {}; }
    void PublishItem(std::string_view, std::string_view, std::function<void(std::uint64_t)> done) override { if (done) { done(0); } }

private:
    void Load();
    VirtualFileSystem* m_files;
    std::string m_userName;
    std::map<std::string, bool> m_achievements;
    std::map<std::string, std::int32_t> m_stats;
    std::map<std::string, LeaderboardEntry> m_best; ///< board -> the local player's best (lower is better: time trials)
    std::map<std::string, std::string> m_presence;
};

} // namespace macro
