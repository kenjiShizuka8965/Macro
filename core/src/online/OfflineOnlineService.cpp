#include "macro/core/online/OfflineOnlineService.hpp"

#include <algorithm>

#include "macro/core/FileSystem.hpp"
#include "macro/core/Json.hpp"

namespace macro {
namespace {
const Uri kState("user://online.json");
std::string CloudPath(std::string_view name) { // flat names only (no folders, no escaping the cloud folder)
    std::string n(name);
    std::replace(n.begin(), n.end(), '/', '_'), std::replace(n.begin(), n.end(), '\\', '_');
    return "user://cloud/" + n;
}
} // namespace

OfflineOnlineService::OfflineOnlineService(VirtualFileSystem* files, std::string userName) : m_files(files), m_userName(std::move(userName)) { Load(); }

void OfflineOnlineService::Load() {
    if (!m_files) { return; }
    const auto text = m_files->ReadText(kState);
    if (!text) { return; }
    const Json j = Json::Parse(*text);
    for (const Json::Member& m : j["achievements"].Members()) { m_achievements[m.first] = m.second.Bool(false); }
    for (const Json::Member& m : j["stats"].Members()) { m_stats[m.first] = std::int32_t(m.second.Int(0)); }
    for (const Json::Member& m : j["leaderboards"].Members()) {
        LeaderboardEntry e;
        e.user = LocalUser(), e.rank = 1, e.score = std::int32_t(m.second["score"].Int(0));
        for (const Json& d : m.second["details"].Items()) { e.details.push_back(std::int32_t(d.Int(0))); }
        m_best[m.first] = std::move(e);
    }
}

void OfflineOnlineService::UnlockAchievement(std::string_view id) { m_achievements[std::string(id)] = true; }
bool OfflineOnlineService::AchievementUnlocked(std::string_view id) const {
    const auto it = m_achievements.find(std::string(id));
    return it != m_achievements.end() && it->second;
}
void OfflineOnlineService::SetStat(std::string_view id, std::int32_t value) { m_stats[std::string(id)] = value; }
std::optional<std::int32_t> OfflineOnlineService::Stat(std::string_view id) const {
    const auto it = m_stats.find(std::string(id));
    return it == m_stats.end() ? std::nullopt : std::optional<std::int32_t>(it->second);
}

void OfflineOnlineService::StoreStats() {
    if (!m_files) { return; }
    std::vector<Json::Member> ach, stats, boards;
    for (const auto& [k, v] : m_achievements) { ach.emplace_back(k, Json::MakeBool(v)); }
    for (const auto& [k, v] : m_stats) { stats.emplace_back(k, Json::MakeNumber(double(v))); }
    for (const auto& [k, e] : m_best) {
        std::vector<Json> details;
        for (std::int32_t d : e.details) { details.push_back(Json::MakeNumber(double(d))); }
        boards.emplace_back(k, Json::MakeObject({{"score", Json::MakeNumber(double(e.score))}, {"details", Json::MakeArray(std::move(details))}}));
    }
    const Json j = Json::MakeObject({{"achievements", Json::MakeObject(std::move(ach))}, {"stats", Json::MakeObject(std::move(stats))}, {"leaderboards", Json::MakeObject(std::move(boards))}});
    m_files->WriteText(kState, j.Dump());
}

void OfflineOnlineService::UploadScore(std::string_view board, std::int32_t score, std::span<const std::int32_t> details, std::function<void(bool)> done) {
    auto& best = m_best[std::string(board)];
    const bool better = best.rank == 0 || score < best.score; // (time trials: keep the lowest)
    if (better) { best.user = LocalUser(), best.rank = 1, best.score = score, best.details.assign(details.begin(), details.end()); StoreStats(); }
    if (done) { done(true); }
}

void OfflineOnlineService::DownloadScores(std::string_view board, std::int32_t firstRank, std::int32_t lastRank, bool, std::function<void(std::vector<LeaderboardEntry>)> done) {
    std::vector<LeaderboardEntry> out;
    const auto it = m_best.find(std::string(board));
    if (it != m_best.end() && it->second.rank >= firstRank && it->second.rank <= lastRank) { out.push_back(it->second); }
    if (done) { done(std::move(out)); }
}

std::vector<CloudFile> OfflineOnlineService::CloudFiles() const {
    std::vector<CloudFile> out;
    if (!m_files) { return out; }
    for (const std::string& name : m_files->List(Uri("user://cloud"))) {
        const auto bytes = m_files->ReadBytes(Uri("user://cloud/" + name));
        out.push_back({name, bytes ? std::uint64_t(bytes->size()) : 0u, 0});
    }
    return out;
}
bool OfflineOnlineService::CloudWrite(std::string_view name, std::span<const std::byte> data) {
    return m_files && m_files->Write(Uri(CloudPath(name)), data.data(), data.size());
}
std::optional<std::vector<std::byte>> OfflineOnlineService::CloudRead(std::string_view name) const {
    if (!m_files) { return std::nullopt; }
    auto bytes = m_files->ReadBytes(Uri(CloudPath(name)));
    if (!bytes) { return std::nullopt; }
    return std::vector<std::byte>(bytes->begin(), bytes->end());
}

} // namespace macro
