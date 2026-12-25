// net_probe: tests our UDP transport between real machines (the CI's machine-to-machine P2P job, or by hand).
//
//   net_probe --addresses                                   this machine's reachable addresses (JSON)
//   net_probe --listen 0 --seconds 600 --info info.json      serve: answer pings, check bulk transfers (prints an invite code)
//   net_probe --connect MCR1-...                             dial every address in an invite code (pinned to its key)
//   net_probe --connect "[2001:db8::5]:40123#mcr:..." --bulk 8 --json out.json
//                                                           connect (pinned to the host's identity), measure the
//                                                           handshake, round trips (unreliable pings), loss and an
//                                                           N MB reliable transfer on a low-priority lane
// Both --listen and --connect in one process is a P2P peer (every machine listens and dials the others).
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "macro/net/PortMapping.hpp"
#include "macro/net/PeerTransport.hpp"
#include "macro/net/Invite.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/Rendezvous.hpp"
#include <map>
#include "monocypher.h"

using namespace macro::net;

namespace {

double Now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::uint64_t Fnv(std::span<const std::byte> b) {
    std::uint64_t h = 1469598103934665603ull;
    for (std::byte x : b) { h = (h ^ std::uint64_t(x)) * 1099511628211ull; }
    return h;
}

std::string Json(const std::string& s) {
    std::string o = "\"";
    for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; } o += c; }
    return o + "\"";
}

TransportDesc Desc() {
    TransportDesc d;
    d.channels = {{Delivery::Reliable, 0, 1}, {Delivery::Unreliable, 0, 1}, {Delivery::Reliable, 3, 1}}; // control, pings, bulk
    d.maxPeers = 64, d.maxMessageBytes = 16u << 20;
    return d;
}

PeerTransportOptions Options(const std::string& keyFile) {
    PeerTransportOptions o;
    if (keyFile.empty()) { return o; }
    std::ifstream in(keyFile, std::ios::binary);
    if (in.read(reinterpret_cast<char*>(o.secretKey.data()), 32)) { return o; }
    std::random_device rd; // (a new identity, kept for next time)
    for (auto& b : o.secretKey) { b = std::uint8_t(rd()); }
    std::ofstream(keyFile, std::ios::binary).write(reinterpret_cast<const char*>(o.secretKey.data()), 32);
    return o;
}

struct Probe {
    std::string address;
    PeerId peer{};
    double started = 0, connectedAt = -1, bulkSentAt = -1, bulkDoneAt = -1;
    int pingsSent = 0, pongs = 0;
    std::vector<double> rtts;
    bool bulkOk = false, closed = false;
    std::size_t mtu = 0; ///< the probed datagram size at the end
    std::string error;
};

} // namespace

// --seal / --open: the CI rendezvous goes through a PUBLIC branch, so machine addresses are sealed there
// (XChaCha20-Poly1305) with a 32-byte key that only the CI machines hold (64 hex characters in a file, never in git).
// File layout, as hex: nonce (24) | tag (16) | ciphertext.
static bool ReadHexKey(const std::string& file, std::uint8_t key[32]) {
    std::ifstream in(file);
    std::string hex;
    in >> hex;
    if (hex.size() != 64) { return false; }
    for (int i = 0; i < 32; ++i) { key[i] = std::uint8_t(std::strtoul(hex.substr(i * 2, 2).c_str(), nullptr, 16)); }
    return true;
}

static std::string ToHex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) { s += d[p[i] >> 4], s += d[p[i] & 15]; }
    return s;
}

static int SealOrOpen(bool seal, const std::string& keyFile, const std::string& inFile, const std::string& outFile) {
    std::uint8_t key[32];
    if (!ReadHexKey(keyFile, key)) { std::fprintf(stderr, "net_probe: %s: expected 64 hex characters\n", keyFile.c_str()); return 2; }
    std::ifstream in(inFile, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string out;
    if (seal) {
        std::uint8_t nonce[24], tag[16];
        std::random_device rd;
        for (std::uint8_t& b : nonce) { b = std::uint8_t(rd()); }
        std::vector<std::uint8_t> cipher(data.size());
        crypto_aead_lock(cipher.data(), tag, key, nonce, nullptr, 0, reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        out = ToHex(nonce, 24) + ToHex(tag, 16) + ToHex(cipher.data(), cipher.size()) + "\n";
    } else {
        while (!data.empty() && (data.back() == '\n' || data.back() == '\r')) { data.pop_back(); }
        if (data.size() < 80 || data.size() % 2) { std::fprintf(stderr, "net_probe: %s: not sealed\n", inFile.c_str()); return 1; }
        std::vector<std::uint8_t> raw(data.size() / 2);
        for (std::size_t i = 0; i < raw.size(); ++i) { raw[i] = std::uint8_t(std::strtoul(data.substr(i * 2, 2).c_str(), nullptr, 16)); }
        std::vector<std::uint8_t> plain(raw.size() - 40);
        if (crypto_aead_unlock(plain.data(), raw.data() + 24, key, raw.data(), nullptr, 0, raw.data() + 40, plain.size()) != 0) {
            std::fprintf(stderr, "net_probe: %s: wrong key or tampered\n", inFile.c_str());
            return 1;
        }
        out.assign(plain.begin(), plain.end());
    }
    crypto_wipe(key, 32);
    std::ofstream(outFile, std::ios::binary) << out;
    return 0;
}


// --join SERVER --room NAME: join a room on a macro_relay server, ping every member through the mesh (direct, through
// a player, or through the server) and report each route's kind, round trip and loss.
static volatile std::sig_atomic_t g_stop = 0;

static int RunJoin(const std::string& server, const std::string& room, const std::string& name, double seconds, const std::string& keyFile, const std::string& json, bool relayOnly) {
    std::signal(SIGTERM, [](int) { g_stop = 1; }); // (stopped: leave the room cleanly, so the others hear at once)
    std::signal(SIGINT, [](int) { g_stop = 1; });
    PeerTransport t(nullptr, Options(keyFile));
    if (!t.Listen(0, RendezvousDesc())) { std::fprintf(stderr, "net_probe: cannot open a socket\n"); return 1; }
    MeshOptions o;
    o.punch = [&t](const std::string& a) { t.Punch(a); };
    o.direct = !relayOnly;
    MeshNode mesh(t, 0xffff, o);
    RendezvousClient rv(t, mesh);
    std::vector<std::string> candidates;
    for (NetAddress a : NetAddress::Local()) { a.port = t.LocalPort(); candidates.push_back(a.ToString()); }
    std::string target = server;
    if (Invite invite; DecodeInvite(server, invite) && !invite.Targets().empty()) { target = invite.Targets()[0]; }
    rv.Join(target, room, name.empty() ? t.LocalIdentity().substr(0, 12) : name, candidates);
    struct Stat { std::uint32_t sent = 0, got = 0; std::vector<double> rtts; };
    std::map<MeshNodeId, Stat> stats;
    const double start = Now(), end = start + seconds * 1000;
    double lastPing = 0, lastJoin = 0;
    std::uint32_t seq = 0;
    while (Now() < end && !g_stop) {
        const double now = Now() - start;
        mesh.Update(now);
        rv.Update();
        if (!rv.Joined() && !rv.Connecting() && now - lastJoin > 3000) { // (the server restarted or the network dropped: rejoin)
            lastJoin = now;
            rv.Join(target, room, name.empty() ? t.LocalIdentity().substr(0, 12) : name, candidates);
        }
        for (MeshMessage& m : mesh.Received()) {
            if (m.bytes.size() < 13) { continue; }
            if (char(m.bytes[0]) == 'P') { std::vector<std::byte> pong = m.bytes.ToVector(); pong[0] = std::byte{'Q'}; mesh.Send(m.from, pong, false); }
            else if (char(m.bytes[0]) == 'Q') {
                double at = 0;
                std::memcpy(&at, m.bytes.data() + 5, 8);
                Stat& st = stats[m.from];
                ++st.got, st.rtts.push_back(now - at);
            }
        }
        mesh.Received().clear();
        if (rv.Joined() && now - lastPing >= 100 && Now() < end - 1000) {
            lastPing = now;
            for (const auto& [id, member] : rv.Members()) {
                std::vector<std::byte> ping(13);
                ping[0] = std::byte{'P'};
                std::memcpy(ping.data() + 1, &seq, 4), std::memcpy(ping.data() + 5, &now, 8);
                if (mesh.Send(id, ping, false)) { ++stats[id].sent; }
            }
            ++seq;
        }
        t.Flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (g_stop) { rv.Leave(); t.Flush(); std::this_thread::sleep_for(std::chrono::milliseconds(50)); t.Flush(); }
    std::printf("net_probe: joined %s as node %u (the server sees us at %s), %zu other members\n", rv.Joined() ? room.c_str() : "nothing", rv.Self(), rv.PublicAddress().c_str(), rv.Members().size());
    std::string out = "{\"joined\":" + std::string(rv.Joined() ? "true" : "false") + ",\"members\":[";
    bool allOk = rv.Joined(), first = true;
    for (const auto& [id, member] : rv.Members()) {
        Stat& st = stats[id];
        std::sort(st.rtts.begin(), st.rtts.end());
        const double p50 = st.rtts.empty() ? -1 : st.rtts[st.rtts.size() / 2], p95 = st.rtts.empty() ? -1 : st.rtts[std::min(st.rtts.size() - 1, st.rtts.size() * 95 / 100)];
        const MeshRoute r = mesh.Route(id);
        const char* kind = r.kind == MeshRoute::Kind::Direct ? "direct" : r.kind == MeshRoute::Kind::Relay ? (r.via == 0 ? "through the server" : "through a player") : "no route";
        const double loss = st.sent ? 1.0 - double(st.got) / st.sent : 1.0;
        std::printf("net_probe: member %u (%s): %s, rtt p50 %.1f / p95 %.1f ms, loss %.1f%% (%u pings)\n", id, member.name.c_str(), kind, p50, p95, loss * 100, st.sent);
        out += std::string(first ? "" : ",") + "{\"id\":" + std::to_string(id) + ",\"name\":" + Json(member.name) + ",\"route\":" + Json(kind) + ",\"rtt_p50_ms\":" + std::to_string(p50) + ",\"rtt_p95_ms\":" + std::to_string(p95) + ",\"loss\":" + std::to_string(loss) + "}";
        first = false;
        allOk = allOk && st.sent > 0 && loss < 0.5;
    }
    out += "]}\n";
    if (!json.empty()) { std::ofstream(json) << out; }
    return allOk ? 0 : 1;
}

int main(int argc, char** argv) {
    int listenPort = -1;
    double seconds = 20, bulkMb = 8;
    std::vector<std::string> targets;
    std::string info, json, keyFile, joinServer, room = "probe", name;
    bool relayOnly = false;
    bool addresses = false, mapPort = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--addresses") { addresses = true; }
        else if (a == "--listen") { listenPort = std::atoi(next().c_str()); }
        else if (a == "--map") { mapPort = true; }
        else if (a == "--seconds") { seconds = std::atof(next().c_str()); }
        else if (a == "--bulk") { bulkMb = std::atof(next().c_str()); }
        else if (a == "--connect") { const std::string list = next(); std::size_t at = 0; while (at <= list.size()) { const std::size_t c = list.find(',', at); const std::string one = list.substr(at, c == std::string::npos ? std::string::npos : c - at); if (!one.empty()) { // (an invite code expands to its pinned addresses)
                Invite invite;
                if (DecodeInvite(one, invite)) { for (const std::string& t : invite.Targets()) { targets.push_back(t); } } else { targets.push_back(one); }
            } if (c == std::string::npos) { break; } at = c + 1; } }
        else if (a == "--info") { info = next(); }
        else if ((a == "--seal" || a == "--open") && i + 3 < argc) { return SealOrOpen(a == "--seal", argv[i + 1], argv[i + 2], argv[i + 3]); }
        else if (a == "--json") { json = next(); }
        else if (a == "--key") { keyFile = next(); }
        else if (a == "--join") { joinServer = next(); }
        else if (a == "--room") { room = next(); }
        else if (a == "--name") { name = next(); }
        else if (a == "--relay-only") { relayOnly = true; }
        else if (a == "-h" || a == "--help") {
            std::printf("usage: net_probe [--addresses] [--listen PORT [--map]] [--connect ADDR[#mcr:ID],...] [--seconds S] [--bulk MB] [--info FILE] [--json FILE] [--key FILE] | --join SERVER [--room NAME] [--name ME] [--relay-only] | --seal|--open KEYFILE IN OUT\n");
            return 0;
        }
    }
    if (!joinServer.empty()) { return RunJoin(joinServer, room, name, seconds, keyFile, json, relayOnly); }
    if (addresses) {
        std::string out = "{\"addresses\":[";
        bool first = true;
        for (const NetAddress& n : NetAddress::Local()) { std::string s = n.ToString(); s = s.substr(0, s.rfind(':')); if (s.size() > 2 && s.front() == '[') { s = s.substr(1, s.size() - 2); } out += (first ? "" : ",") + Json(s), first = false; }
        std::printf("%s]}\n", out.c_str());
        return 0;
    }
    PeerTransport t(nullptr, Options(keyFile));
    const TransportDesc desc = Desc();
    if (listenPort >= 0 && !t.Listen(std::uint16_t(listenPort), desc)) { std::fprintf(stderr, "net_probe: cannot listen on %d\n", listenPort); return 1; }
    PortMapper portMap; // --map: the router forwards the listen port (PCP / NAT-PMP / UPnP); its public address goes first
    NetAddress mapped{};
    if (mapPort && listenPort >= 0) {
        portMap.Start(t.LocalPort());
        while (portMap.State() == PortMapper::Status::Trying) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        if (portMap.State() == PortMapper::Status::Mapped) { mapped = portMap.External(), std::printf("net_probe: mapped %s via %s\n", mapped.ToString().c_str(), portMap.Protocol().c_str()); }
        else { std::printf("net_probe: no port mapping: %s\n", portMap.Error().c_str()); }
    }
    if (!info.empty()) {
        std::string out = "{\"identity\":" + Json(t.LocalIdentity()) + ",\"port\":" + std::to_string(t.LocalPort()) + (mapped.port ? ",\"mapped\":" + Json(mapped.ToString()) + ",\"mapProtocol\":" + Json(portMap.Protocol()) : std::string()) + ",\"addresses\":[";
        bool first = true;
        std::vector<NetAddress> local = NetAddress::Local();
        if (mapped.port == t.LocalPort()) { local.insert(local.begin(), mapped); } // (same port: dialers just try it first)
        for (const NetAddress& n : local) { std::string s = n.ToString(); s = s.substr(0, s.rfind(':')); if (s.size() > 2 && s.front() == '[') { s = s.substr(1, s.size() - 2); } out += (first ? "" : ",") + Json(s), first = false; }
        std::ofstream(info) << out << "]}\n";
    }
    std::printf("net_probe: identity %s, port %u\n", t.LocalIdentity().c_str(), t.LocalPort());
    if (listenPort >= 0) { // the invite: paste it into `net_probe --connect <code>` on another machine (WAN tests)
        Invite invite;
        ParseIdentity(t.LocalIdentity(), invite.fingerprint);
        invite.port = t.LocalPort(), invite.addresses = NetAddress::Local();
        std::printf("net_probe: invite %s\n", EncodeInvite(invite).c_str());
    }
    std::fflush(stdout);
    std::fflush(stdout);
    bulkMb = std::clamp(bulkMb, 0.0, 16.0); // (one message: the transport's limit)
    std::vector<std::byte> bulk(std::size_t(bulkMb * 1024 * 1024));
    for (std::size_t i = 0; i < bulk.size(); ++i) { bulk[i] = std::byte((i * 2654435761u) >> 11); }
    const std::uint64_t bulkHash = Fnv(bulk);
    std::vector<Probe> probes;
    for (const std::string& target : targets) {
        Probe p;
        p.address = target, p.started = Now(), p.peer = t.Connect(target, desc);
        if (!p.peer.IsValid()) { p.error = "bad address"; }
        probes.push_back(p);
    }
    std::vector<NetEvent> events;
    const double end = Now() + seconds * 1000;
    double lastPing = 0;
    auto probeOf = [&](PeerId id) -> Probe* { for (Probe& p : probes) { if (p.peer == id) { return &p; } } return nullptr; };
    while (Now() < end) {
        events.clear();
        t.Poll(events);
        for (const NetEvent& e : events) {
            Probe* p = probeOf(e.peer);
            if (e.type == NetEvent::Type::Connected && p) {
                p->connectedAt = Now();
                if (!bulk.empty()) { t.Send(p->peer, 2, bulk), p->bulkSentAt = Now(); }
            } else if (e.type == NetEvent::Type::Disconnected) {
                if (p) { p->closed = true; if (p->connectedAt < 0) { p->error = e.reason; } }
                else { std::printf("net_probe: %s left: %s\n", t.PeerIdentity(e.peer).c_str(), e.reason.c_str()); }
            } else if (e.type == NetEvent::Type::Message) {
                if (e.channel == 1 && !e.payload.empty() && e.payload[0] == std::byte{'P'}) { // a ping: back as a pong
                    std::vector<std::byte> pong = e.payload.ToVector();
                    pong[0] = std::byte{'Q'};
                    t.Send(e.peer, 1, pong);
                } else if (e.channel == 1 && p && e.payload.size() == 9 && e.payload[0] == std::byte{'Q'}) {
                    double sent;
                    std::memcpy(&sent, e.payload.data() + 1, 8);
                    p->rtts.push_back(Now() - sent), ++p->pongs;
                } else if (e.channel == 2) { // a bulk transfer: its size and hash back on the control channel
                    std::vector<std::byte> r(17);
                    r[0] = std::byte{'R'};
                    const std::uint64_t n = e.payload.size(), h = Fnv(e.payload);
                    std::memcpy(r.data() + 1, &n, 8), std::memcpy(r.data() + 9, &h, 8);
                    t.Send(e.peer, 0, r);
                } else if (e.channel == 0 && p && e.payload.size() == 17 && e.payload[0] == std::byte{'R'}) {
                    std::uint64_t n, h;
                    std::memcpy(&n, e.payload.data() + 1, 8), std::memcpy(&h, e.payload.data() + 9, 8);
                    p->bulkOk = n == bulk.size() && h == bulkHash, p->bulkDoneAt = Now();
                }
            }
        }
        t.Flush(); // (answers go out now, not with the next poll: round trips measure the network, not this loop)
        if (Now() - lastPing >= 50 && Now() < end - 1000) { // 20 pings a second to every probed peer (none in the last second: each gets its answer)
            lastPing = Now();
            for (Probe& p : probes) {
                if (p.connectedAt < 0 || p.closed || p.pingsSent >= 200) { continue; }
                std::vector<std::byte> ping(9);
                ping[0] = std::byte{'P'};
                const double now = Now();
                std::memcpy(ping.data() + 1, &now, 8);
                t.Send(p.peer, 1, ping), ++p.pingsSent;
            }
            t.Flush();
        }
        bool done = !probes.empty() && listenPort < 0;
        for (const Probe& p : probes) { done = done && (p.closed || p.connectedAt < 0 ? !p.error.empty() : (p.pingsSent >= 200 && p.bulkDoneAt >= 0 && (p.pongs >= p.pingsSent || Now() - lastPing > 1000))); } // (waits for the last answers)
        if (done) { break; }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    std::string out = "{\"identity\":" + Json(t.LocalIdentity()) + ",\"probes\":[";
    for (std::size_t i = 0; i < probes.size(); ++i) {
        Probe& p = probes[i];
        std::sort(p.rtts.begin(), p.rtts.end());
        p.mtu = p.closed ? p.mtu : t.PathMtu(p.peer);
        auto pct = [&](double q) { return p.rtts.empty() ? -1.0 : p.rtts[std::min(p.rtts.size() - 1, std::size_t(q * double(p.rtts.size())))]; };
        const double mbps = p.bulkDoneAt > 0 ? double(bulk.size()) * 8 / ((p.bulkDoneAt - p.bulkSentAt) * 1000) : -1;
        const double loss = p.pingsSent ? 1.0 - double(p.pongs) / p.pingsSent : -1;
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      "{\"address\":%s,\"connected\":%s,\"handshake_ms\":%.1f,\"rtt_p50_ms\":%.2f,\"rtt_p95_ms\":%.2f,\"ping_loss\":%.3f,"
                      "\"bulk_mb\":%.1f,\"bulk_ok\":%s,\"bulk_mbps\":%.1f,\"mtu\":%zu,\"error\":%s}",
                      Json(p.address).c_str(), p.connectedAt >= 0 ? "true" : "false", p.connectedAt >= 0 ? p.connectedAt - p.started : -1.0, pct(0.5), pct(0.95),
                      loss, bulkMb, p.bulkOk ? "true" : "false", mbps, p.mtu, Json(p.error).c_str());
        out += (i ? "," : "") + std::string(buf);
        std::printf("net_probe: %s: %s, handshake %.1f ms, rtt p50 %.2f / p95 %.2f ms, ping loss %.1f%%, %.0f MB %s at %.1f Mbit/s, mtu %zu%s%s\n", p.address.c_str(),
                    p.connectedAt >= 0 ? "connected" : "NOT connected", p.connectedAt >= 0 ? p.connectedAt - p.started : -1.0, pct(0.5), pct(0.95), loss * 100, bulkMb,
                    p.bulkOk ? "ok" : "NOT confirmed", mbps, p.mtu, p.error.empty() ? "" : ": ", p.error.c_str());
    }
    out += "]}\n";
    if (!json.empty()) { std::ofstream(json) << out; }
    bool ok = true;
    for (const Probe& p : probes) { ok = ok && p.connectedAt >= 0 && p.bulkOk; }
    return ok ? 0 : 2;
}
