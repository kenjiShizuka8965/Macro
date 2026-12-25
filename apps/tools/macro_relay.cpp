// macro_relay: the self-hostable rendezvous + relay server (modules/net Rendezvous.hpp). Players join rooms by name;
// the server introduces them to each other (with the public addresses it sees, for hole punching) and relays for the
// pairs that cannot link directly. Any machine with a public address (or a forwarded UDP port) can run it.
//
//   macro_relay [--port 47800] [--key relay.key] [--stats 60] [--ws-port 47811] [--max-per-room 128] [--max-rooms 4096]
//               [--token-file FILE] [--relay-kbps 0]
//
// Rooms take a key from their first member (later joins must give the same one) and refuse joins past the limit.
// --token-file makes the server private: only clients that give the token in FILE may join (RendezvousClient::
// accessToken). --relay-kbps caps the uplink the server spends relaying (0: no cap; past it, pairs that can link
// directly are no longer offered the server as a route).
//
// --ws-port also takes browsers over WebSocket (ws://; put tools/web/serve_https.py in front for https/wss), in the
// same rooms as UDP players: they go through the server (browsers cannot link directly).
//
// Prints its address for clients: "<ip>:<port>#mcr:<fingerprint>" per local address (the fingerprint pins the
// server: a client that dials it cannot be answered by anyone else). Keep the key file to keep the identity.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include "macro/net/PortMapping.hpp"
#include "macro/net/Datagram.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/Rendezvous.hpp"
#include "macro/net/WebSocketTransport.hpp"

using namespace macro::net;

int main(int argc, char** argv) {
    int port = 47800, statsSeconds = 60, wsPort = -1, maxPerRoom = 128, maxRooms = 4096, relayKbps = 0;
    std::string keyFile, tokenFile;
    bool mapPort = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") { port = std::atoi(next().c_str()); }
        else if (a == "--key") { keyFile = next(); }
        else if (a == "--stats") { statsSeconds = std::atoi(next().c_str()); }
        else if (a == "--ws-port") { wsPort = std::atoi(next().c_str()); }
        else if (a == "--max-per-room") { maxPerRoom = std::max(1, std::atoi(next().c_str())); }
        else if (a == "--max-rooms") { maxRooms = std::max(1, std::atoi(next().c_str())); }
        else if (a == "--token-file") { tokenFile = next(); }
        else if (a == "--relay-kbps") { relayKbps = std::max(0, std::atoi(next().c_str())); }
        else if (a == "--map") { mapPort = true; }
        else {
            std::printf("usage: macro_relay [--port 47800] [--key FILE] [--stats SECONDS] [--ws-port PORT] [--max-per-room N] [--max-rooms N]\n"
                        "                   [--token-file FILE] [--relay-kbps N] [--map]\n");
            return 2;
        }
    }
    PeerTransportOptions options;
    if (!keyFile.empty()) { // (a stable identity: clients pin it)
        std::ifstream in(keyFile, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(options.secretKey.data()), 32)) {
            std::random_device rd;
            for (auto& b : options.secretKey) { b = std::uint8_t(rd()); }
            std::ofstream(keyFile, std::ios::binary).write(reinterpret_cast<const char*>(options.secretKey.data()), 32);
        }
    }
    PeerTransport transport(nullptr, options);
    if (!transport.Listen(std::uint16_t(port), RendezvousDesc())) { std::fprintf(stderr, "macro_relay: cannot listen on UDP %d\n", port); return 1; }
    WebSocketTransport web;
    std::vector<INetTransport*> parts{&transport};
    if (wsPort >= 0) {
        if (!web.Listen(std::uint16_t(wsPort), RendezvousDesc())) { std::fprintf(stderr, "macro_relay: cannot listen on TCP %d (ws)\n", wsPort); return 1; }
        parts.push_back(&web);
        std::printf("macro_relay: browsers on ws://<this machine>:%u/ (behind tools/web/serve_https.py for wss)\n", web.LocalPort());
    }
    MultiTransport all(parts);
    MeshNode mesh(all, 0);
    RendezvousServer server(all, mesh);
    server.limits.maxPerRoom = std::size_t(maxPerRoom), server.limits.maxRooms = std::size_t(maxRooms);
    if (!tokenFile.empty()) { // (a file, not an argument: process lists show arguments to every user)
        std::ifstream in(tokenFile);
        std::getline(in, server.limits.accessToken);
        while (!server.limits.accessToken.empty() && (server.limits.accessToken.back() == '\r' || server.limits.accessToken.back() == ' ')) { server.limits.accessToken.pop_back(); }
        if (server.limits.accessToken.empty()) { std::fprintf(stderr, "macro_relay: no token in %s\n", tokenFile.c_str()); return 1; }
        std::printf("macro_relay: private (clients need the access token)\n");
    }
    if (relayKbps > 0) { mesh.Options().relayBudgetKbps = float(relayKbps); }
    std::printf("macro_relay: listening on UDP %u as %s\n", transport.LocalPort(), transport.LocalIdentity().c_str());
    for (NetAddress a : NetAddress::Local()) { a.port = transport.LocalPort(); std::printf("  clients join with %s#%s\n", a.ToString().c_str(), transport.LocalIdentity().c_str()); }
    PortMapper portMap; // --map: ask the router (PCP / NAT-PMP / UPnP) to forward the UDP port; removed on exit
    bool portMapReported = !mapPort;
    if (mapPort) { portMap.Start(transport.LocalPort()); }
    std::fflush(stdout);
    const auto start = std::chrono::steady_clock::now();
    auto lastStats = start;
    std::vector<std::intptr_t> waitHandles;
    for (;;) {
        const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        mesh.Update(now);
        server.Update();
        transport.Flush();
        if (!portMapReported && portMap.State() != PortMapper::Status::Trying) {
            portMapReported = true;
            if (portMap.State() == PortMapper::Status::Mapped) { std::printf("macro_relay: the router forwards %s (%s): clients outside join with %s#%s\n", portMap.External().ToString().c_str(), portMap.Protocol().c_str(), portMap.External().ToString().c_str(), transport.LocalIdentity().c_str()); }
            else { std::printf("macro_relay: no port mapping: %s\n", portMap.Error().c_str()); }
            std::fflush(stdout);
        }
        if (statsSeconds > 0 && std::chrono::steady_clock::now() - lastStats > std::chrono::seconds(statsSeconds)) {
            lastStats = std::chrono::steady_clock::now();
            const MeshStats& st = mesh.Stats();
            std::printf("macro_relay: %zu rooms, %zu members, relayed %llu messages (%.1f MB)\n", server.Rooms(), server.Members(),
                        (unsigned long long)st.forwarded, double(st.forwardedBytes) / 1e6);
            std::fflush(stdout);
        }
        // Sleep until a packet arrives (at most 5 ms: retransmission and keepalive timers run in Poll): an idle relay
        // uses no CPU instead of waking 1000 times a second.
        waitHandles.clear();
        all.WaitHandles(waitHandles);
        WaitReadable(waitHandles, 5);
    }
}
