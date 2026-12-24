// voice_chat: a group voice + text chat, the networking demo. This file is only the window: the room is
// net::ChatRoom (modules/net: hosting, invite codes, LAN discovery, direct / relayed links, text, positions, Opus
// voice placed by dsp::Panner2D) and the voices play through VoicePlayback (modules/audio). Click the map (or use the
// arrow keys) to move; voices pan and fade with where people stand. Headless test: MACRO_MODULE_TEST=chat.
//
// In a browser (zig build -Dtarget=wasm32-wasi: zig-out/web/voice_chat.html) it joins over WebSocket - by default
// "/ws" on the page's own server, which tools/web/serve_https.py forwards to a host's ws:// port. Hosting needs the
// desktop app (or macro_relay).
#include <deque>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/audio/VoicePlayback.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/audio/IAudioInput.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/net/ChatRoom.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/UiModule.hpp"
#include "macro/core/audio/AcousticModem.hpp"

using namespace macro;

namespace {

double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

constexpr const char* kPage = R"HTML(<!DOCTYPE html>
<html><head><style>
body { margin: 0; background: #14161c; color: #e6e8ee; font-size: 16px; }
.bar { display: flex; flex-wrap: wrap; gap: 8px; padding: 10px 14px; background: #1d2029; align-items: center; }
.bar input { flex: 1 1 130px; min-width: 110px; max-width: 260px; }
input { background: #262a36; color: #e6e8ee; border: 1px solid #3a4050; padding: 6px 8px; }
button { background: #3b5bdb; color: #fff; border: none; padding: 7px 14px; }
button:focus, button:hover { background: #4c6ef5; }
#status { color: #9aa3b5; margin-left: auto; }
#invite { color: #8ce99a; padding: 4px 14px; font-size: 14px; }
#invite-qr { width: 132px; height: 132px; margin: 0 14px; display: none; }
.main { display: flex; flex-wrap: wrap; gap: 14px; padding: 14px; }
#map { position: relative; flex: 3 1 340px; max-width: 900px; aspect-ratio: 9 / 7; background: #1b1e27; border: 1px solid #2e3340; }
.dot { position: absolute; width: 120px; height: 56px; text-align: center; font-size: 14px; color: #cfd5e3; display: none; }
.dot .disc { width: 24px; height: 24px; margin: 0 auto; border-radius: 12px; background: #5c677d; }
.dot.me .disc { background: #3b5bdb; }
.dot.talking .disc { background: #51cf66; }
.side { display: flex; flex-direction: column; flex: 2 1 280px; gap: 10px; }
#members { background: #1b1e27; border: 1px solid #2e3340; padding: 8px 12px; height: 140px; font-size: 14px; }
.member { display: none; }
#log { background: #1b1e27; border: 1px solid #2e3340; padding: 8px 12px; height: 260px; overflow: hidden; font-size: 14px; }
.sys { color: #8a93a6; }
.row { display: flex; gap: 8px; }
#say { flex: 1; }
#meter { height: 6px; width: 0px; background: #51cf66; }
.lan { color: #9aa3b5; font-size: 14px; padding: 0 14px; }
@media (max-width: 600px) { .main { padding: 10px; gap: 10px; } #members { height: 80px; } #log { height: 150px; } } /* phones: all of it fits */
</style></head><body>
<div class="bar">
  <input id="name" value="player">
  <input id="room" value="lobby">
  <input id="key" placeholder="room key (optional)">
  <input id="server" placeholder="invite code, host:port#mcr:... or ws://...">
  <button action="join">Join</button>
  <button action="host">Host</button>
  <button action="leave">Leave</button>
  <button id="mute" action="mute">Mute</button>
  <button action="play-invite" title="play the invite as modem sound (for a phone call)">Invite sound</button>
  <button action="hear-invite" title="read an invite sound from the last 12 s of the microphone">Hear invite</button>
  <span id="status">not connected</span>
</div>
<div id="invite"></div>
<img id="invite-qr" alt="invite as a QR code">
<div id="lan" class="lan"></div>
<div class="main">
  <div id="map"></div>
  <div class="side">
    <div id="meter"></div>
    <div id="members"></div>
    <div id="log"></div>
    <div class="row"><input id="say" placeholder="message (Enter sends)" action="say"><button action="say">Send</button></div>
  </div>
</div>
</body></html>)HTML";

constexpr int kSlots = 32; // members shown (the map and the list)
constexpr float kRoomW = 900.0f, kRoomH = 700.0f; // the room's coordinates (shared by every peer; the map scales them to its size)

class ChatModule final : public IModule {
public:
    std::string_view Name() const override { return "Voice chat"; }
    bool Initialize(EngineContext& ctx) override {
        m_screens = ctx.services->Get<ui::UiScreens>();
        if (m_screens) { m_screens->matchWindow = true; } // a page: CSS px follow the window (phones get the narrow layout)
        m_streams = ctx.services->Get<IAudioStreams>();
        m_mic = ctx.services->Get<IAudioInput>();
        m_input = ctx.services->Get<IInput>();
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_codecs = ctx.services->Get<IMediaCodecs>();
        m_world = ctx.world, m_log = ctx.log;
        if (!m_screens || !m_codecs) { ctx.log->Error("Chat", "needs the UI and media modules"); return false; }
        m_session = std::make_unique<net::ChatRoom>(*m_codecs);
        if (m_streams && m_world) { m_voices = std::make_unique<VoicePlayback>(*m_streams, *m_world, 2); }
        m_doc = &m_screens->Open("chat");
        ui::LoadHtml(*m_doc, kPage);
        const ui::NodeId map = m_doc->FindById("map"), members = m_doc->FindById("members");
        for (int i = 0; i <= kSlots; ++i) { // slot kSlots: ourselves
            const ui::NodeId dot = m_doc->Add(map, "div");
            (*m_doc)[dot].classes = {"dot"};
            (*m_doc)[m_doc->Add(dot, "div")].classes = {"disc"};
            m_dots.push_back({dot, m_doc->Add(dot, "div")});
            if (i < kSlots) { const ui::NodeId row = m_doc->Add(members, "div"); (*m_doc)[row].classes = {"member"}; m_rows.push_back(row); }
        }
#if defined(__wasi__)
        m_doc->SetValue("server", "/ws"), m_fields["server"] = "/ws"; // the page's own server (serve_https.py)
#endif
        ctx.events->Subscribe<ui::UiActionEvent>([this](const ui::UiActionEvent& e) { OnAction(std::string(e.action)); }, ctx.owner);
        ctx.events->Subscribe<ui::UiTextChangedEvent>([this](const ui::UiTextChangedEvent& e) { m_fields[std::string(e.id)] = std::string(e.value); }, ctx.owner);
        ctx.log->Info("Chat", "ready (microphone: {})", m_mic ? "on" : "none");
        ctx.scheduler->Add("VoiceChat", Phase::Update, [this](World&, const FrameTime&) { Tick(); });
        return true;
    }
    void Shutdown(EngineContext&) override { m_voices.reset(), m_session.reset(); }

private:
    std::string Field(const char* id) const {
        if (const auto it = m_fields.find(id); it != m_fields.end()) { return it->second; }
        const ui::NodeId n = m_doc->FindById(id);
        for (const auto& [k, v] : n == ui::kNoNode ? decltype((*m_doc)[0].attributes){} : (*m_doc)[n].attributes) { if (k == "value") { return v; } }
        return {};
    }
    /// The invite as a QR code a phone can scan (UiModule draws <img src="qr:TEXT">); empty hides it.
    void ShowInviteQr(const std::string& invite) {
        ui::Node& img = (*m_doc)[m_doc->FindById("invite-qr")];
        img.src = invite.empty() ? std::string() : "qr:" + invite, img.image = {}; // (a new src: drawn again)
        img.inlineStyle = invite.empty() ? "display: none" : "display: block";
    }
    void Log(const std::string& text, bool system) {
        m_log->Info("Chat", "{}", text); // (TAS scripts wait on these)
        const ui::NodeId n = m_doc->Add(m_doc->FindById("log"), "div", text);
        if (system) { (*m_doc)[n].classes = {"sys"}; }
        m_logLines.push_back(n);
        if (m_logLines.size() > 14) { (*m_doc)[m_logLines.front()].inlineStyle = "display: none"; m_logLines.erase(m_logLines.begin()); }
        m_doc->InvalidateStyles();
    }
    void OnAction(const std::string& action) {
        const std::string name = Field("name").empty() ? "player" : Field("name"), room = Field("room").empty() ? "lobby" : Field("room");
        if (action == "host" || action == "join") {
            StartMicrophone(); // (on a click: browsers ask for the microphone only after a user gesture)
            m_session->Leave();
            m_session->roomKey = Field("key");
            const bool ok = action == "host" ? m_session->Host(name, room) : m_session->Join(Field("server"), name, room);
#if defined(__wasi__)
            const char* failed = action == "host" ? "hosting needs the desktop app - Join a host instead" : "could not join";
#else
            const char* failed = "could not open a UDP port";
#endif
            Log(ok ? (action == "host" ? "hosting " + room : "joining " + room) : failed, true);
            if (ok && m_session->Hosting() && m_session->HostWebPort()) { Log("browsers: ws port " + std::to_string(m_session->HostWebPort()) + " (serve it with tools/web/serve_https.py)", true); }
            (*m_doc)[m_doc->FindById("invite")].text = m_session->Hosting() ? "invite: " + m_session->Invite() : "";
            ShowInviteQr(m_session->Hosting() ? m_session->Invite() : "");
        } else if (action == "play-invite") { // the invite as sound: a phone call, a voice message, a speaker by a mic
            const std::string invite = m_session->Hosting() ? m_session->Invite() : Field("server");
            if (invite.empty()) { Log("no invite to play (Host first, or paste one)", true); return; }
            const std::vector<float> mono = audio::ModemEncode({reinterpret_cast<const std::uint8_t*>(invite.data()), invite.size()}, 48000);
            m_modemOut.clear();
            for (float v : mono) { m_modemOut.push_back(v), m_modemOut.push_back(v); } // (the voices are stereo)
            m_modemAt = 0;
            Log("playing the invite as sound (" + std::to_string(int(audio::ModemDurationSeconds(invite.size()) + 0.5)) + " s)", true);
        } else if (action == "hear-invite") {
            const std::vector<float> heard(m_heard.begin(), m_heard.end());
            const auto got = audio::ModemDecode(heard, 48000);
            if (!got) { Log(m_micStarted ? "no invite sound in the last 12 s" : "no microphone", true); return; }
            const std::string invite(got->begin(), got->end());
            m_doc->SetValue("server", invite), m_fields["server"] = invite;
            Log("heard an invite: " + invite + " (press Join)", true);
        } else if (action == "leave") {
            m_session->Leave();
            Log("left", true);
            ShowInviteQr("");
        } else if (action == "mute") {
            m_session->muted = !m_session->muted;
            (*m_doc)[m_doc->FindById("mute")].text = m_session->muted ? "Unmute" : "Mute";
        } else if (action == "say" || action == "submit") {
            m_session->SendText(Field("say"));
            m_doc->SetValue("say", ""), m_fields["say"].clear();
        }
    }
    void StartMicrophone() {
        if (!m_mic || m_micStarted) { return; }
        AudioInputConfig c;
        c.sampleRate = 48000, c.channels = 1;
        m_micStarted = m_mic->Open(c) && m_mic->Start();
        m_log->Info("Chat", "microphone: {}", m_micStarted ? "starting" : "unavailable");
    }
    Vec2 Pointer() const { // window -> canvas px (as UiModule does)
        const Vec2 window = m_input->WindowSize(), viewport = m_r2->ViewportPixels();
        if (window.x <= 0 || window.y <= 0) { return {-1, -1}; }
        const Vec2 px{m_input->MousePosition().x * viewport.x / window.x, m_input->MousePosition().y * viewport.y / window.y};
        const Vec2 norm = m_r2->Canvas().ToNorm(px);
        return {norm.x * m_screens->reference.x, (1.0f - norm.y) * m_screens->reference.y};
    }
    void Tick() {
        const double now = NowMs();
        // microphone in, network, voices out
        std::vector<float> mic;
        if (m_mic && m_micStarted) { mic.resize(m_mic->Available()); mic.resize(m_mic->Read(mic)); }
        for (float v : mic) { m_heard.push_back(v); } // (the last 12 s, for "Hear invite")
        while (m_heard.size() > 48000 * 12) { m_heard.pop_front(); }
        if (m_voices && m_modemAt < m_modemOut.size()) { // "Invite sound": fed as a voice of its own, as fast as it plays
            m_modemAt += m_voices->Feed(kModemVoice, std::span(m_modemOut).subspan(m_modemAt));
            if (m_modemAt >= m_modemOut.size()) { m_modemOut.clear(), m_modemAt = 0; }
        }
        float level = 0;
        for (float s : mic) { level = std::max(level, std::abs(s)); }
        float x = m_session->x(), y = m_session->y();
        if (m_input) {
            const Rect box = (*m_doc)[m_doc->FindById("map")].box;
            const Vec2 p = Pointer();
            const float sx = kRoomW / std::max(box.max.x - box.min.x, 1.0f), sy = kRoomH / std::max(box.max.y - box.min.y, 1.0f); // map px -> room
            if (m_input->IsMouseDown(MouseButton::Left) && p.x >= box.min.x && p.y >= box.min.y && p.x < box.max.x && p.y < box.max.y) { x = (p.x - box.min.x) * sx, y = (p.y - box.min.y) * sy; }
            if (!m_doc->FocusedEdit()) {
                x += 6.0f * float(m_input->IsKeyDown(Key::Right) - m_input->IsKeyDown(Key::Left));
                y += 6.0f * float(m_input->IsKeyDown(Key::Down) - m_input->IsKeyDown(Key::Up));
            }
            x = std::clamp(x, 0.0f, kRoomW), y = std::clamp(y, 0.0f, kRoomH);
        }
        m_session->SetPosition(x, y);
        m_session->Update(now, mic);
        Play();
        for (const net::ChatEvent& e : m_session->TakeEvents()) {
            if (e.type == net::ChatEvent::Type::Left && m_voices) { m_voices->Remove(e.from); }
            Log(e.type == net::ChatEvent::Type::Text ? e.who + ": " + e.text : e.text, e.type != net::ChatEvent::Type::Text);
        }
        if (now >= m_nextUi) { Refresh(level); m_nextUi = now + 100; }
    }
    /// Each speaker's stereo (already placed by the room) into its own stream.
    void Play() {
        if (!m_voices) { return; }
        std::vector<float> buf(8192);
        for (net::MeshNodeId s : m_session->Speakers()) { m_voices->Feed(s, std::span<const float>(buf.data(), m_session->ReadAudio(s, buf))); }
    }
    void SetSlot(std::size_t i, const std::string& label, float x, float y, bool talking, bool me) {
        auto [dot, text] = m_dots[i];
        const Rect box = (*m_doc)[m_doc->FindById("map")].box; // room -> map px
        x *= (box.max.x - box.min.x) / kRoomW, y *= (box.max.y - box.min.y) / kRoomH;
        (*m_doc)[dot].inlineStyle = "display: block; left: " + std::to_string(int(x) - 60) + "px; top: " + std::to_string(int(y) - 12) + "px";
        (*m_doc)[dot].classes = {"dot"};
        if (me) { (*m_doc)[dot].classes.push_back("me"); }
        if (talking) { (*m_doc)[dot].classes.push_back("talking"); }
        (*m_doc)[text].text = label;
    }
    void Refresh(float level) {
        (*m_doc)[m_doc->FindById("status")].text = m_session->Status();
        (*m_doc)[m_doc->FindById("meter")].inlineStyle = "width: " + std::to_string(int(std::min(1.0f, level * 4) * 400)) + "px";
        const auto members = m_session->Members();
        for (std::size_t i = 0; i < std::size_t(kSlots); ++i) {
            if (i < members.size()) {
                const net::ChatMember& m = members[i];
                SetSlot(i, m.name, m.x, m.y, m.talking, false);
                (*m_doc)[m_rows[i]].inlineStyle = "display: block";
                (*m_doc)[m_rows[i]].text = (m.talking ? "(talking) " : "") + m.name + " - " + m.route;
            } else {
                (*m_doc)[m_dots[i].first].inlineStyle = "display: none";
                (*m_doc)[m_rows[i]].inlineStyle = "display: none";
            }
        }
        if (m_session->Joined()) { SetSlot(kSlots, Field("name").empty() ? "you" : Field("name"), m_session->x(), m_session->y(), m_session->talking, true); }
        else { (*m_doc)[m_dots[kSlots].first].inlineStyle = "display: none"; }
        // LAN games (Join fills the server field)
        std::string lan;
        for (const net::LanHost& g : m_session->LanHosts()) { lan += (lan.empty() ? "on this network: " : ", ") + g.name; }
        (*m_doc)[m_doc->FindById("lan")].text = lan;
        if (!m_session->LanHosts().empty() && Field("server").empty() && !m_session->Hosting()) {
            const std::string target = m_session->LanHosts().front().Target();
            m_doc->SetValue("server", target), m_fields["server"] = target;
        }
        m_doc->InvalidateStyles();
    }

    ui::UiScreens* m_screens = nullptr;
    ui::Document* m_doc = nullptr;
    IAudioStreams* m_streams = nullptr;
    IAudioInput* m_mic = nullptr;
    IInput* m_input = nullptr;
    IRenderer2D* m_r2 = nullptr;
    IMediaCodecs* m_codecs = nullptr;
    World* m_world = nullptr;
    Logger* m_log = nullptr;
    std::unique_ptr<net::ChatRoom> m_session;
    std::unique_ptr<VoicePlayback> m_voices;
    std::map<std::string, std::string> m_fields;
    std::vector<std::pair<ui::NodeId, ui::NodeId>> m_dots;
    std::vector<ui::NodeId> m_rows, m_logLines;
    double m_nextUi = 0;
    bool m_micStarted = false;
    static constexpr std::uint32_t kModemVoice = 0xFFFFFFF0u; ///< VoicePlayback id of the invite sound
    std::vector<float> m_modemOut;                            ///< invite sound still to play (stereo)
    std::size_t m_modemAt = 0;
    std::deque<float> m_heard;                                ///< the microphone's last 12 s
};

} // namespace

#if defined(__wasi__)
// The browser build: apps/web/web_main.cpp is the host; it asks for the game API and our extra modules.
namespace {
const GameModuleApi kChatApi{kGameAbiVersion, "voice_chat", 0, [](EngineContext*, bool) { return true; }, nullptr, nullptr};
}
MACRO_GAME_ENTRY(kChatApi)
extern "C" void MacroWebAddModules(Engine& engine) {
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ChatModule>());
}
#else
int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Voice chat";
    CommandLine cli("voice_chat", "Group voice and text chat over the engine's peer-to-peer networking (Host, or Join with an invite code).");
    cli.Example("", "the window: Host a room and share the invite, or paste one and Join");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<PlatformModule>(CreateDefaultWindow()));
    engine.AddModule(std::make_unique<InputModule>(CreateDefaultGamepadBackend()));
    engine.AddModule(std::make_unique<MediaModule>());
    engine.AddModule(std::make_unique<RenderModule>());
    engine.AddModule(std::make_unique<AudioModule>(CreateDefaultAudioDevice()));
    engine.AddModule(std::make_unique<ui::UiModule>());
    engine.AddModule(std::make_unique<ChatModule>());
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return engine.ExitCode();
}
#endif
