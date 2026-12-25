// Twitch chat viewer with 7TV / BetterTTV / FrankerFaceZ emotes: a demo of the engine as an app toolkit - the
// retained-mode HTML/CSS UI, wss:// through the OS's TLS, the HTTP client, JSON, and animated WebP / GIF / PNG
// images (<img> plays them).
//
//   twitch_chat --channel somechannel      read-only (anonymous: no login), like a stream overlay
//   twitch_chat --offline tests/data/twitch  plays a recorded chat with local emotes (no network: CI, demos)
//
// Chat: IRC over WebSocket (wss://irc-ws.chat.twitch.tv), tags for names, colours and Twitch's own emotes. Third-party
// emotes: the channel's and the global sets of 7TV, BetterTTV and FrankerFaceZ, looked up once the room id is known.
// Emote images are downloaded once into cache://emotes/ and shown from there.
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <cstdlib>
#include "macro/core/FileSystem.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/core/Hash.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Strings.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/net/HttpClient.hpp"
#include "macro/net/WebSocketTransport.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/UiModule.hpp"

using namespace macro;

namespace {

const char* kPage = R"HTML(<!DOCTYPE html><html><head><style>
body { margin: 0; background: #18181b; color: #efeff1; font-size: 15px; }
.bar { display: flex; gap: 10px; padding: 8px 12px; background: #1f1f23; align-items: center; }
#status { color: #adadb8; margin-left: auto; font-size: 13px; }
#chat { padding: 6px 12px; overflow: hidden; height: 640px; }
.msg { padding: 3px 0; line-height: 1.6; }
.name { font-weight: bold; }
.emote { height: 28px; vertical-align: middle; }
.sys { color: #adadb8; font-style: italic; }
</style></head><body>
<div class="bar"><span id="title">Twitch chat</span><span id="status">starting</span></div>
<div id="chat"></div>
</body></html>)HTML";

/// One IRC line: "@tags :prefix COMMAND params :trailing".
struct IrcLine {
    std::map<std::string, std::string> tags;
    std::string prefix, command, channel, text;
};
IrcLine ParseIrc(std::string_view line) {
    IrcLine l;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) { line.remove_suffix(1); }
    auto word = [&]() { const std::size_t sp = line.find(' '); std::string_view w = line.substr(0, sp); line = sp == std::string_view::npos ? std::string_view() : line.substr(sp + 1); return w; };
    if (!line.empty() && line[0] == '@') {
        std::string_view tags = word().substr(1);
        while (!tags.empty()) {
            const std::size_t semi = tags.find(';');
            const std::string_view kv = tags.substr(0, semi);
            const std::size_t eq = kv.find('=');
            l.tags[std::string(kv.substr(0, eq))] = eq == std::string_view::npos ? std::string() : std::string(kv.substr(eq + 1));
            tags = semi == std::string_view::npos ? std::string_view() : tags.substr(semi + 1);
        }
    }
    if (!line.empty() && line[0] == ':') { l.prefix = std::string(word().substr(1)); }
    l.command = std::string(word());
    while (!line.empty() && line[0] != ':') { const std::string_view p = word(); if (!p.empty() && p[0] == '#') { l.channel = std::string(p.substr(1)); } }
    if (!line.empty() && line[0] == ':') { l.text = std::string(line.substr(1)); }
    return l;
}

/// Twitch's own emotes in a message: "emotes=25:0-4,12-16/1902:6-10" -> (byte start, end, id), by start.
std::vector<std::tuple<std::size_t, std::size_t, std::string>> TwitchEmotes(const std::string& tag, const std::string& text) {
    std::vector<std::tuple<std::size_t, std::size_t, std::string>> out;
    std::vector<std::size_t> codepointAt; // character index -> byte offset (Twitch counts code points)
    for (std::size_t i = 0; i < text.size(); ++i) { if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) { codepointAt.push_back(i); } }
    codepointAt.push_back(text.size());
    std::size_t at = 0;
    while (at < tag.size()) {
        const std::size_t slash = std::min(tag.find('/', at), tag.size());
        const std::string_view one = std::string_view(tag).substr(at, slash - at);
        const std::size_t colon = one.find(':');
        if (colon != std::string_view::npos) {
            const std::string id(one.substr(0, colon));
            std::string_view ranges = one.substr(colon + 1);
            while (!ranges.empty()) {
                const std::size_t comma = std::min(ranges.find(','), ranges.size());
                const std::string_view r = ranges.substr(0, comma);
                const std::size_t dash = r.find('-');
                if (dash != std::string_view::npos) {
                    const std::size_t a = std::strtoul(std::string(r.substr(0, dash)).c_str(), nullptr, 10), b = std::strtoul(std::string(r.substr(dash + 1)).c_str(), nullptr, 10);
                    if (a <= b && b + 1 < codepointAt.size()) { out.push_back({codepointAt[a], codepointAt[b + 1], id}); }
                }
                ranges = comma >= ranges.size() ? std::string_view() : ranges.substr(comma + 1);
            }
        }
        at = slash + 1;
    }
    std::sort(out.begin(), out.end());
    return out;
}

class TwitchChat final : public IModule {
public:
    TwitchChat(std::string channel, std::string offline) : m_channel(AsciiLower(channel)), m_offline(std::move(offline)) {}
    std::string_view Name() const override { return "Twitch chat"; }

    bool Initialize(EngineContext& ctx) override {
        m_ctx = ctx, m_log = ctx.log; // (a copy: the engine passes each module a temporary context)
        auto* screens = ctx.services->Get<ui::UiScreens>();
        if (!screens) { ctx.log->Error("Chat", "needs the UI module"); return false; }
        m_doc = &screens->Open("chat");
        ui::LoadHtml(*m_doc, kPage);
        (*m_doc)[m_doc->FindById("title")].text = m_offline.empty() ? "#" + m_channel : "recorded chat";
        if (!m_offline.empty()) {
            ctx.files->Mount("demo", std::make_unique<DirectoryMount>(m_offline));
            if (const auto list = ctx.files->ReadText(Uri{"demo://emotes.json"})) { // offline: name -> local image
                const Json j = Json::Parse(*list);
                for (const auto& [name, file] : j.Members()) { m_emotes[name] = {"demo://" + file.String(), "offline"}; }
            }
            if (const auto chat = ctx.files->ReadText(Uri{"demo://chat.irc"})) {
                std::size_t at = 0;
                while (at < chat->size()) { const std::size_t nl = std::min(chat->find('\n', at), chat->size()); m_replay.push_back(chat->substr(at, nl - at)); at = nl + 1; }
            }
            Status(std::to_string(m_emotes.size()) + " emotes, " + std::to_string(m_replay.size()) + " lines");
        } else {
            m_ws.raw = true;
            net::TransportDesc desc;
            desc.maxMessageBytes = 1u << 20;
            m_peer = m_ws.Connect("wss://irc-ws.chat.twitch.tv:443", desc);
            Status(m_peer.IsValid() ? "connecting" : "cannot connect (no TLS on this system?)");
            Fetch("https://7tv.io/v3/emote-sets/global", Kind::SevenTv);
            Fetch("https://api.betterttv.net/3/cached/emotes/global", Kind::BttvList);
            Fetch("https://api.frankerfacez.com/v1/set/global", Kind::Ffz);
        }
        m_http.UseCodecs(ctx.services->Get<IMediaCodecs>());
        ctx.scheduler->Add("TwitchChat", Phase::Update, [this](World&, const FrameTime& t) { Tick(t); });
        return true;
    }
    void Shutdown(EngineContext&) override {}

private:
    enum class Kind { SevenTv, SevenTvUser, BttvList, BttvUser, Ffz, FfzRoom, Image };
    struct Emote { std::string url, source; };

    void Status(const std::string& s) { (*m_doc)[m_doc->FindById("status")].text = s; }
    void Fetch(const std::string& url, Kind kind, std::string key = {}) {
        if (const std::uint32_t id = m_http.Send({.url = url, .timeoutMs = 20000})) { m_requests[id] = {kind, std::move(key)}; }
    }

    void Tick(const FrameTime& t) {
        if (!m_offline.empty()) { // a recorded line every 0.4 s
            m_replayClock += t.unscaledDeltaTime;
            while (m_replayAt < m_replay.size() && m_replayClock >= 0.4 * double(m_replayAt)) { OnIrc(m_replay[m_replayAt++]); }
        } else {
            m_events.clear();
            m_ws.Poll(m_events);
            for (const net::NetEvent& e : m_events) {
                if (e.type == net::NetEvent::Type::Connected) {
                    Status("joining #" + m_channel);
                    for (const std::string& l : {std::string("CAP REQ :twitch.tv/tags twitch.tv/commands"), std::string("PASS SCHMOOPIIE"), std::string("NICK justinfan54321"), "JOIN #" + m_channel}) { Send(l); }
                } else if (e.type == net::NetEvent::Type::Disconnected) {
                    Status("disconnected: " + e.reason);
                } else if (e.type == net::NetEvent::Type::Message) {
                    const std::string_view text(reinterpret_cast<const char*>(e.payload.data()), e.payload.size());
                    std::size_t at = 0; // (several IRC lines in one message)
                    while (at < text.size()) { const std::size_t nl = std::min(text.find('\n', at), text.size()); OnIrc(text.substr(at, nl - at)); at = nl + 1; }
                }
            }
        }
        m_responses.clear();
        m_http.Poll(m_responses);
        for (net::HttpResponse& r : m_responses) { OnResponse(r); }
    }

    void Send(const std::string& line) { m_ws.Send(m_peer, 0, std::as_bytes(std::span(line))); }

    void OnIrc(std::string_view raw) {
        if (raw.empty()) { return; }
        const IrcLine l = ParseIrc(raw);
        if (l.command == "PING") { Send("PONG :" + l.text); return; }
        if (l.command == "ROOMSTATE" && l.tags.count("room-id") && m_roomId.empty()) {
            m_roomId = l.tags.at("room-id");
            Status("#" + m_channel + " (room " + m_roomId + ")");
            Fetch("https://7tv.io/v3/users/twitch/" + m_roomId, Kind::SevenTvUser);
            Fetch("https://api.betterttv.net/3/cached/users/twitch/" + m_roomId, Kind::BttvUser);
            Fetch("https://api.frankerfacez.com/v1/room/id/" + m_roomId, Kind::FfzRoom);
            return;
        }
        if (l.command == "NOTICE" || l.command == "RECONNECT") { System(l.text.empty() ? l.command : l.text); return; }
        if (l.command != "PRIVMSG") { return; }
        std::string name = l.tags.count("display-name") ? l.tags.at("display-name") : std::string();
        if (name.empty()) { name = l.prefix.substr(0, l.prefix.find('!')); }
        const std::string colour = l.tags.count("color") && !l.tags.at("color").empty() ? l.tags.at("color") : "#a970ff";
        AddMessage(name, colour, l.text, l.tags.count("emotes") ? l.tags.at("emotes") : std::string());
        if (m_log) { m_log->Info("Chat", "{}: {}", name, l.text); } // (TAS scripts wait on these)
    }

    void System(const std::string& text) {
        const ui::NodeId row = m_doc->Add(m_doc->FindById("chat"), "div", text);
        (*m_doc)[row].classes = {"msg", "sys"};
        Keep(row);
    }

    void AddMessage(const std::string& name, const std::string& colour, const std::string& text, const std::string& emoteTag) {
        const ui::NodeId chat = m_doc->FindById("chat");
        const ui::NodeId row = m_doc->Add(chat, "div");
        (*m_doc)[row].classes = {"msg"};
        const ui::NodeId who = m_doc->Add(row, "span", name + ": ");
        (*m_doc)[who].classes = {"name"}, (*m_doc)[who].inlineStyle = "color: " + colour;
        const auto twitch = TwitchEmotes(emoteTag, text);
        std::size_t at = 0;
        std::string pending;
        auto flushText = [&] { if (!pending.empty()) { m_doc->Add(row, "span", pending); pending.clear(); } };
        auto image = [&](const std::string& key, const std::string& url) {
            flushText();
            const ui::NodeId img = m_doc->Add(row, "img");
            (*m_doc)[img].classes = {"emote"};
            ShowEmote(img, key, url);
        };
        while (at < text.size()) {
            const auto tw = std::find_if(twitch.begin(), twitch.end(), [&](const auto& e) { return std::get<0>(e) == at; });
            if (tw != twitch.end()) { // Twitch's own emote
                image("twitch-" + std::get<2>(*tw), "https://static-cdn.jtvnw.net/emoticons/v2/" + std::get<2>(*tw) + "/default/dark/1.0");
                at = std::get<1>(*tw);
                continue;
            }
            const std::size_t end = std::min(text.find(' ', at), text.size());
            const std::string word = text.substr(at, end - at);
            if (const auto e = m_emotes.find(word); e != m_emotes.end()) { image(e->second.source + "-" + word, e->second.url); }
            else { pending += word; }
            if (end < text.size()) { pending += ' '; }
            at = end + 1;
        }
        flushText();
        Keep(row);
        m_doc->InvalidateStyles();
    }

    /// The image for an emote: local (offline) at once; else from cache://emotes, downloaded first if needed.
    void ShowEmote(ui::NodeId img, const std::string& key, const std::string& url) {
        if (url.rfind("demo://", 0) == 0) { (*m_doc)[img].src = url; return; }
        const std::string file = "cache://emotes/" + std::to_string(Fnv1a64(url)) + Extension(url);
        if (m_cached.count(file) || m_ctx.files->Exists(Uri{file})) { m_cached.insert(file), (*m_doc)[img].src = file; return; }
        (*m_doc)[img].text = key.substr(key.find('-') + 1); // (the word until the picture arrives)
        auto& waiting = m_waiting[file];
        if (waiting.empty()) { Fetch(url, Kind::Image, file); }
        waiting.push_back(img);
    }
    static std::string Extension(const std::string& url) {
        for (const char* e : {".webp", ".gif", ".png", ".avif"}) { if (url.size() > 5 && url.find(e, url.size() - 5) != std::string::npos) { return e; } }
        return ".png"; // (Twitch's CDN: PNG; the decoder sniffs the bytes anyway)
    }

    void Keep(ui::NodeId row) { // the newest 150 lines stay
        m_rows.push_back(row);
        while (m_rows.size() > 150) { (*m_doc)[m_rows.front()].inlineStyle = "display: none"; m_rows.pop_front(); }
    }

    void OnResponse(net::HttpResponse& r) {
        const auto it = m_requests.find(r.id);
        if (it == m_requests.end()) { return; }
        const auto [kind, key] = it->second;
        m_requests.erase(it);
        if (!r.error.empty() || r.status != 200) {
            if (kind != Kind::Image && m_log) { m_log->Warn("Chat", "{}: {}", r.url, r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error); }
            return;
        }
        if (kind == Kind::Image) {
            m_ctx.files->Write(Uri{key}, r.body.data(), r.body.size());
            m_cached.insert(key);
            for (ui::NodeId img : m_waiting[key]) { (*m_doc)[img].text.clear(), (*m_doc)[img].src = key; }
            m_waiting.erase(key);
            m_doc->InvalidateStyles();
            return;
        }
        const Json j = Json::Parse(r.Text());
        std::size_t before = m_emotes.size();
        auto seventv = [&](const Json& list) {
            for (const Json& e : list.Items()) {
                const std::string host = std::string(e["data"]["host"]["url"].String(""));
                if (!host.empty()) { m_emotes[std::string(e["name"].String(""))] = {"https:" + host + "/1x.webp", "7tv"}; }
            }
        };
        auto bttv = [&](const Json& list) { for (const Json& e : list.Items()) { m_emotes[std::string(e["code"].String(""))] = {"https://cdn.betterttv.net/emote/" + std::string(e["id"].String("")) + "/1x.webp", "bttv"}; } };
        auto ffz = [&](const Json& sets) {
            for (const auto& [id, set] : sets.Members()) {
                for (const Json& e : set["emoticons"].Items()) { m_emotes[std::string(e["name"].String(""))] = {std::string(e["urls"]["1"].String("")), "ffz"}; }
            }
        };
        switch (kind) {
            case Kind::SevenTv: seventv(j["emotes"]); break;
            case Kind::SevenTvUser: seventv(j["emote_set"]["emotes"]); break;
            case Kind::BttvList: bttv(j); break;
            case Kind::BttvUser: bttv(j["channelEmotes"]), bttv(j["sharedEmotes"]); break;
            case Kind::Ffz: case Kind::FfzRoom: ffz(j["sets"]); break;
            case Kind::Image: break;
        }
        if (m_log) { m_log->Info("Chat", "{} emotes from {} ({} in all)", m_emotes.size() - before, r.url, m_emotes.size()); }
    }

    EngineContext m_ctx{};
    Logger* m_log = nullptr;
    ui::Document* m_doc = nullptr;
    std::string m_channel, m_offline, m_roomId;
    net::WebSocketTransport m_ws;
    net::PeerId m_peer{};
    std::vector<net::NetEvent> m_events;
    net::HttpClient m_http;
    std::vector<net::HttpResponse> m_responses;
    std::map<std::uint32_t, std::pair<Kind, std::string>> m_requests;
    std::map<std::string, Emote> m_emotes;                    ///< word -> image (7TV / BTTV / FFZ, or offline files)
    std::map<std::string, std::vector<ui::NodeId>> m_waiting; ///< cache file -> <img>s waiting for its download
    std::set<std::string> m_cached;
    std::deque<ui::NodeId> m_rows;
    std::vector<std::string> m_replay;
    std::size_t m_replayAt = 0;
    double m_replayClock = 0;
};

} // namespace

#if defined(__wasi__)
// The browser build (zig-out/web/twitch_chat.html?channel=NAME): apps/web/web_main.cpp is the host; the page passes
// the channel as TWITCH_CHANNEL. HTTP goes through fetch(), the chat through the browser's WebSocket.
namespace {
const GameModuleApi kTwitchApi{kGameAbiVersion, "twitch_chat", 0, [](EngineContext*, bool) { return true; }, nullptr, nullptr};
}
MACRO_GAME_ENTRY(kTwitchApi)
extern "C" void MacroWebAddModules(Engine& engine) {
    const char* channel = std::getenv("TWITCH_CHANNEL");
    const char* offline = std::getenv("TWITCH_OFFLINE");
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<TwitchChat>(channel && *channel ? channel : "twitch", offline ? offline : ""));
}
#else
int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Twitch chat";
    std::string channel = "twitch", offline;
    CommandLine cli("twitch_chat", "A Twitch chat viewer with 7TV / BetterTTV / FrankerFaceZ emotes (read-only, no login).");
    cli.Option("--channel", "NAME", "the channel to read", channel).Option("--offline", "DIR", "play DIR/chat.irc with DIR/emotes.json's local images (no network)", offline);
    cli.Example("--channel somechannel", "read a channel's chat");
    cli.Example("--offline tests/data/twitch", "the recorded demo chat");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<TwitchChat>(channel, offline));
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
#endif
