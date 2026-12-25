// A voice + text chat room over the mesh, without a window or audio devices (apps/voice_chat is its UI; games can use
// it for party / proximity chat). Hosting runs a rendezvous + relay server in this process (Rendezvous.hpp), gives
// an invite code and announces on the LAN; joining takes an invite code, "host:port#mcr:..." (a macro_relay server
// or a LAN host). Players link directly where they can and through the server where not. Messages: text
// (reliable, kept until a route exists), map positions (unreliable, 10 Hz), Opus voice (core/audio/Voice.hpp), each
// speaker placed in stereo by dsp::Panner2D from where they stand relative to us.
//
//   net::ChatRoom room(codecs);
//   room.Host("alice", "lobby");               // or room.Join(inviteOrAddress, "bob", "lobby")
//   each frame: room.SetPosition(x, y); room.Update(nowMs, micSamples);
//               for (auto s : room.Speakers()) room.ReadAudio(s, stereo) -> that speaker's audio stream
//               for (auto& e : room.TakeEvents()) show e
#pragma once
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "macro/core/audio/Dsp.hpp"
#include "macro/core/audio/Voice.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/WebSocketTransport.hpp"
#if !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#define MACRO_CHAT_UDP 1 // hosting, UDP links, LAN discovery (not in a browser: it joins over WebSocket, relayed)
#include "macro/net/PeerTransport.hpp"
#endif
#include "macro/net/LanDiscovery.hpp"
#include "macro/net/PortMapping.hpp"
#include "macro/net/Rendezvous.hpp"

namespace macro::net {

struct ChatMember {
    MeshNodeId id = 0;
    std::string name;
    float x = 0, y = 0;    ///< map position (px; 100 px = 1 m)
    bool talking = false;
    std::string route;     ///< "direct", "through a player", "through the server"
    float volume = 1.0f;   ///< what SetVolume set for them (0 = muted)
};

struct ChatEvent {
    enum class Type { Text, Joined, Left, System } type = Type::System;
    MeshNodeId from = 0; ///< who (0 for our own messages and system lines)
    std::string who, text;
};

class ChatRoom {
public:
    explicit ChatRoom(const macro::IMediaCodecs& codecs);
    ~ChatRoom();
    /// Hosts: a rendezvous server on UDP `port` in this process (0: any), joined by ourselves. Returns false if the
    /// port cannot be opened. Invite() is then the code others paste.
    /// Browsers can join too: the host also serves ws:// on `webPort` (0: any; -1: none), for a TLS front such as
    /// tools/web/serve_https.py. Native only (false in a browser).
    bool Host(const std::string& name, const std::string& room, std::uint16_t port = 47810, bool announceOnLan = true, int webPort = 47811);
    /// Joins a server: "host:port#mcr:..." (macro_relay, a LAN game), an invite code (MCR1-...), or a WebSocket
    /// address ("ws://host:port/", in a browser also "wss://..." or "/ws" on the page's own server): over WebSocket
    /// everything goes through the server (browsers cannot link to players directly).
    bool Join(const std::string& target, const std::string& name, const std::string& room);
    void Leave();
    /// Once a frame: networking, voice in and out. `mic`: mono 48 kHz samples captured since the last call.
    void Update(double nowMs, std::span<const float> mic);
    void SendText(const std::string& text);
    void SetPosition(float x, float y) { m_x = x, m_y = y; }
    /// Post-DSP stereo audio of one speaker (interleaved L, R), up to out.size() samples.
    std::size_t ReadAudio(MeshNodeId speaker, std::span<float> out);
    /// One person's loudness for us only: 0 = muted .. 1 = as sent .. up to 4 (quiet microphones). Kept until they leave.
    void SetVolume(MeshNodeId member, float volume);
    float Volume(MeshNodeId member) const;
    std::vector<MeshNodeId> Speakers() const;
    std::vector<ChatMember> Members() const;
    /// Rooms announced on this network (LanHost::Target() is what Join takes); updated by Update.
#if defined(MACRO_CHAT_UDP)
    const std::vector<LanHost>& LanHosts() const { return m_lan.Hosts(); }
#else
    const std::vector<LanHost>& LanHosts() const { static const std::vector<LanHost> none; return none; }
#endif
    std::vector<ChatEvent> TakeEvents() { return std::exchange(m_events, {}); }
    bool Joined() const;
    bool Hosting() const { return m_server != nullptr; }
    std::string Invite() const { return m_invite; }
    std::uint16_t HostWebPort() const; ///< the ws:// port browsers reach (0: none)
    std::string Status() const;
    float x() const { return m_x; }
    float y() const { return m_y; }
    bool muted = false;
    bool mapPort = true; ///< Host asks the router (PCP / NAT-PMP / UPnP) to forward its UDP port; the public address joins the invite
    std::string roomKey; ///< set before Host / Join: the room's key (the first member's key becomes the room's; empty: open)
    bool talking = false; ///< our own voice activity (for the UI)
    macro::VoiceReceiver::Stats VoiceStats() const;

private:
    struct Peer { float x = 0, y = 0; macro::dsp::Panner2D pan; double lastVoiceMs = -1e9; std::vector<float> stereo; };
    std::map<MeshNodeId, float> m_volumes; ///< SetVolume (absent: 1)
    void OnMessage(MeshNodeId from, std::span<const std::byte> bytes, double nowMs);
    void Broadcast(std::span<const std::byte> bytes, bool reliable);
    const macro::IMediaCodecs& m_codecs;
    macro::VoiceCodecDesc m_desc;
    // our server (when hosting)
#if defined(MACRO_CHAT_UDP)
    std::unique_ptr<PeerTransport> m_serverUdp;
    std::unique_ptr<PortMapper> m_portMap;
    bool m_portMapReported = false;
    std::unique_ptr<WebSocketTransport> m_serverWs;
    PeerTransport* m_udp = nullptr; ///< m_t when it is UDP (hole punching, flushing)
    LanDiscovery m_lan;
#endif
    std::unique_ptr<INetTransport> m_serverT; ///< the server's (UDP + WebSocket)
    std::unique_ptr<MeshNode> m_serverMesh;
    std::unique_ptr<RendezvousServer> m_server;
    // our client
    std::unique_ptr<INetTransport> m_t;
    std::unique_ptr<MeshNode> m_mesh;
    std::unique_ptr<RendezvousClient> m_rv;
    std::unique_ptr<macro::VoiceSender> m_tx;
    std::unique_ptr<macro::VoiceReceiver> m_rx;
    std::map<MeshNodeId, Peer> m_peers;
    std::vector<ChatEvent> m_events;
    std::vector<std::pair<MeshNodeId, std::vector<std::byte>>> m_pending; ///< reliable messages waiting for a route
    std::string m_name, m_room, m_target, m_invite;
    float m_x = 300, m_y = 200;
    double m_now = 0, m_nextPosition = 0;
    bool m_wasJoined = false;
};

} // namespace macro::net
