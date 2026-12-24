# Peer-to-peer networking: what we want, what we have, what Steam gives, and where our interface goes

Status: decided 22 Dec 2026 15:39 (section 6); building our own stack first.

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
9. **Performance per watt**: batched sends, one syscall per poll, no allocation per message: since 24 Dec
   `NetEvent::payload` is a `NetPayload` view into the transport's reused receive blocks, valid until its next Poll
   (`subsystem_stress --only net` checks 0 allocations in the receiver's Poll over 10k messages; CI runs it).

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

## 6. Decisions (user, 22 Dec 15:39)

1. **One common interface at L2** (message transport) for every backend. Our own P2P stack implements it on top of
   its own lower layers (datagram sockets, hole punching, relays, encryption), which stay internal.
2. **ENet goes**: our stack does client-server as well as P2P; ENet stays only until ours passes the same tests,
   then it is removed.
3. **Both**: invite codes + UPnP / NAT-PMP / PCP + IPv6 + relaying through peers, **and** a small self-hostable
   rendezvous + relay server. Not Steam-only: games ship on itch.io and their own launchers, so everything Steam gives
   must also work without it (Steam is one backend among others).
4. **Limits**: up to **1024 connections** per transport and **128 voice** streams.
5. **Our own first**, Steam backend after.
6. The pipe carries **general data** too (server -> client mod sharing, structs, bytes, files): large reliable messages
   with progress on a low-priority lane, plus a serialisation helper for structs.

## 7. Our stack (v1 protocol)

- **L1 datagrams** (`IDatagramSocket`): a real UDP socket (IPv6 dual-stack, non-blocking, batched receive) or a
  simulated network (deterministic clock, latency / jitter / loss / duplication / reordering) for tests.
- **Handshake** (keys: X25519 + BLAKE2b, AEAD: XChaCha20-Poly1305 - Monocypher, vendored):
  1. `Hello` (client): ephemeral + static public keys, padded to 1200 bytes (no amplification), cookie if it has one.
  2. `Challenge` (server, stateless): a cookie = keyed BLAKE2b of the client's address + key + time bucket, so a
     spoofed address cannot make the server keep state.
  3. `Welcome` (server): its ephemeral + static keys and an AEAD-sealed confirmation; both sides derive the two
     direction keys from ee / es / se Diffie-Hellman results. A peer's identity is its static key's fingerprint
     (`mcr:...`); an invite code can pin the host's fingerprint (no man in the middle).
- **Data packets**: connection id + 64-bit packet number (the AEAD nonce; replay window), encrypted frames: `Ack`
  (largest + 64-packet bitmap), `Message` (lane, flags, sequence, fragment index / count, bytes), `Ping` / `Pong`,
  `Close` (reason).
- **Reliability**: acked packets free their frames; loss by packet threshold (3) or time (9/8 RTT) and a probe
  timeout re-queue reliable frames; ordered delivery per lane; fragments up to 16 MB messages.
- **Lanes**: each channel has a delivery mode, a priority and a weight: strict priority, weighted fair share inside a
  priority (input / voice never wait behind a mod download).
- **Congestion control**: NewReno-style window (slow start, halve on loss), keepalive pings, 10 s timeout.
- **Later phases**: LAN discovery beacon, invite codes / QR, UPnP / NAT-PMP / PCP, hole punching through the
  rendezvous, relaying through a peer, the rendezvous + relay server, MTU probing, WebRTC in the browser, the Steam
  backend.

## 8. Clarifications (22 Dec)

- **Voice limit = per listener, active streams**: a client receives and decodes at most 128 voice streams at once
  (nearest / loudest, chosen by interest management). A server or relay may carry far more in total; a proximity
  game with groups of ~15 where nobody hears more than ~45 people fits easily.
- **Browsers** cannot open raw UDP. By capability:
  - *SSE + HTTP POST* (Datastar's way: a long-lived response streams events down, the client posts up): passes every
    proxy / CDN and is simple, but TCP only - reliable + ordered, no unreliable delivery (one lost packet stalls
    everything behind it), client-server only. Good for UI, turn-based games, lobbies, chat, mod downloads.
  - *WebSocket*: the same TCP limits on one bidirectional connection.
  - *WebTransport* (HTTP/3 / QUIC): client-server with unreliable datagrams and many streams; the server needs
    HTTP/3 + TLS (a certificate). Best fit for real-time browser clients of our server.
  - *WebRTC data channels*: the only browser-to-browser P2P (ICE / DTLS / SCTP).
  Plan (OPEN for the user): SSE/HTTP first, WebTransport for real-time browser clients, WebRTC only for browser P2P.
- **CI machine-to-machine tests**: `p2p` job (tools/ci/ci_runner.py + apps/tools/net_probe). Each runner posts its
  addresses to the results branch **sealed** with ~/.macro-ci/p2p-shared.key (the repo is public: addresses never
  go out in the clear; no key -> job skipped) and dials the others over IPv6 and IPv4. WAN later via Starlink.

## 9. Many-peer emulation (22 Dec)

`apps/tools/net_sim` runs many peers in one process over `SimulatedNetwork`: the real PeerTransport + MeshNode on
every node, a simulated wire with a last mile per node (latency, jitter, loss, up/down bandwidth with a queue), NAT
type (open / cone / symmetric: cone+symmetric and symmetric+symmetric cannot link directly), great-circle distance
and per-pair route detours. Scenarios: 4 profiles (lan, broadband in Europe, global on five continents with fibre /
cable / DSL / 4G / satellite, hostile) x 1..512 players x 3 modes (p2p with relays, p2p direct only, dedicated
server with interest filtering). Workload: 64-byte state, 20 Hz, to every player in view (~45 in big games).
CI job `netsim` shares the 120 scenarios across the machines in `profiles.json` "netsim" (balanced by cost);
traces up to 128 players go to the results branch on full runs. Viewer: `tools/net/net_viz.html`.

First results (one seed):

| profile, players | p2p + relays | p2p direct | server |
|---|---|---|---|
| global, 64 | 98.4% delivered, p50 120 ms | 60% | 99.5%, p50 135 ms |
| global, 512 | 97.6%, p50 120 ms | ~63% | >99% |
| broadband, 64 | ~93% (uplinks saturate) | 80% | 99.7% |
| hostile, 64 | 34% (a third of pairs have no route) | 30% | 94% |

What it says:
- Relays turn most NAT-blocked pairs into working routes (+35-40 points of delivery on mixed networks), at a
  stretch of ~1.3x the ideal path.
- Full p2p fan-out costs each player ~1 Mbit/s upload at 44 peers x 20 Hz: thin uplinks (DSL, 4G) saturate and
  bufferbloat adds hundreds of ms. Big rooms want a server (or players with good uplinks fanning out for others).
- Relay load concentrates on a few open-NAT, high-uplink players (one relays 441 routes, 3.6 Mbit/s): relays need a
  budget per node and spreading.
- Strict-NAT-heavy networks need a relay that is not a player: the self-hostable rendezvous + relay server.
- Congestion control must not treat random radio / satellite loss as congestion (fixed: back off only on queueing
  or heavy loss).

Update (22 Dec, evening): the default workload is now **avatar** (report D: ~124-byte IK-target snapshots at
distance tiers 10 / 5 / 1 Hz for the 5 / next 15 / rest of the ~45 in view); the earlier numbers above are the
`--workload state` game (64 B at 20 Hz to all). With avatars, 64 players: broadband p2p 99.7% delivered (p50 45 ms,
player upload p50 ~320 kbit/s including ~62 B/packet of IP+UDP+crypto+mesh headers), global p2p 99.4% with relays vs
61% direct-only, hostile p2p 57% vs server 95%. Header overhead is now half the payload: batching several
recipients' snapshots is not possible point-to-point, so a fan-out (relay / server) path halves upload as well.

CI p2p job fixes (22 Dec): IPv6 addresses were published with brackets and dialled as "[[...]]" (every IPv6 probe
failed to parse); a family failed if any of its addresses did not answer (VPN / container interfaces); each run
restarted the listener on a new port while older entries still pointed at the old one. Now: bare addresses, a
family works if any address confirms the transfer, and a fixed listener port (47777, MACRO_CI_P2P_PORT) with the
machine's fixed key keeps address + identity across restarts.

Relay budgets + relay server (22 Dec, late): players offer relaying up to 30% of their uplink (over budget: no
offers; near budget: steep cost), and a 4th mode `p2p-relayserver` adds a datacentre relay every player stays linked
to (MeshOptions::alwaysLink), used only when no direct link or player relay is cheaper. Avatar workload, 64 players:

| profile | p2p (budgets) | p2p + relay server | server |
|---|---|---|---|
| broadband | 99.7%, p50 45 ms | 99.8%, p50 45 ms | 99.6% |
| global | 99.4%, p50 120 ms | 99.5%, p50 110 ms | 99.5%, p50 135 ms |
| hostile | 47% (655 pairs no route) | 90% (15 no route), relay server 6.2 Mbit/s | 95% |

Budgets cut hostile p2p from 57% to 47% (thin-uplink relays now refuse instead of overloading): on such networks the
relay server is the answer, which is how the design is meant to fit together. The relay server's cost is modest
(6 Mbit/s for 64 hostile players, 2-3 Mbit/s on broadband / global).

## 10. Manual WAN test (e.g. through the Starlink Mini)

On the machine behind the connection being tested: `net_probe --listen 47777 --seconds 3600` prints an invite code
(MCR1-...: its key fingerprint, port and addresses). On another machine: `net_probe --connect MCR1-... --bulk 8
--seconds 30` dials every address in it (pinned to that key) and reports handshake, RTT p50/p95, loss and an 8 MB
transfer per address. Behind carrier-grade NAT (Starlink's IPv4) inbound IPv4 cannot work without a relay; IPv6 may,
if the router lets unsolicited inbound UDP through to that port. Invite codes only carry the machine's own
addresses so far; a public address learned via UPnP / PCP or a rendezvous comes next.

CI p2p after the source-address fix (22 Dec 20:06, m5-air dialling): all 7 of macmini's IPv6 addresses and both of
xtx-linux's answered (before: one each); ping loss 0.0%; RTT p95 during the 8 MB transfers ~10 ms (before 122-162 ms).
Virtual interfaces (Docker, VM bridges, veth) are no longer advertised.

## 11. Browsers (22 Dec 2026)

Pages cannot send UDP, so browsers join over WebSocket and everything they send goes through the server:

- `WebSocketTransport` (macro/net/WebSocketTransport.hpp): the page's WebSocket in the browser; a small native
  ws:// server and client elsewhere. One message per transport message: `[channel][payload]`; channel bytes
  0xFF / 0xFE are its own RTT pings (the mesh picks relays by link RTT).
- `MultiTransport` puts the UDP and WebSocket transports under one rendezvous server, so browsers and desktop
  players share rooms: `macro_relay --ws-port 47811`, or a desktop host's `ChatRoom::Host(..., webPort)`.
- A browser's mesh runs with `direct = false`; the server does not hand out a keyless peer's address, so desktop
  peers route to browsers through the server straight away.
- https is required for the microphone: `tools/web/serve_https.py zig-out/web --backend 127.0.0.1:47811` serves the
  page and forwards `/ws` (self-signed certificate on a home network: one warning per device).
- CI: `tools/web/chat_web_test.py` (two headless Chrome processes with a fake microphone, through macro_relay).

Next (GLM report 2026-12-22-macro-web-net-wasm-review.md): browser voice through WebRTC media (the browser's Opus
and echo cancellation), WebTransport datagrams for game state, wss fallback kept for older Safari.
