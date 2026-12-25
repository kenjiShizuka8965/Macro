#include "macro/steam/SteamModule.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <unordered_map>

#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/online/OfflineOnlineService.hpp"
#include "macro/net/INetTransport.hpp"
#include "SteamApi.hpp"

namespace macro::steam {

/// The loaded API, its interfaces and the pending asynchronous calls (results handed back on the main thread).
struct SteamModule::State {
    Api api;
    HSteamPipe pipe = 0;
    void *user = nullptr, *friends = nullptr, *utils = nullptr, *stats = nullptr, *storage = nullptr, *mm = nullptr, *ugc = nullptr, *msgs = nullptr;
    std::uint32_t appId = 0;
    bool running = false, overlay = false;
    int listening = 0; ///< transports accepting sessions
    struct Pending { int callback; std::function<void(const void*, bool failed)> done; };
    std::unordered_map<SteamAPICall_t, Pending> pending;
    std::vector<std::byte> scratch;

    /// Registers a result handler for an asynchronous call (`callback`: its result struct's id). A 0 call failed.
    template <class T> void Call(SteamAPICall_t call, int callback, std::function<void(const T*, bool)> done) {
        if (call == 0) { if (done) { done(nullptr, true); } return; }
        pending[call] = {callback, [done = std::move(done)](const void* p, bool failed) { if (done) { done(static_cast<const T*>(p), failed); } }};
    }
    void RunCallbacks() {
        if (!running) { return; }
        api.ManualDispatch_RunFrame(pipe);
        CallbackMsg_t msg{};
        std::vector<std::pair<std::function<void(const void*, bool)>, std::vector<std::byte>>> results; // (run after the loop)
        std::vector<char> failedFlags;
        while (api.ManualDispatch_GetNextCallback(pipe, &msg)) {
            if (msg.iCallback == kCallbackCallCompleted && msg.pubParam) {
                SteamAPICallCompleted_t done;
                std::memcpy(&done, msg.pubParam, sizeof done);
                const auto it = pending.find(done.hAsyncCall);
                if (it != pending.end()) {
                    std::vector<std::byte> buf(std::max<std::uint32_t>(done.cubParam, 1));
                    bool failed = false;
                    const bool got = api.ManualDispatch_GetAPICallResult(pipe, done.hAsyncCall, buf.data(), int(done.cubParam), done.iCallback, &failed);
                    results.emplace_back(std::move(it->second.done), std::move(buf)), failedFlags.push_back(char(!got || failed));
                    pending.erase(it);
                }
            } else if (msg.iCallback == kCallbackOverlay && msg.pubParam) {
                GameOverlayActivated_t o;
                std::memcpy(&o, msg.pubParam, sizeof o);
                overlay = o.active != 0;
            } else if (msg.iCallback == kCallbackSessionRequest && msg.pubParam && listening > 0) {
                SessionRequest_t r;
                std::memcpy(&r, msg.pubParam, sizeof r);
                api.Msg_AcceptSessionWithUser(msgs, r.remote);
            }
            api.ManualDispatch_FreeLastCallback(pipe);
        }
        for (std::size_t i = 0; i < results.size(); ++i) { results[i].first(results[i].second.data(), failedFlags[i] != 0); }
    }
};

namespace {

class SteamOnlineService final : public IOnlineService {
public:
    explicit SteamOnlineService(SteamModule::State& s) : m(s) {}
    std::string_view Name() const override { return "steam"; }
    bool Available() const override { return m.running; }
    OnlineUser LocalUser() const override { return {m.api.User_GetSteamID(m.user), m.api.Friends_GetPersonaName(m.friends)}; }
    void Update() override { m.RunCallbacks(); }

    void UnlockAchievement(std::string_view id) override { m.api.Stats_SetAchievement(m.stats, std::string(id).c_str()); }
    bool AchievementUnlocked(std::string_view id) const override {
        bool got = false;
        return m.api.Stats_GetAchievement(m.stats, std::string(id).c_str(), &got) && got;
    }
    void SetStat(std::string_view id, std::int32_t value) override { m.api.Stats_SetStatInt32(m.stats, std::string(id).c_str(), value); }
    std::optional<std::int32_t> Stat(std::string_view id) const override {
        std::int32_t v = 0;
        return m.api.Stats_GetStatInt32(m.stats, std::string(id).c_str(), &v) ? std::optional<std::int32_t>(v) : std::nullopt;
    }
    void StoreStats() override { m.api.Stats_StoreStats(m.stats); }

    /// The board's handle (found or created once: ascending, times in milliseconds), then `then`.
    void Board(std::string_view name, std::function<void(std::uint64_t)> then) {
        const auto it = m_boards.find(std::string(name));
        if (it != m_boards.end()) { then(it->second); return; }
        m.Call<LeaderboardFindResult_t>(m.api.Stats_FindOrCreateLeaderboard(m.stats, std::string(name).c_str(), 1 /*ascending*/, 3 /*milliseconds*/),
                                        kCallbackLeaderboardFind, [this, key = std::string(name), then = std::move(then)](const LeaderboardFindResult_t* r, bool failed) {
            const std::uint64_t h = !failed && r && r->found ? r->hLeaderboard : 0;
            if (h) { m_boards[key] = h; }
            then(h);
        });
    }
    void UploadScore(std::string_view board, std::int32_t score, std::span<const std::int32_t> details, std::function<void(bool)> done) override {
        std::vector<std::int32_t> d(details.begin(), details.end());
        Board(board, [this, score, d = std::move(d), done = std::move(done)](std::uint64_t h) {
            if (!h) { if (done) { done(false); } return; }
            m.Call<LeaderboardScoreUploaded_t>(m.api.Stats_UploadLeaderboardScore(m.stats, h, 1 /*keep best*/, score, d.data(), int(d.size())), kCallbackLeaderboardUploaded,
                                               [done](const LeaderboardScoreUploaded_t* r, bool failed) { if (done) { done(!failed && r && r->success); } });
        });
    }
    void DownloadScores(std::string_view board, std::int32_t firstRank, std::int32_t lastRank, bool friendsOnly, std::function<void(std::vector<LeaderboardEntry>)> done) override {
        Board(board, [this, firstRank, lastRank, friendsOnly, done = std::move(done)](std::uint64_t h) {
            if (!h) { if (done) { done({}); } return; }
            m.Call<LeaderboardScoresDownloaded_t>(m.api.Stats_DownloadLeaderboardEntries(m.stats, h, friendsOnly ? 2 : 0, firstRank, lastRank), kCallbackLeaderboardDownloaded,
                                                  [this, done](const LeaderboardScoresDownloaded_t* r, bool failed) {
                std::vector<LeaderboardEntry> out;
                for (int i = 0; !failed && r && i < r->entryCount; ++i) {
                    LeaderboardEntry_t e{};
                    std::int32_t details[64];
                    if (!m.api.Stats_GetDownloadedLeaderboardEntry(m.stats, r->hEntries, i, &e, details, 64)) { continue; }
                    LeaderboardEntry le;
                    le.user = {e.steamIDUser, m.api.Friends_GetFriendPersonaName(m.friends, e.steamIDUser)};
                    le.rank = e.globalRank, le.score = e.score, le.details.assign(details, details + std::clamp(e.details, 0, 64));
                    out.push_back(std::move(le));
                }
                if (done) { done(std::move(out)); }
            });
        });
    }

    std::vector<CloudFile> CloudFiles() const override {
        std::vector<CloudFile> out;
        const int n = m.api.Storage_GetFileCount(m.storage);
        for (int i = 0; i < n; ++i) {
            std::int32_t size = 0;
            const char* name = m.api.Storage_GetFileNameAndSize(m.storage, i, &size);
            if (name) { out.push_back({name, std::uint64_t(std::max(size, 0)), std::uint64_t(m.api.Storage_GetFileTimestamp(m.storage, name))}); }
        }
        return out;
    }
    bool CloudWrite(std::string_view name, std::span<const std::byte> data) override {
        return m.api.Storage_FileWrite(m.storage, std::string(name).c_str(), data.data(), std::int32_t(data.size()));
    }
    std::optional<std::vector<std::byte>> CloudRead(std::string_view name) const override {
        const std::string n(name);
        const std::int32_t size = m.api.Storage_GetFileSize(m.storage, n.c_str());
        if (size <= 0) { return std::nullopt; }
        std::vector<std::byte> out(static_cast<std::size_t>(size));
        const std::int32_t got = m.api.Storage_FileRead(m.storage, n.c_str(), out.data(), size);
        if (got <= 0) { return std::nullopt; }
        out.resize(std::size_t(got));
        return out;
    }

    void SetRichPresence(std::string_view key, std::string_view value) override { m.api.Friends_SetRichPresence(m.friends, std::string(key).c_str(), std::string(value).c_str()); }
    bool OverlayActive() const override { return m.overlay; }
    void OpenOverlay(std::string_view page) override {
        const std::string p(page);
        if (p.rfind("http", 0) == 0) { m.api.Friends_ActivateGameOverlayToWebPage(m.friends, p.c_str(), 0); }
        else { m.api.Friends_ActivateGameOverlay(m.friends, p.empty() ? "friends" : p.c_str()); }
    }

    void CreateLobby(int maxMembers, std::function<void(std::uint64_t)> done) override {
        m.Call<LobbyCreated_t>(m.api.Mm_CreateLobby(m.mm, 2 /*public*/, maxMembers), kCallbackLobbyCreated, [this, done](const LobbyCreated_t* r, bool failed) {
            const std::uint64_t id = !failed && r && r->eResult == 1 ? r->steamIDLobby : 0;
            if (id) { m_lobby = id; }
            if (done) { done(id); }
        });
    }
    void JoinLobby(std::uint64_t lobby, std::function<void(bool)> done) override {
        m.Call<LobbyEnter_t>(m.api.Mm_JoinLobby(m.mm, lobby), kCallbackLobbyEnter, [this, lobby, done](const LobbyEnter_t* r, bool failed) {
            const bool ok = !failed && r && r->chatRoomEnterResponse == 1;
            if (ok) { m_lobby = lobby; }
            if (done) { done(ok); }
        });
    }
    void LeaveLobby() override { if (m_lobby) { m.api.Mm_LeaveLobby(m.mm, m_lobby), m_lobby = 0; } }
    void SetLobbyData(std::string_view key, std::string_view value) override { if (m_lobby) { m.api.Mm_SetLobbyData(m.mm, m_lobby, std::string(key).c_str(), std::string(value).c_str()); } }
    std::uint64_t CurrentLobby() const override { return m_lobby; }
    std::vector<OnlineUser> LobbyMembers() const override {
        std::vector<OnlineUser> out;
        if (!m_lobby) { return out; }
        const int n = m.api.Mm_GetNumLobbyMembers(m.mm, m_lobby);
        for (int i = 0; i < n; ++i) {
            const std::uint64_t id = m.api.Mm_GetLobbyMemberByIndex(m.mm, m_lobby, i);
            out.push_back({id, m.api.Friends_GetFriendPersonaName(m.friends, id)});
        }
        return out;
    }
    std::string LobbyData(std::string_view key) const override {
        if (!m_lobby) { return {}; }
        const char* v = m.api.Mm_GetLobbyData(m.mm, m_lobby, std::string(key).c_str());
        return v ? v : "";
    }
    void FindLobbies(std::function<void(std::vector<std::uint64_t>)> done) override {
        m.Call<LobbyMatchList_t>(m.api.Mm_RequestLobbyList(m.mm), kCallbackLobbyMatchList, [this, done](const LobbyMatchList_t* r, bool failed) {
            std::vector<std::uint64_t> out;
            for (std::uint32_t i = 0; !failed && r && i < r->lobbiesMatching; ++i) { out.push_back(m.api.Mm_GetLobbyByIndex(m.mm, int(i))); }
            if (done) { done(std::move(out)); }
        });
    }
    void InviteFriends() override { if (m_lobby) { m.api.Friends_ActivateGameOverlayInviteDialog(m.friends, m_lobby); } }

    std::vector<OnlineFriend> Friends() const override {
        std::vector<OnlineFriend> out;
        const int n = m.api.Friends_GetFriendCount(m.friends, 0x04 /*immediate*/);
        for (int i = 0; i < n; ++i) {
            const std::uint64_t id = m.api.Friends_GetFriendByIndex(m.friends, i, 0x04);
            const int state = m.api.Friends_GetFriendPersonaState(m.friends, id);
            out.push_back({{id, m.api.Friends_GetFriendPersonaName(m.friends, id)}, OnlineFriend::State(std::clamp(state, 0, 7))});
        }
        return out;
    }
    std::optional<OnlineAvatar> Avatar(std::uint64_t user) const override {
        const int image = m.api.Friends_GetMediumFriendAvatar(m.friends, user); // 0: none, -1: still loading
        std::uint32_t w = 0, h = 0;
        if (image <= 0 || !m.api.Utils_GetImageSize(m.utils, image, &w, &h) || w == 0 || h == 0 || w > 1024 || h > 1024) { return std::nullopt; }
        OnlineAvatar a{int(w), int(h), std::vector<std::uint8_t>(std::size_t(w) * h * 4)};
        if (!m.api.Utils_GetImageRGBA(m.utils, image, a.rgba.data(), int(a.rgba.size()))) { return std::nullopt; }
        return a;
    }

    std::vector<UgcItem> SubscribedItems() const override {
        std::vector<UgcItem> out;
        const std::uint32_t n = m.api.Ugc_GetNumSubscribedItems(m.ugc, false);
        std::vector<std::uint64_t> ids(n);
        const std::uint32_t got = n ? m.api.Ugc_GetSubscribedItems(m.ugc, ids.data(), n, false) : 0;
        for (std::uint32_t i = 0; i < got; ++i) {
            UgcItem item;
            item.id = ids[i], item.title = std::to_string(ids[i]);
            char folder[1024] = {};
            std::uint64_t size = 0;
            std::uint32_t stamp = 0;
            if (m.api.Ugc_GetItemInstallInfo(m.ugc, ids[i], &size, folder, sizeof folder, &stamp)) { item.folder = folder, item.updated = stamp; }
            out.push_back(std::move(item));
        }
        return out;
    }
    void PublishItem(std::string_view folder, std::string_view title, std::function<void(std::uint64_t)> done) override {
        m.Call<CreateItemResult_t>(m.api.Ugc_CreateItem(m.ugc, m.appId, 0 /*community*/), kCallbackCreateItem,
                                   [this, f = std::string(folder), t = std::string(title), done](const CreateItemResult_t* r, bool failed) {
            if (failed || !r || r->eResult != 1) { if (done) { done(0); } return; }
            const std::uint64_t id = r->publishedFileId;
            const std::uint64_t handle = m.api.Ugc_StartItemUpdate(m.ugc, m.appId, id);
            m.api.Ugc_SetItemTitle(m.ugc, handle, t.c_str());
            m.api.Ugc_SetItemContent(m.ugc, handle, f.c_str());
            m.Call<SubmitItemUpdateResult_t>(m.api.Ugc_SubmitItemUpdate(m.ugc, handle, "Published from the game"), kCallbackSubmitItem,
                                             [id, done](const SubmitItemUpdateResult_t* s, bool bad) { if (done) { done(!bad && s && s->eResult == 1 ? id : 0); } });
        });
    }

private:
    SteamModule::State& m;
    std::unordered_map<std::string, std::uint64_t> m_boards;
    std::uint64_t m_lobby = 0;
};

/// Steam Networking Messages as a transport: sessions to SteamIDs (punched or relayed by Steam), one Steam channel
/// per engine channel.
class SteamTransport final : public net::INetTransport {
public:
    explicit SteamTransport(SteamModule::State& s) : m(s) {}
    ~SteamTransport() override {
        if (m_listening) { --m.listening; }
        for (const auto& [id, peer] : m_byId) { Close(id); }
    }
    bool Listen(std::uint16_t, const net::TransportDesc& desc) override {
        m_desc = desc;
        if (!m_listening) { ++m.listening, m_listening = true; }
        return true;
    }
    net::PeerId Connect(const std::string& address, const net::TransportDesc& desc) override {
        m_desc = desc;
        if (address.rfind("steam:", 0) != 0) { return {}; }
        const std::uint64_t id = std::strtoull(address.c_str() + 6, nullptr, 10);
        if (!id) { return {}; }
        return Peer(id);
    }
    void Disconnect(net::PeerId peer) override {
        const auto it = m_byPeer.find(peer.value);
        if (it == m_byPeer.end()) { return; }
        Close(it->second);
        m_byId.erase(it->second), m_byPeer.erase(it);
        m_events.push_back({net::NetEvent::Type::Disconnected, peer, 0, {}, "closed"});
    }
    bool Send(net::PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override {
        const auto it = m_byPeer.find(peer.value);
        if (it == m_byPeer.end() || channel >= m_desc.channels.size() || bytes.size() > m_desc.maxMessageBytes) { return false; }
        const int flags = m_desc.channels[channel].delivery == net::Delivery::Reliable ? 8 : 0; // reliable / unreliable
        const SteamNetworkingIdentity who = Identity(it->second);
        const int r = m.api.Msg_SendMessageToUser(m.msgs, who, bytes.data(), std::uint32_t(bytes.size()), flags | 32 /*auto restart broken session*/, channel);
        if (r == 1) { m_stats.bytesSent += bytes.size(); }
        return r == 1;
    }
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override {
        for (const auto& [id, peer] : m_byId) { Send({peer}, channel, bytes); }
    }
    void Poll(std::vector<net::NetEvent>& out) override {
        m_arena.Reset();
        out.insert(out.end(), m_events.begin(), m_events.end());
        m_events.clear();
        SteamNetworkingMessage_t* msgs[32];
        for (std::size_t c = 0; c < m_desc.channels.size(); ++c) {
            for (int n; (n = m.api.Msg_ReceiveMessagesOnChannel(m.msgs, int(c), msgs, 32)) > 0;) {
                for (int i = 0; i < n; ++i) {
                    const std::uint64_t from = m.api.Identity_GetSteamID64(&msgs[i]->peer);
                    const bool known = m_byId.count(from) != 0;
                    const net::PeerId peer = Peer(from);
                    if (!known) { out.insert(out.end(), m_events.begin(), m_events.end()), m_events.clear(); }
                    const auto* data = static_cast<const std::byte*>(msgs[i]->data);
                    out.push_back({net::NetEvent::Type::Message, peer, std::uint8_t(c), m_arena.Copy({data, std::size_t(std::max(msgs[i]->size, 0))}), {}});
                    m_stats.bytesReceived += std::size_t(std::max(msgs[i]->size, 0));
                    m.api.Message_Release(msgs[i]);
                }
                if (n < 32) { break; }
            }
        }
    }
    net::TransportStats Stats(net::PeerId) const override {
        net::TransportStats s = m_stats;
        s.encrypted = true, s.relayed = true; // (Steam encrypts; the route may be relayed)
        return s;
    }
    std::string PeerIdentity(net::PeerId peer) const override {
        const auto it = m_byPeer.find(peer.value);
        return it == m_byPeer.end() ? std::string() : "steam:" + std::to_string(it->second);
    }
    std::string LocalIdentity() const override { return "steam:" + std::to_string(m.api.User_GetSteamID(m.user)); }

private:
    SteamNetworkingIdentity Identity(std::uint64_t id) const {
        SteamNetworkingIdentity who{};
        m.api.Identity_SetSteamID64(&who, id);
        return who;
    }
    void Close(std::uint64_t id) { const SteamNetworkingIdentity who = Identity(id); m.api.Msg_CloseSessionWithUser(m.msgs, who); }
    net::PeerId Peer(std::uint64_t id) {
        if (const auto it = m_byId.find(id); it != m_byId.end()) { return {it->second}; }
        const std::uint32_t p = m_next++;
        m_byId[id] = p, m_byPeer[p] = id;
        m_events.push_back({net::NetEvent::Type::Connected, {p}, 0, {}, {}}); // (sessions open on the first message)
        return {p};
    }

    SteamModule::State& m;
    net::TransportDesc m_desc;
    bool m_listening = false;
    std::uint32_t m_next = 1;
    std::unordered_map<std::uint64_t, std::uint32_t> m_byId;
    std::unordered_map<std::uint32_t, std::uint64_t> m_byPeer;
    std::vector<net::NetEvent> m_events;
    net::NetPayloadArena m_arena;
    net::TransportStats m_stats;
};

} // namespace

/// DLC ownership: Steam's answer when it is running, else the offline rule.
class SteamEntitlements final : public Entitlements {
public:
    SteamEntitlements(const SteamConfig& config, const Api* api, void* apps) : m_config(config), m_api(api), m_apps(apps) {}
    bool Owns(std::string_view id) const override {
        for (const auto& [contentId, appId] : m_config.dlc) {
            if (contentId != id) { continue; }
            if (m_api && m_apps && m_api->Apps_BIsSubscribedApp) { return m_api->Apps_BIsSubscribedApp(m_apps, appId); }
            return m_config.ownAllOffline;
        }
        return false; // (not a DLC this game knows)
    }

private:
    const SteamConfig& m_config;
    const Api* m_api;
    void* m_apps;
};

SteamModule::SteamModule(SteamConfig config) : m_config(config), m_state(std::make_unique<State>()) {}
SteamModule::~SteamModule() = default;

bool SteamModule::SteamRunning() const { return m_state && m_state->running; }

bool SteamModule::Initialize(EngineContext& ctx) {
    State& s = *m_state;
    std::string error;
    auto offline = [&](const std::string& why) {
        if (ctx.log) { ctx.log->Info("Steam", "not available ({}): achievements and stats stay in the save folder", why); }
        m_service = std::make_unique<OfflineOnlineService>(ctx.files);
        ctx.services->Provide<IOnlineService>(m_service.get(), ctx.owner);
        m_entitlements = std::make_unique<SteamEntitlements>(m_config, nullptr, nullptr);
        ctx.services->Provide<Entitlements>(m_entitlements.get(), ctx.owner);
        return true;
    };
    if (!s.api.Load(error)) { return offline(error); }
    if (m_config.restartThroughSteam && s.api.RestartAppIfNecessary(m_config.appId)) {
        if (ctx.log) { ctx.log->Info("Steam", "relaunching through Steam"); }
        return false; // (Steam starts the game again)
    }
    if (m_config.writeAppIdFile) { // development: steam_appid.txt tells the client which app this is
        std::string existing;
        if (!ReadFileUtf8("steam_appid.txt", existing)) {
            if (std::FILE* f = OpenFileUtf8("steam_appid.txt", "wb")) { const std::string id = std::to_string(m_config.appId); std::fwrite(id.data(), 1, id.size(), f), std::fclose(f); }
        }
    }
    char message[1024] = {};
    if (const int r = s.api.InitFlat(message); r != 0) {
        return offline(r == 2 ? "the Steam client is not running" : r == 3 ? "the Steam client is out of date" : (message[0] ? message : "init failed"));
    }
    s.api.ManualDispatch_Init();
    s.pipe = s.api.GetHSteamPipe();
    s.user = s.api.SteamUser(), s.friends = s.api.SteamFriends(), s.utils = s.api.SteamUtils(), s.stats = s.api.SteamUserStats();
    s.storage = s.api.SteamRemoteStorage(), s.mm = s.api.SteamMatchmaking(), s.ugc = s.api.SteamUGC(), s.msgs = s.api.SteamNetworkingMessages();
    if (!s.user || !s.friends || !s.utils || !s.stats) { s.api.Shutdown(); return offline("interfaces missing"); }
    s.appId = s.api.Utils_GetAppID(s.utils);
    s.running = true;
    m_service = std::make_unique<SteamOnlineService>(s);
    ctx.services->Provide<IOnlineService>(m_service.get(), ctx.owner);
    m_entitlements = std::make_unique<SteamEntitlements>(m_config, &s.api, s.api.SteamApps ? s.api.SteamApps() : nullptr);
    ctx.services->Provide<Entitlements>(m_entitlements.get(), ctx.owner);
    ctx.scheduler->Add("Steam.Callbacks", Phase::Input, [this](World&, const FrameTime&) { m_service->Update(); }, ctx.owner);
    if (ctx.log) { ctx.log->Info("Steam", "signed in as {} (app {})", m_service->LocalUser().name, s.appId); }
    return true;
}

void SteamModule::Shutdown(EngineContext&) {
    if (m_state && m_state->running) {
        m_service->LeaveLobby();
        m_state->api.Shutdown();
        m_state->running = false;
    }
    m_service.reset();
}

std::unique_ptr<net::INetTransport> SteamModule::CreateTransport() {
    if (!SteamRunning() || !m_state->msgs) { return nullptr; }
    return std::make_unique<SteamTransport>(*m_state);
}

} // namespace macro::steam
