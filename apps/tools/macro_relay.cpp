// macro_relay: the self-hostable rendezvous + relay server (modules/net Rendezvous.hpp). Players join rooms by name;
// the server introduces them to each other (with the public addresses it sees, for hole punching) and relays for the
// pairs that cannot link directly. Any machine with a public address (or a forwarded UDP port) can run it.
//
//   macro_relay [--port 47800] [--key relay.key] [--stats 60]
//
// Prints its address for clients: "<ip>:<port>#mcr:<fingerprint>" per local address (the fingerprint pins the
// server: a client that dials it cannot be answered by anyone else). Keep the key file to keep the identity.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include "macro/net/Datagram.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/Rendezvous.hpp"

using namespace macro::net;

int main(int argc, char** argv) {
    int port = 47800, statsSeconds = 60;
    std::string keyFile;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") { port = std::atoi(next().c_str()); }
        else if (a == "--key") { keyFile = next(); }
        else if (a == "--stats") { statsSeconds = std::atoi(next().c_str()); }
        else { std::printf("usage: macro_relay [--port 47800] [--key FILE] [--stats SECONDS]\n"); return 2; }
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
    MeshNode mesh(transport, 0);
    RendezvousServer server(transport, mesh);
    std::printf("macro_relay: listening on UDP %u as %s\n", transport.LocalPort(), transport.LocalIdentity().c_str());
    for (NetAddress a : NetAddress::Local()) { a.port = transport.LocalPort(); std::printf("  clients join with %s#%s\n", a.ToString().c_str(), transport.LocalIdentity().c_str()); }
    std::fflush(stdout);
    const auto start = std::chrono::steady_clock::now();
    auto lastStats = start;
    for (;;) {
        const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        mesh.Update(now);
        server.Update();
        transport.Flush();
        if (statsSeconds > 0 && std::chrono::steady_clock::now() - lastStats > std::chrono::seconds(statsSeconds)) {
            lastStats = std::chrono::steady_clock::now();
            const MeshStats& st = mesh.Stats();
            std::printf("macro_relay: %zu rooms, %zu members, relayed %llu messages (%.1f MB)\n", server.Rooms(), server.Members(),
                        (unsigned long long)st.forwarded, double(st.forwardedBytes) / 1e6);
            std::fflush(stdout);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (TODO: wait on the socket instead - idle servers should sleep)
    }
}
