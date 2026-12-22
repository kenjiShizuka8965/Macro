// The voice / text chat's logic, without a window or audio devices (so --selftest can run it headless):
// hosting (an in-process rendezvous + relay server: modules/net Rendezvous.hpp) or joining (a macro_relay server, an
// invite code, a LAN game), text messages (reliable), positions on a 2D room map (unreliable, 10 Hz) and voice
// (Opus through IMediaCodecs: core/audio/Voice.hpp), each speaker placed by 2D DSP: equal-power stereo panning by
// left/right offset, distance attenuation, and a low-pass that muffles far voices.
#pragma once
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "macro/core/audio/Voice.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/Rendezvous.hpp"

namespace chat {

struct Member {
    macro::net::MeshNodeId id = 0;
    std::string name;
    float x = 0, y = 0;    ///< map position (px; 100 px = 1 m)
    bool talking = false;
    std::string route;     ///< "direct", "through a player", "through the server"
};

struct ChatEvent {
    enum class Type { Text, System } type = Type::System;
    std::string who, text;
};

class ChatSession {
public:
    explicit ChatSession(const macro::IMediaCodecs& codecs);
    ~ChatSession();
    /// Hosts: a rendezvous server on UDP `port` in this process (0: any), joined by ourselves. Returns false if the
    /// port cannot be opened. Invite() is then the code others paste.
    bool Host(const std::string& name, const std::string& room, std::uint16_t port = 47810);
    /// Joins a server: "host:port#mcr:..." (macro_relay, a LAN game) or an invite code (MCR1-...).
    bool Join(const std::string& target, const std::string& name, const std::string& room);
    void Leave();
    /// Once a frame: networking, voice in and out. `mic`: mono 48 kHz samples captured since the last call.
    void Update(double nowMs, std::span<const float> mic);
    void SendText(const std::string& text);
    void SetPosition(float x, float y) { m_x = x, m_y = y; }
    /// Post-DSP stereo audio of one speaker (interleaved L, R), up to out.size() samples.
    std::size_t ReadAudio(macro::net::MeshNodeId speaker, std::span<float> out);
    std::vector<macro::net::MeshNodeId> Speakers() const;
    std::vector<Member> Members() const;
    std::vector<ChatEvent> TakeEvents() { return std::exchange(m_events, {}); }
    bool Joined() const;
    bool Hosting() const { return m_server != nullptr; }
    std::string Invite() const { return m_invite; }
    std::string HostIdentity() const { return m_serverT ? m_serverT->LocalIdentity() : std::string(); }
    std::uint16_t HostPort() const { return m_serverT ? m_serverT->LocalPort() : 0; }
    std::string Status() const;
    float x() const { return m_x; }
    float y() const { return m_y; }
    bool muted = false;
    bool talking = false; ///< our own voice activity (for the UI)
    macro::VoiceReceiver::Stats VoiceStats() const;

private:
    struct Peer { float x = 0, y = 0, lowpass[2] = {0, 0}; double lastVoiceMs = -1e9; std::vector<float> stereo; };
    void OnMessage(macro::net::MeshNodeId from, std::span<const std::byte> bytes, double nowMs);
    void Broadcast(std::span<const std::byte> bytes, bool reliable);
    const macro::IMediaCodecs& m_codecs;
    macro::VoiceCodecDesc m_desc;
    // our server (when hosting)
    std::unique_ptr<macro::net::PeerTransport> m_serverT;
    std::unique_ptr<macro::net::MeshNode> m_serverMesh;
    std::unique_ptr<macro::net::RendezvousServer> m_server;
    // our client
    std::unique_ptr<macro::net::PeerTransport> m_t;
    std::unique_ptr<macro::net::MeshNode> m_mesh;
    std::unique_ptr<macro::net::RendezvousClient> m_rv;
    std::unique_ptr<macro::VoiceSender> m_tx;
    std::unique_ptr<macro::VoiceReceiver> m_rx;
    std::map<macro::net::MeshNodeId, Peer> m_peers;
    std::vector<ChatEvent> m_events;
    std::vector<std::pair<macro::net::MeshNodeId, std::vector<std::byte>>> m_pending; ///< reliable messages waiting for a route
    std::string m_name, m_room, m_target, m_invite;
    float m_x = 300, m_y = 200;
    double m_now = 0, m_nextPosition = 0;
    bool m_wasJoined = false;
};

} // namespace chat
