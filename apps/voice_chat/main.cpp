// voice_chat: a group voice + text chat, the networking demo. Host a room (an in-process rendezvous / relay server;
// others paste the invite code or find it on the LAN), or join a macro_relay server. Players link to each other
// directly when they can (UDP hole punching) and through the server when they cannot. Voice is Opus through the
// media module; each voice is placed by where its speaker stands on the 2D room map (click to move; arrows too).
//
//   voice_chat                          the window (Host / Join)
//   voice_chat --selftest               headless: a host and a guest on this machine exchange text and voice
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include "ChatSession.hpp"
#include "macro/audio/AudioComponents.hpp"
#include "macro/audio/AudioModule.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/core/audio/IAudioInput.hpp"
#include "macro/core/audio/RingBuffer.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"
#include "macro/input/InputModule.hpp"
#include "macro/media/MediaModule.hpp"
#include "macro/net/LanDiscovery.hpp"
#include "macro/platform/PlatformModule.hpp"
#include "macro/render/RenderModule.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"
#include "macro/ui/Markup.hpp"
#include "macro/ui/UiModule.hpp"

using namespace macro;

namespace {

double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

constexpr const char* kPage = R"HTML(<!DOCTYPE html>
<html><head><style>
body { margin: 0; background: #14161c; color: #e6e8ee; font-size: 22px; }
.bar { display: flex; gap: 12px; padding: 16px 24px; background: #1d2029; align-items: center; }
.bar input { width: 260px; }
input { background: #262a36; color: #e6e8ee; border: 1px solid #3a4050; padding: 8px 10px; }
button { background: #3b5bdb; color: #fff; border: none; padding: 9px 18px; }
button:focus, button:hover { background: #4c6ef5; }
#status { color: #9aa3b5; margin-left: auto; }
#invite { color: #8ce99a; padding: 6px 24px; font-size: 18px; }
.main { display: flex; gap: 20px; padding: 20px 24px; }
#map { position: relative; width: 900px; height: 700px; background: #1b1e27; border: 1px solid #2e3340; }
.dot { position: absolute; width: 120px; height: 56px; text-align: center; font-size: 18px; color: #cfd5e3; display: none; }
.dot .disc { width: 28px; height: 28px; margin: 0 auto; border-radius: 14px; background: #5c677d; }
.dot.me .disc { background: #3b5bdb; }
.dot.talking .disc { background: #51cf66; }
.side { display: flex; flex-direction: column; width: 860px; gap: 12px; }
#members { background: #1b1e27; border: 1px solid #2e3340; padding: 10px 14px; height: 200px; font-size: 18px; }
.member { display: none; }
#log { background: #1b1e27; border: 1px solid #2e3340; padding: 10px 14px; height: 380px; overflow: hidden; font-size: 18px; }
.sys { color: #8a93a6; }
.row { display: flex; gap: 10px; }
#say { width: 660px; }
#meter { height: 8px; width: 0px; background: #51cf66; }
.lan { color: #9aa3b5; font-size: 18px; padding: 0 24px; }
</style></head><body>
<div class="bar">
  <input id="name" value="player">
  <input id="room" value="lobby">
  <input id="server" placeholder="invite code or host:port#mcr:...">
  <button action="join">Join</button>
  <button action="host">Host</button>
  <button action="leave">Leave</button>
  <button id="mute" action="mute">Mute</button>
  <span id="status">not connected</span>
</div>
<div id="invite"></div>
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

class ChatModule final : public IModule {
public:
    std::string_view Name() const override { return "Voice chat"; }
    bool Initialize(EngineContext& ctx) override {
        m_screens = ctx.services->Get<ui::UiScreens>();
        m_streams = ctx.services->Get<IAudioStreams>();
        m_mic = ctx.services->Get<IAudioInput>();
        m_input = ctx.services->Get<IInput>();
        m_r2 = ctx.services->Get<IRenderer2D>();
        m_codecs = ctx.services->Get<IMediaCodecs>();
        m_world = ctx.world, m_log = ctx.log;
        if (!m_screens || !m_codecs) { ctx.log->Error("Chat", "needs the UI and media modules"); return false; }
        m_session = std::make_unique<chat::ChatSession>(*m_codecs);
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
        if (m_mic) {
            AudioInputConfig c;
            c.sampleRate = 48000, c.channels = 1;
            if (m_mic->Open(c)) { m_mic->Start(); } else { m_mic = nullptr; }
        }
        ctx.events->Subscribe<ui::UiActionEvent>([this](const ui::UiActionEvent& e) { OnAction(std::string(e.action)); }, ctx.owner);
        ctx.events->Subscribe<ui::UiTextChangedEvent>([this](const ui::UiTextChangedEvent& e) { m_fields[std::string(e.id)] = std::string(e.value); }, ctx.owner);
        ctx.log->Info("Chat", "ready (microphone: {})", m_mic ? "on" : "none");
        ctx.scheduler->Add("VoiceChat", Phase::Update, [this](World&, const FrameTime&) { Tick(); });
        return true;
    }
    void Shutdown(EngineContext&) override { m_session.reset(); }

private:
    std::string Field(const char* id) const {
        if (const auto it = m_fields.find(id); it != m_fields.end()) { return it->second; }
        const ui::NodeId n = m_doc->FindById(id);
        for (const auto& [k, v] : n == ui::kNoNode ? decltype((*m_doc)[0].attributes){} : (*m_doc)[n].attributes) { if (k == "value") { return v; } }
        return {};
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
            m_session->Leave();
            const bool ok = action == "host" ? m_session->Host(name, room) : m_session->Join(Field("server"), name, room);
            Log(ok ? (action == "host" ? "hosting " + room : "joining " + room) : "could not open a UDP port", true);
            m_doc->FindById("invite") != ui::kNoNode ? void((*m_doc)[m_doc->FindById("invite")].text = m_session->Hosting() ? "invite: " + m_session->Invite() : "") : void();
            m_lan.Announce(m_session->Hosting() ? net::LanDiscovery::Announcement{m_session->HostIdentity(), m_session->HostPort(), room + " (" + name + ")"} : net::LanDiscovery::Announcement{});
        } else if (action == "leave") {
            m_session->Leave(), m_lan.Announce({});
            Log("left", true);
        } else if (action == "mute") {
            m_session->muted = !m_session->muted;
            (*m_doc)[m_doc->FindById("mute")].text = m_session->muted ? "Unmute" : "Mute";
        } else if (action == "say" || action == "submit") {
            m_session->SendText(Field("say"));
            m_doc->SetValue("say", ""), m_fields["say"].clear();
        }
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
        if (m_mic) { mic.resize(m_mic->Available()); mic.resize(m_mic->Read(mic)); }
        float level = 0;
        for (float s : mic) { level = std::max(level, std::abs(s)); }
        float x = m_session->x(), y = m_session->y();
        if (m_input) {
            const Rect box = (*m_doc)[m_doc->FindById("map")].box;
            const Vec2 p = Pointer();
            if (m_input->IsMouseDown(MouseButton::Left) && p.x >= box.min.x && p.y >= box.min.y && p.x < box.max.x && p.y < box.max.y) { x = p.x - box.min.x, y = p.y - box.min.y; }
            if (!m_doc->FocusedEdit()) {
                x += 6.0f * float(m_input->IsKeyDown(Key::Right) - m_input->IsKeyDown(Key::Left));
                y += 6.0f * float(m_input->IsKeyDown(Key::Down) - m_input->IsKeyDown(Key::Up));
            }
            x = std::clamp(x, 0.0f, std::max(box.max.x - box.min.x, 1.0f)), y = std::clamp(y, 0.0f, std::max(box.max.y - box.min.y, 1.0f));
        }
        m_session->SetPosition(x, y);
        m_session->Update(now, mic);
        Play();
        for (const chat::ChatEvent& e : m_session->TakeEvents()) { Log(e.type == chat::ChatEvent::Type::Text ? e.who + ": " + e.text : e.text, e.type != chat::ChatEvent::Type::Text); }
        if (now >= m_nextUi) { Refresh(level); m_nextUi = now + 100; }
        m_lan.Update(now);
    }
    /// Each speaker's stereo (already panned and attenuated by ChatSession) into its own stream and emitter.
    void Play() {
        if (!m_streams || !m_world) { return; }
        std::vector<float> buf(8192);
        for (net::MeshNodeId s : m_session->Speakers()) {
            Voice& v = m_voices[s];
            if (!v.ring) {
                v.ring = std::make_shared<AudioRingBuffer>(48000 * 2);
                v.stream = m_streams->Create(v.ring, 2, 48000);
                v.entity = m_world->Create();
                AudioEmitter e;
                e.stream = v.stream, e.playing = true;
                m_world->Add<AudioEmitter>(v.entity, e);
            }
            const std::size_t n = m_session->ReadAudio(s, buf);
            v.ring->Write(std::span<const float>(buf.data(), n));
        }
    }
    void SetSlot(std::size_t i, const std::string& label, float x, float y, bool talking, bool me) {
        auto [dot, text] = m_dots[i];
        (*m_doc)[dot].inlineStyle = "display: block; left: " + std::to_string(int(x) - 60) + "px; top: " + std::to_string(int(y) - 14) + "px";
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
                const chat::Member& m = members[i];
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
        for (const net::LanHost& g : m_lan.Hosts()) { lan += (lan.empty() ? "on this network: " : ", ") + g.name; }
        (*m_doc)[m_doc->FindById("lan")].text = lan;
        if (!m_lan.Hosts().empty() && Field("server").empty() && !m_session->Hosting()) { m_doc->SetValue("server", m_lan.Hosts().front().Target()); m_fields["server"] = m_lan.Hosts().front().Target(); }
        m_doc->InvalidateStyles();
    }

    struct Voice { std::shared_ptr<AudioRingBuffer> ring; std::uint32_t stream = 0; Entity entity{}; };
    ui::UiScreens* m_screens = nullptr;
    ui::Document* m_doc = nullptr;
    IAudioStreams* m_streams = nullptr;
    IAudioInput* m_mic = nullptr;
    IInput* m_input = nullptr;
    IRenderer2D* m_r2 = nullptr;
    IMediaCodecs* m_codecs = nullptr;
    World* m_world = nullptr;
    Logger* m_log = nullptr;
    std::unique_ptr<chat::ChatSession> m_session;
    net::LanDiscovery m_lan;
    std::map<std::string, std::string> m_fields;
    std::vector<std::pair<ui::NodeId, ui::NodeId>> m_dots;
    std::vector<ui::NodeId> m_rows, m_logLines;
    std::map<net::MeshNodeId, Voice> m_voices;
    double m_nextUi = 0;
};

/// Headless: a host and a guest (real UDP on this machine) exchange text, positions and a second of voice.
int SelfTest() {
    auto codecs = CreateDefaultMediaCodecs();
    chat::ChatSession host(*codecs), guest(*codecs);
    if (!host.Host("host", "test", 0)) { std::puts("selftest: cannot host"); return 1; }
    std::printf("invite: %s\n", host.Invite().c_str());
    guest.Join(host.Invite(), "guest", "test");
    host.SetPosition(100, 300), guest.SetPosition(500, 300); // the guest stands 4 m to the host's right
    std::vector<float> tone(960), silence(960, 0.0f);
    bool texted = false;
    int heardText = 0, frames = 0;
    std::size_t audio = 0;
    float left = 0, right = 0;
    const double start = NowMs();
    std::uint32_t phase = 0;
    while (NowMs() - start < 6000) {
        const double now = NowMs();
        const bool joined = host.Joined() && guest.Joined() && !host.Members().empty() && !guest.Members().empty();
        for (float& s : tone) { s = 0.3f * std::sin(float(phase++) * 2 * 3.14159265f * 220 / 48000); }
        host.Update(now, joined ? std::span<const float>(tone) : std::span<const float>(silence));
        guest.Update(now, silence);
        if (joined && !texted) { host.SendText("hello from the host"), texted = true; }
        for (const auto& e : guest.TakeEvents()) { if (e.type == chat::ChatEvent::Type::Text && e.text == "hello from the host") { ++heardText; } }
        host.TakeEvents();
        std::vector<float> buf(8192);
        for (auto s : guest.Speakers()) {
            const std::size_t n = guest.ReadAudio(s, buf);
            for (std::size_t i = 0; i + 1 < n; i += 2) { left += buf[i] * buf[i], right += buf[i + 1] * buf[i + 1]; }
            audio += n / 2;
        }
        if (joined && ++frames > 75 && audio > 48000) { break; }
        // 20 ms a step: the voice frame size, so the mic keeps real time
        while (NowMs() - now < 20) {}
    }
    const auto members = guest.Members();
    const auto stats = guest.VoiceStats();
    std::printf("joined: host %d guest %d, guest sees %zu member(s)%s\n", host.Joined(), guest.Joined(), members.size(),
                members.empty() ? "" : (", route " + members[0].route + ", host at " + std::to_string(int(members[0].x)) + "," + std::to_string(int(members[0].y))).c_str());
    std::printf("text heard: %d, voice samples heard: %zu (decoded %llu, concealed %llu), energy left %.1f right %.1f\n", heardText, audio,
                (unsigned long long)stats.decoded, (unsigned long long)stats.concealed, double(left), double(right));
    // the host is to the guest's left: its voice is louder in the left ear
    const bool ok = host.Joined() && guest.Joined() && heardText == 1 && audio > 24000 && left > right * 2 && !members.empty() && int(members[0].x) == 100;
    std::puts(ok ? "selftest: ok" : "selftest: FAILED");
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    for (int i = 1; i < argc; ++i) { if (std::string_view(argv[i]) == "--selftest") { return SelfTest(); } }
    EngineConfig config;
    config.appName = "Voice chat";
    CommandLine cli("voice_chat", "Group voice and text chat over the engine's peer-to-peer networking (Host, or Join with an invite code).");
    cli.Example("", "the window: Host a room and share the invite, or paste one and Join")
        .Example("--selftest", "headless check: host + guest on this machine exchange text and voice");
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
