# Peer-to-peer networking: what we want, what we have, what Steam gives, and where our interface goes

Status: proposal for discussion (22 Dec 2026). Decisions marked **OPEN** are the user's.

## 1. What we want (features)

Games and uses this has to carry, from the TODO and the design asks so far:

| Use | Needs |
|---|---|
| Turbo Racers / fighting-style **rollback** (2-8 players) | small unreliable input packets every tick, redundancy, lowest possible latency, a direct link when possible |
| **Client-server** (dedicated or listen server, late join) | unreliable snapshots + reliable events, many clients on one host |
| **Voice** (64 players, decode the loudest / nearest N) | small unreliable unordered packets at 50/s, no head-of-line blocking, per-peer routing |
| **Social / VR worlds** (VRChat-like: avatars, mods) | large reliable transfers (avatar, mod, world files) that never starve input / voice, progress reporting, many peers |
| Distributed baking / LAN jobs (later) | bulk reliable throughput on a trusted LAN |
| Browser builds | WebRTC data channels (P2P) / WebSocket (server) |

From that, the transport layer has to offer:

1. **Delivery modes**: reliable ordered; unreliable (unordered); unreliable *sequenced* (drop older); large reliable
   messages (MBs) fragmented with progress.
2. **Lanes / priorities**: input and voice ahead of bulk transfers on the same connection.
3. **Finding and reaching peers**: IP:port; LAN discovery; invite code / QR; Steam friends / lobbies (SteamID); later our
   own account / rendezvous service.
4. **NAT traversal**: direct IPv6; UPnP / NAT-PMP / PCP port opening; UDP hole punching through a rendezvous
   (signalling); relay fallback (Steam's relay network; a peer relaying for two others; a self-hostable relay).
5. **Security**: encrypted and authenticated links, peer identity (who is this really), anti-spoofing, rate limits,
   no IP leak where the store hides it.
6. **Quality signals**: RTT, jitter, loss, bandwidth estimate, queue time; connection-state events with reasons.
7. **Mesh routing**: per-link costs, relay through the best peer when a direct link is bad (from the TODO).
8. **Testing**: simulated latency / jitter / loss / reordering on every backend, deterministic loopback.
9. **Performance per watt**: batched sends, one syscall per poll, no allocation per message (today `NetEvent` owns a
   `std::vector` per message), receive buffers handed out and returned.

## 2. What we have

- `INetTransport` (layer 1): peers, channels (`Reliable`, `UnreliableSequenced`), `Listen(port)` / `Connect(address)`,
  `Send` / `Broadcast` / `Poll(events)`, stats. Backends: **Loopback** (simulated conditions, tests) and **ENet** (UDP,
  IPv4, desktop). WebSocket / WebRTC are declared only. (The header's "no backend yet" comment is stale.)
- `ISession` (layer 2): `NetSession` client-server (Hello / Welcome / roster, inputs, snapshots through `IReplicator` /
  `EcsReplicator`), `RollbackSession` GGPO-style P2P in a **star through the host** (only the host needs a port).
- `NetModule`: `--server` / `--connect`, headless dedicated server.
- `IOnlineService` (core): store features incl. **lobbies** (create / join / data) - no implementation yet.
- Missing: identity-based addressing, unordered unreliable, big messages, lanes, encryption, NAT traversal, discovery,
  relays, voice transport, Steam module.

## 3. What Steamworks gives (SDK in /home/claude/work/sdk, never committed)

| API | What it does | Notes for us |
|---|---|---|
| `ISteamNetworkingSockets` | Connection-oriented messages to an **identity** (SteamID) on a virtual port, or to an IP. Reliable (ordered, up to 512 KB, fragmented) and unreliable (**unordered, not sequenced**) messages; Nagle / NoDelay flags; **lanes** with priorities and weights (`ConfigureConnectionLanes`); batched `SendMessages`; **poll groups**; connection status callbacks with reasons; real-time status (ping, quality, queue, send rate); encryption + authentication built in | The best match for our layer 1. Sequencing of unreliable traffic must be ours (a sequence number in our header) |
| Steam Datagram Relay (SDR) | Every P2P connection can go through Valve's relays: NAT traversal, DDoS protection, IPs hidden, ping-optimised routes | Free on Steam; the reason to use Steam's transport at all |
| `ISteamNetworkingUtils` | Ping location, estimated ping between two peers without connecting, relay network status, fake network conditions (lag / loss config values) | Matchmaking by ping; testing |
| `ISteamNetworkingMessages` | Connectionless "UDP-like" messages to an identity with channels; sessions open on first send | Simpler, but no lanes / stats per connection; fine for voice or tiny games |
| Custom signalling (`ConnectP2PCustomSignaling`) | ICE P2P through Steam's stack with *our* signalling | Lets Steam's stack punch holes using our rendezvous |
| `ISteamMatchmaking` lobbies | Lobby create / join / search, lobby + member data, lobby chat messages, invites via the overlay | Rendezvous and signalling for us (exchange "how to reach me") |
| `ISteamFriends` | Rich presence `connect` string, "join game" from the friends list | Invites |
| `ISteamUser` auth tickets | Prove identity to a host / server | Identity for non-Steam transports too |
| `ISteamGameServer` | Dedicated servers, server browser, hosted (Valve data centre) servers | Later |
| Voice (`ISteamUser::GetVoice`) | Steam's own voice capture + codec | We use our own Opus path (works off Steam); keep in mind |
| FakeIP | IPv4-looking addresses for legacy code | Not needed |

Valve's **GameNetworkingSockets** (open source, BSD) has the same API as `ISteamNetworkingSockets` without Steam (no SDR
relays; P2P needs your own signalling + STUN/TURN). As far as I know it pulls in protobuf and a crypto library
(OpenSSL / libsodium / BCrypt) and its ICE uses WebRTC's native ICE code - heavy for our "learnable, small" goal. To
verify before deciding.

## 4. Where the interface should sit

Layers, bottom up:

```
L4  Matchmaking / rendezvous   lobbies, invites, LAN discovery, presence     (IOnlineService lobbies + our discovery)
L3  Session                    players, topology, rollback / client-server  (ISession: exists)
L2  Message transport          connections to peers, lanes, delivery modes  (INetTransport: exists, to extend)
L1  Datagram / link            sockets, hole punching, relays, encryption   (inside our own L2 implementation only)
```

Options for the line between "ours" and "Steam's":

| Integrate at | Steam maps to | Our own implementation | Verdict |
|---|---|---|---|
| **L1 datagrams** (we build reliability, lanes, fragmentation once, over any unreliable pipe) | `ISteamNetworkingMessages` unreliable / Sockets unreliable as a pipe | UDP socket | One reliability layer everywhere and full control (mesh relay headers, stats), but we re-implement what Steam already does well (congestion control, encryption) and lose Steam's lanes / status. More work, less gain |
| **L2 message transport** (connections, lanes, reliable / unreliable, big messages) | `ISteamNetworkingSockets` almost 1:1 | our UDP transport (L1 inside it), ENet meanwhile, Loopback, WebRTC | **Recommended.** It is the layer Steam is strongest at, ours stays small, sessions / replication / voice don't care which is below |
| **L3 session** | Steam has no session layer | - | Too high: every backend would re-implement rollback / snapshots |

So: **extend `INetTransport` into the L2 interface Steam's sockets already look like**, and add an **L4 rendezvous
interface** (lobbies, invites, discovery, signalling) that Steam lobbies and our own LAN / invite-code path both
implement. Sequencing ("drop older unreliable") and redundancy stay in a thin shared layer *above* L2, so every backend
behaves the same.

### Proposed L2 shape (sketch)

```cpp
struct PeerAddress { enum Kind { Ip, Identity, Invite } kind; std::string text; std::uint16_t port = 0; }; // "1.2.3.4", "steam:7656...", "MCR-7K2Q-..."
enum class Delivery : std::uint8_t { Reliable, Unreliable };          // sequencing: a shared helper above
struct LaneDesc { std::uint8_t priority = 0; std::uint16_t weight = 1; };
struct ConnectionInfo { PeerId peer; std::string identity; bool relayed, encrypted; float rttMs, loss, jitterMs, sendRateKbps; };
class INetTransport {
    bool Listen(const ListenDesc&);                                  // port and / or virtual port
    PeerId Connect(const PeerAddress&, const ConnectDesc&);
    void Accept(PeerId) / Reject(PeerId, reason);                    // incoming requests are events; the session decides
    void Close(PeerId, int reason, std::string_view why);
    void ConfigureLanes(PeerId, std::span<const LaneDesc>);
    bool Send(PeerId, lane, Delivery, std::span<const std::byte>, SendFlags = {});  // copies into its own buffers
    void Flush();
    std::size_t Poll(MessageSink&);                                  // borrowed buffers: no allocation per message
    ConnectionInfo Info(PeerId) const;
    std::string LocalIdentity() const;
};
```

Our own implementation (L1 inside): one UDP socket (IPv6 dual-stack), handshake with X25519 + ChaCha20-Poly1305
(a small vendored library such as Monocypher), reliable / unreliable / fragmented messages with lanes, a simple
congestion control, hole punching with candidates exchanged through L4, UPnP / NAT-PMP / PCP, and relaying through a
peer. ENet stays as the backend until ours passes the same tests.

## 5. Questions to decide (OPEN)

1. **Layer**: L2 message transport (recommended) vs L1 datagrams.
2. **Our own implementation**: write our own UDP transport (recommended: small, ours, works on the web via the same
   model), keep ENet and add the missing parts, or vendor GameNetworkingSockets (same API as Steam, heavy dependencies).
3. **Rendezvous / relay without Steam**: invite codes + UPnP + IPv6 + peer relay only for now, or also a small
   self-hostable rendezvous + relay server (the dedicated-server binary could do it).
4. **Scale target**: 8-player rollback + 64 voice, or VRChat-like rooms with hundreds (interest management, relays as
   forwarding nodes).
5. **Order**: L2 interface + Steam backend first (fast real-world P2P on Steam), or our own UDP backend first.
