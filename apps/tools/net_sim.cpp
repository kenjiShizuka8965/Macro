// net_sim: many peers in one process, over the simulated network (modules/net SimulatedNetwork), to judge how the
// peer-to-peer stack behaves at scale. Every node runs the real PeerTransport (handshakes, encryption, congestion
// control) and a MeshNode (links, relays); only the wire is simulated: per-node last mile, bandwidth with queues,
// loss, jitter, NAT type, and great-circle distance between where the nodes are.
//
//   net_sim --list                                       the scenarios (profile x size x mode) and their shards
//   net_sim --profile global --sizes 64 --modes p2p --trace out/      one scenario, with a trace for tools/net/net_viz.html
//   net_sim --shard 0/3 --json results.json             this machine's third of all scenarios (CI)
//
// Profiles (where the nodes are and how they connect): lan, broadband (Europe), global (five continents; fibre,
// cable, DSL, 4G, satellite), hostile (lossy, jittery, thin uplinks, many strict NATs). Modes:
//   p2p         direct links + one-hop relays through neighbours (MeshNode)
//   p2p-direct  direct links only (what relays add)
//   server      everyone talks to a dedicated server in a datacentre, which forwards by interest
//   p2p-relayserver  p2p + relays, plus a relay server in a datacentre that every player stays linked to: the
//               route of last resort when no direct link or player relay works (the self-hostable relay)
// Player relays offer at most 30% of their uplink (MeshOptions::relayBudgetKbps).
// Workload (--workload): who a player sends to is everyone it is interested in (everyone up to 45 players; in bigger
// games groups of ~15 on a map, each seeing the ~45 nearest).
//   avatar (default)  social VR avatar snapshots (IK targets + parameters, ~124 bytes) at distance tiers: 10 Hz to
//                     the 5 nearest, 5 Hz to the next 15, 1 Hz to the rest (docs/research/reports/...-D-networking-characters.md)
//   state             a fast game: 64 bytes, 20 Hz, to everyone in view
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>
#include "macro/net/Datagram.hpp"
#include "macro/net/Mesh.hpp"
#include "macro/net/PeerTransport.hpp"

using namespace macro::net;
using Nat = SimulatedNetwork::NodeLink::Nat;

namespace {

// ------------------------------------------------------------------------------------------------- profiles
struct Access {
    const char* name;
    float accessMs[2], jitterMs, loss, upKbps[2], downKbps[2];
    float weight, open, cone; // NAT: P(open), P(cone); the rest symmetric
};
struct Region { const char* name; float lat, lon, spreadKm, weight; };
struct Profile { const char* name; std::vector<Region> regions; std::vector<Access> access; double detour; };

const std::vector<Profile>& Profiles() {
    static const std::vector<Profile> p = {
        {"lan", {{"LAN", 51.5f, -0.1f, 0.05f, 1}},
         {{"ethernet", {0.1f, 0.2f}, 0.05f, 0, {1e6f, 1e6f}, {1e6f, 1e6f}, 1, 1, 0}}, 0},
        {"broadband",
         {{"London", 51.5f, -0.1f, 120, 3}, {"Paris", 48.9f, 2.35f, 120, 2}, {"Berlin", 52.5f, 13.4f, 150, 2},
          {"Madrid", 40.4f, -3.7f, 150, 1}, {"Stockholm", 59.3f, 18.1f, 150, 1}, {"Rome", 41.9f, 12.5f, 150, 1}},
         {{"fibre", {2, 5}, 1, 0.0005f, {50e3f, 500e3f}, {100e3f, 1e6f}, 3, 0.30f, 0.65f},
          {"cable", {8, 15}, 3, 0.001f, {10e3f, 20e3f}, {100e3f, 300e3f}, 4, 0.15f, 0.80f},
          {"dsl", {12, 25}, 3, 0.002f, {1e3f, 5e3f}, {20e3f, 80e3f}, 3, 0.10f, 0.85f}}, 0.6},
        {"global",
         {{"London", 51.5f, -0.1f, 400, 3}, {"Berlin", 52.5f, 13.4f, 400, 2}, {"New York", 40.7f, -74, 500, 3},
          {"Chicago", 41.9f, -87.6f, 500, 1}, {"Los Angeles", 34, -118, 500, 2}, {"Sao Paulo", -23.5f, -46.6f, 500, 1},
          {"Tokyo", 35.7f, 139.7f, 300, 2}, {"Singapore", 1.35f, 103.8f, 300, 1}, {"Sydney", -33.9f, 151.2f, 400, 1},
          {"Mumbai", 19.1f, 72.9f, 400, 1}},
         {{"fibre", {2, 5}, 1, 0.0005f, {50e3f, 500e3f}, {100e3f, 1e6f}, 3, 0.30f, 0.65f},
          {"cable", {8, 15}, 3, 0.001f, {10e3f, 20e3f}, {100e3f, 300e3f}, 3, 0.15f, 0.80f},
          {"dsl", {12, 25}, 3, 0.002f, {1e3f, 5e3f}, {20e3f, 80e3f}, 2, 0.10f, 0.85f},
          {"4g", {25, 45}, 10, 0.005f, {2e3f, 10e3f}, {10e3f, 50e3f}, 2, 0.0f, 0.30f},
          {"satellite", {25, 40}, 15, 0.01f, {5e3f, 20e3f}, {50e3f, 200e3f}, 1, 0.20f, 0.0f}}, 0.6},
        {"hostile",
         {{"London", 51.5f, -0.1f, 400, 2}, {"New York", 40.7f, -74, 500, 2}, {"Sao Paulo", -23.5f, -46.6f, 500, 1},
          {"Mumbai", 19.1f, 72.9f, 400, 1}, {"Sydney", -33.9f, 151.2f, 400, 1}},
         {{"thin dsl", {20, 40}, 8, 0.01f, {512, 1000}, {4e3f, 10e3f}, 3, 0.05f, 0.75f},
          {"busy 4g", {35, 70}, 30, 0.03f, {1e3f, 3e3f}, {5e3f, 20e3f}, 3, 0.0f, 0.30f},
          {"bad wifi", {10, 25}, 20, 0.05f, {2e3f, 8e3f}, {10e3f, 40e3f}, 2, 0.10f, 0.70f},
          {"geo satellite", {280, 320}, 20, 0.01f, {1e3f, 2e3f}, {10e3f, 25e3f}, 1, 0.0f, 0.0f}}, 0.8},
    };
    return p;
}
const std::vector<int> kSizes = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512};
const std::vector<std::string> kModes = {"p2p", "p2p-direct", "server", "p2p-relayserver"};

struct Scenario { std::string profile, mode; int size = 0; double cost = 0; int shard = 0; std::string Name() const; };
std::string Scenario::Name() const { char b[96]; std::snprintf(b, sizeof b, "%s-%03d-%s", profile.c_str(), size, mode.c_str()); return b; }

std::vector<Scenario> AllScenarios(int shards) {
    std::vector<Scenario> all;
    for (const Profile& p : Profiles()) {
        for (int n : kSizes) {
            for (const std::string& m : kModes) {
                Scenario s{p.name, m, n};
                s.cost = double(n) * std::min(n, 45) * (m == "server" ? 1.3 : m == "p2p-relayserver" ? 1.1 : 1.0) + n * 4.0; // (messages ~ n x interest)
                all.push_back(s);
            }
        }
    }
    // shards: longest first, each to the least loaded (so every machine gets about the same work)
    std::vector<std::size_t> order(all.size());
    for (std::size_t i = 0; i < order.size(); ++i) { order[i] = i; }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return all[a].cost > all[b].cost; });
    std::vector<double> load(std::size_t(std::max(1, shards)), 0);
    for (std::size_t i : order) {
        const std::size_t k = std::size_t(std::min_element(load.begin(), load.end()) - load.begin());
        all[i].shard = int(k), load[k] += all[i].cost;
    }
    return all;
}

// ------------------------------------------------------------------------------------------------- one run
struct Node {
    int id = 0;
    bool server = false;
    std::string region, access;
    SimulatedNetwork::NodeLink link;
    float gx = 0, gy = 0; // where the player is in the game world
    std::unique_ptr<PeerTransport> transport;
    std::unique_ptr<MeshNode> mesh;
    std::uint16_t port = 0;
    std::uint64_t sentAtWarm = 0;
};

double Percentile(std::vector<double>& v, double p) {
    if (v.empty()) { return -1; }
    const std::size_t k = std::min(v.size() - 1, std::size_t(p * double(v.size() - 1) + 0.5));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(k), v.end());
    return v[k];
}

const char* NatName(Nat n) { return n == Nat::Open ? "open" : n == Nat::Cone ? "cone" : "symmetric"; }

std::string Num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.6g", std::isfinite(v) ? v : -1.0); return b; }

struct Options { double warmMs = 5000, measureMs = 10000, tickMs = 5; std::uint64_t seed = 1; std::string traceDir, workload = "avatar"; bool verbose = false; };

std::string Run(const Scenario& sc, const Options& opt) {
    const auto wall0 = std::chrono::steady_clock::now();
    const Profile* prof = nullptr;
    for (const Profile& p : Profiles()) { if (sc.profile == p.name) { prof = &p; } }
    const bool server = sc.mode == "server", relayServer = sc.mode == "p2p-relayserver";
    const bool relay = sc.mode == "p2p" || relayServer, extraNode = server || relayServer;
    const int n = sc.size;
    // the same placement for every mode of a profile + size (so modes compare like for like)
    std::mt19937_64 rng(std::hash<std::string>{}(sc.profile) ^ (std::uint64_t(n) * 0x9E3779B97F4A7C15ull) ^ opt.seed);
    auto uni = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    auto pick = [&](auto& items) -> const auto& {
        double total = 0;
        for (const auto& i : items) { total += i.weight; }
        double r = uni(0, total);
        for (const auto& i : items) { if ((r -= i.weight) <= 0) { return i; } }
        return items.back();
    };
    SimulatedNetwork net(opt.seed);
    net.conditions.mtu = 1500, net.conditions.detour = prof->detour;
    std::vector<Node> nodes(std::size_t(n + (extraNode ? 1 : 0)));
    std::vector<int> regionCount(prof->regions.size(), 0);
    for (int i = 0; i < n; ++i) {
        Node& d = nodes[std::size_t(i)];
        d.id = i;
        const Region& r = pick(prof->regions);
        ++regionCount[std::size_t(&r - prof->regions.data())];
        const Access& a = pick(prof->access);
        d.region = r.name, d.access = a.name;
        const double ang = uni(0, 6.283185), dist = r.spreadKm * std::sqrt(uni(0, 1));
        d.link.latDeg = float(r.lat + dist * std::sin(ang) / 111.0);
        d.link.lonDeg = float(r.lon + dist * std::cos(ang) / (111.0 * std::max(0.2, std::cos(r.lat * 3.14159 / 180))));
        d.link.accessMs = float(uni(a.accessMs[0], a.accessMs[1])), d.link.jitterMs = a.jitterMs, d.link.loss = a.loss;
        d.link.upKbps = float(uni(a.upKbps[0], a.upKbps[1])), d.link.downKbps = float(uni(a.downKbps[0], a.downKbps[1]));
        const double u = uni(0, 1);
        d.link.nat = u < a.open ? Nat::Open : u < a.open + a.cone ? Nat::Cone : Nat::Symmetric;
        // game world: groups of 15 on a grid, members close together
        const int group = i / 15, side = std::max(1, int(std::ceil(std::sqrt(double(n) / 15))));
        d.gx = float((group % side) * 100 + uni(-25, 25)), d.gy = float((group / side) * 100 + uni(-25, 25));
    }
    if (extraNode) { // a datacentre in the busiest region (the server, or the relay server)
        Node& s = nodes.back();
        const Region& r = prof->regions[std::size_t(std::max_element(regionCount.begin(), regionCount.end()) - regionCount.begin())];
        s.id = n, s.server = true, s.region = r.name, s.access = "datacentre";
        s.link.latDeg = r.lat, s.link.lonDeg = r.lon, s.link.accessMs = 0.5f, s.link.upKbps = 10e6f, s.link.downKbps = 10e6f, s.link.nat = Nat::Open;
    }
    // interest: everyone up to 45 players; beyond, a radius chosen so a player sees ~44 others on average
    std::vector<std::vector<std::uint8_t>> sees(std::size_t(n), std::vector<std::uint8_t>(std::size_t(n), 0));
    auto d2 = [&](int a, int b) { const float x = nodes[std::size_t(a)].gx - nodes[std::size_t(b)].gx, y = nodes[std::size_t(a)].gy - nodes[std::size_t(b)].gy; return x * x + y * y; };
    float radius2 = 1e30f;
    if (n > 45) {
        float lo = 1, hi = 1e6f;
        for (int it = 0; it < 30; ++it) {
            const float mid = std::sqrt(lo * hi);
            long long count = 0;
            for (int a = 0; a < n; ++a) { for (int b = 0; b < n; ++b) { count += a != b && d2(a, b) <= mid; } }
            (double(count) / n > 44 ? hi : lo) = mid;
        }
        radius2 = lo;
    }
    std::vector<std::vector<MeshNodeId>> interest{std::size_t(n)};
    double interestSum = 0;
    for (int a = 0; a < n; ++a) {
        for (int b = 0; b < n; ++b) {
            if (a != b && d2(a, b) <= radius2) { sees[std::size_t(a)][std::size_t(b)] = 1, interest[std::size_t(a)].push_back(MeshNodeId(b)); }
        }
        interestSum += double(interest[std::size_t(a)].size());
    }
    // send tiers: tier[viewer][target] (0 every send, 1 every 2nd, 2 every 10th) by how near the target is to the viewer
    const bool avatar = opt.workload == "avatar";
    std::vector<std::vector<std::uint8_t>> tier(std::size_t(n), std::vector<std::uint8_t>(std::size_t(n), 0));
    if (avatar) {
        for (int a = 0; a < n; ++a) {
            auto byDistance = interest[std::size_t(a)];
            std::sort(byDistance.begin(), byDistance.end(), [&](MeshNodeId x, MeshNodeId y) { return d2(a, x) < d2(a, y); });
            for (std::size_t r = 0; r < byDistance.size(); ++r) { tier[std::size_t(a)][byDistance[r]] = std::uint8_t(r < 5 ? 0 : r < 20 ? 1 : 2); }
        }
    }
    const std::uint32_t tierEvery[3] = {1, 2, 10};
    auto due = [&](int viewer, int target, std::uint32_t sendSeq) { return sendSeq % tierEvery[tier[std::size_t(viewer)][std::size_t(target)]] == 0; };
    const std::size_t payloadBytes = avatar ? 124 : 64;
    const double sendPeriodMs = avatar ? 100 : 50;
    // transports + mesh nodes
    TransportDesc desc;
    desc.channels = {{Delivery::Reliable}, {Delivery::Unreliable}};
    desc.maxPeers = 1024;
    std::vector<MeshEntry> directory;
    for (Node& d : nodes) {
        d.transport = std::make_unique<PeerTransport>(net.CreateSocket());
        d.transport->Listen(0, desc);
        d.port = d.transport->LocalPort();
        net.SetLink(d.port, d.link);
        directory.push_back({MeshNodeId(d.id), "127.0.0.1:" + std::to_string(d.port)});
    }
    for (Node& d : nodes) {
        MeshOptions mo;
        mo.relay = relay;
        mo.relayBudgetKbps = relay && !d.server ? d.link.upKbps * 0.3f : 0;
        if (relayServer && !d.server) { mo.alwaysLink = {MeshNodeId(n)}; }
        PeerTransport* t = d.transport.get();
        mo.punch = [t](const std::string& a) { t->Punch(a); };
        if (!server) { // (the relay server needs no offers, and is never offered: everyone links to it directly)
            mo.interested = [&sees, n](MeshNodeId viewer, MeshNodeId target) { return viewer < n && target < n && sees[viewer][target] != 0; };
        }
        d.mesh = std::make_unique<MeshNode>(*d.transport, MeshNodeId(d.id), mo);
        d.mesh->SetDirectory(directory);
        if (extraNode && d.server) { std::vector<MeshNodeId> all; for (int i = 0; i < n; ++i) { all.push_back(MeshNodeId(i)); } d.mesh->SetInterest(all); }
        else if (server) { d.mesh->SetInterest({MeshNodeId(n)}); }
        else {
            d.mesh->SetInterest(interest[std::size_t(d.id)]);
        }
    }
    // ideal one-way latency of a pair: last miles + distance, no detours, queues or jitter
    auto ideal = [&](int a, int b) {
        const auto& x = nodes[std::size_t(a)].link;
        const auto& y = nodes[std::size_t(b)].link;
        return x.accessMs + y.accessMs + SimulatedNetwork::DistanceKm(x, y) * net.msPerKm;
    };
    // run
    const double end = opt.warmMs + opt.measureMs, drain = 1000;
    std::uint64_t expected = 0, delivered = 0, late = 0, unroutable = 0;
    std::vector<double> latency, stretch;
    struct Flight { float t0, t1; int src, via, dst; };
    std::vector<Flight> flights;
    const int bins = int(opt.measureMs / 500);
    std::vector<std::uint64_t> binExpected(std::size_t(bins), 0), binDelivered(std::size_t(bins), 0);
    std::vector<std::vector<double>> binLatency{std::size_t(bins)};
    std::uint64_t flightEvery = 1;
    {
        const double perSec = double(n) * std::max(1.0, interestSum / std::max(1, n)) * 20;
        flightEvery = std::max<std::uint64_t>(1, std::uint64_t(perSec * opt.measureMs / 1000 / 4000));
    }
    std::uint64_t flightCounter = 0;
    std::vector<std::uint32_t> seq(nodes.size(), 0);
    std::vector<std::byte> payload(payloadBytes);
    const int periodTicks = int(sendPeriodMs / opt.tickMs);
    int tick = 0;
    for (double now = 0; now <= end + drain; now += opt.tickMs, ++tick) {
        net.Advance(now - net.Now());
        const bool measuring = now >= opt.warmMs && now < end;
        if (std::fabs(now - opt.warmMs) < opt.tickMs / 2) { for (Node& d : nodes) { d.sentAtWarm = net.Stats(d.port).sentBytes; } }
        for (Node& d : nodes) {
            d.mesh->Update(now);
            // state, 20 Hz, staggered across players
            if (!d.server && now < end && (tick + d.id) % periodTicks == 0) {
                const std::uint32_t s = ++seq[std::size_t(d.id)];
                const std::uint16_t origin = std::uint16_t(d.id);
                std::memcpy(payload.data(), &origin, 2), std::memcpy(payload.data() + 2, &s, 4), std::memcpy(payload.data() + 8, &now, 8);
                const auto& targets = interest[std::size_t(d.id)];
                std::size_t wanted = 0;
                for (MeshNodeId t : targets) { wanted += due(t, d.id, s); }
                if (measuring) {
                    expected += wanted;
                    if (const int b = int((now - opt.warmMs) / 500); b < bins) { binExpected[std::size_t(b)] += wanted; }
                }
                if (server) {
                    if (wanted && !d.mesh->Send(MeshNodeId(n), payload, false) && measuring) { unroutable += wanted; }
                } else {
                    for (MeshNodeId t : targets) { if (due(t, d.id, s) && !d.mesh->Send(t, payload, false) && measuring) { ++unroutable; } }
                }
            }
            for (MeshMessage& m : d.mesh->Received()) {
                if (m.bytes.size() < 16) { continue; }
                std::uint16_t origin = 0;
                double sentAt = 0;
                std::memcpy(&origin, m.bytes.data(), 2), std::memcpy(&sentAt, m.bytes.data() + 8, 8);
                if (d.server && server) { // forward by interest (and by each receiver's distance tier)
                    std::uint32_t s = 0;
                    std::memcpy(&s, m.bytes.data() + 2, 4);
                    for (MeshNodeId t : interest[origin]) { if (due(t, origin, s)) { d.mesh->Send(t, m.bytes, false); } }
                    continue;
                }
                if (sentAt < opt.warmMs || sentAt >= end) { continue; }
                const double lat = now - sentAt;
                if (lat > 1000) { ++late; continue; } // (a state update a second old is as good as lost)
                ++delivered;
                latency.push_back(lat);
                stretch.push_back(lat / std::max(0.5, ideal(origin, d.id)));
                if (const int b = int((sentAt - opt.warmMs) / 500); b >= 0 && b < bins) { ++binDelivered[std::size_t(b)], binLatency[std::size_t(b)].push_back(lat); }
                if (!opt.traceDir.empty() && ++flightCounter % flightEvery == 0 && flights.size() < 4000) {
                    flights.push_back({float(sentAt - opt.warmMs), float(now - opt.warmMs), origin, server ? n : m.via, d.id});
                }
            }
            d.mesh->Received().clear();
        }
        for (Node& d : nodes) { d.transport->Flush(); } // (end of frame: what was sent this tick goes out now)
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    // links: wanted pairs (mutual interest; server: player-server), how they ended up
    int pairs = 0, direct = 0, relayed = 0, none = 0;
    std::vector<double> linkTimes;
    for (int a = 0; a < n; ++a) {
        if (server) {
            ++pairs;
            const double t = nodes[std::size_t(a)].mesh->LinkedAt(MeshNodeId(n));
            if (t >= 0) { ++direct, linkTimes.push_back(t); } else { ++none; }
            continue;
        }
        for (MeshNodeId b : interest[std::size_t(a)]) {
            if (b <= a) { continue; }
            ++pairs;
            const MeshRoute r = nodes[std::size_t(a)].mesh->Route(b);
            if (r.kind == MeshRoute::Kind::Direct) { ++direct, linkTimes.push_back(nodes[std::size_t(a)].mesh->LinkedAt(b)); }
            else if (r.kind == MeshRoute::Kind::Relay) { ++relayed; }
            else { ++none; }
        }
    }
    std::vector<double> upKbps;
    double serverKbps = 0, maxForwardKbps = 0, controlKbps = 0;
    for (Node& d : nodes) {
        const double kbps = double(net.Stats(d.port).sentBytes - d.sentAtWarm) * 8 / (opt.measureMs + drain);
        if (d.server) { serverKbps = kbps; } else { upKbps.push_back(kbps); }
        if (!d.server) { maxForwardKbps = std::max(maxForwardKbps, double(d.mesh->Stats().forwardedBytes) * 8 / (end + drain)); } // (players only; the relay server is server_kbps)
        controlKbps += double(d.mesh->Stats().controlBytes) * 8 / (end + drain);
    }
    controlKbps /= std::max<std::size_t>(1, nodes.size());
    std::uint64_t natDrops = 0, queueDrops = 0;
    for (Node& d : nodes) { natDrops += net.Stats(d.port).natDrops, queueDrops += net.Stats(d.port).queueDrops; }
    const double deliveredRatio = expected ? double(delivered) / double(expected) : 1;
    std::vector<double> lat = latency, str = stretch, lt = linkTimes;
    std::ostringstream j;
    j << "{\"scenario\":\"" << sc.Name() << "\",\"profile\":\"" << sc.profile << "\",\"size\":" << n << ",\"mode\":\"" << sc.mode << "\""
      << ",\"workload\":\"" << opt.workload << "\"";
    j << ""
      << ",\"interest\":" << Num(interestSum / std::max(1, n)) << ",\"pairs\":" << pairs << ",\"direct\":" << direct << ",\"relayed\":" << relayed
      << ",\"unreachable\":" << none << ",\"link_p50_ms\":" << Num(Percentile(lt, 0.5)) << ",\"link_p95_ms\":" << Num(Percentile(lt, 0.95))
      << ",\"expected\":" << expected << ",\"delivered\":" << Num(deliveredRatio) << ",\"late\":" << late << ",\"unroutable\":" << unroutable
      << ",\"latency_p50_ms\":" << Num(Percentile(lat, 0.5)) << ",\"latency_p95_ms\":" << Num(Percentile(lat, 0.95)) << ",\"latency_p99_ms\":" << Num(Percentile(lat, 0.99))
      << ",\"stretch_p50\":" << Num(Percentile(str, 0.5)) << ",\"stretch_p95\":" << Num(Percentile(str, 0.95))
      << ",\"up_kbps_p50\":" << Num(Percentile(upKbps, 0.5)) << ",\"up_kbps_max\":" << Num(upKbps.empty() ? 0 : *std::max_element(upKbps.begin(), upKbps.end()))
      << ",\"server_kbps\":" << Num(serverKbps) << ",\"relay_kbps_max\":" << Num(maxForwardKbps) << ",\"control_kbps\":" << Num(controlKbps)
      << ",\"nat_drops\":" << natDrops << ",\"queue_drops\":" << queueDrops
      << ",\"wall_s\":" << Num(wall) << ",\"cpu_ms_per_sim_s\":" << Num(wall * 1000 / ((end + drain) / 1000)) << "}";
    const std::string summary = j.str();
    if (opt.verbose) {
        for (const Node& d : nodes) {
            const MeshStats& ms = d.mesh->Stats();
            const auto& ns = net.Stats(d.port);
            std::printf("  node %3d %-13s %-9s access %5.1f ms up %7.0f kbps | links %3zu dials %u failed %u | sent %llu relayed %llu unroutable %llu fwd %llu | drops nat %llu queue %llu loss %llu\n",
                        d.id, d.access.c_str(), NatName(d.link.nat), d.link.accessMs, d.link.upKbps, d.mesh->Links().size(), ms.dials, ms.dialFailures,
                        (unsigned long long)ms.sentDirect, (unsigned long long)ms.sentRelayed, (unsigned long long)ms.unroutable, (unsigned long long)ms.forwarded,
                        (unsigned long long)ns.natDrops, (unsigned long long)ns.queueDrops, (unsigned long long)ns.lossDrops);
        }
    }
    if (!opt.traceDir.empty()) { // everything the visualiser draws
        std::ostringstream t;
        t << "{\"summary\":" << summary << ",\"measureMs\":" << Num(opt.measureMs) << ",\"nodes\":[";
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const Node& d = nodes[i];
            const double kbps = double(net.Stats(d.port).sentBytes - d.sentAtWarm) * 8 / (opt.measureMs + drain);
            t << (i ? "," : "") << "{\"id\":" << d.id << ",\"server\":" << (d.server ? "true" : "false") << ",\"region\":\"" << d.region << "\",\"access\":\"" << d.access
              << "\",\"nat\":\"" << NatName(d.link.nat) << "\",\"lat\":" << Num(d.link.latDeg) << ",\"lon\":" << Num(d.link.lonDeg)
              << ",\"accessMs\":" << Num(d.link.accessMs) << ",\"upKbps\":" << Num(d.link.upKbps) << ",\"downKbps\":" << Num(d.link.downKbps)
              << ",\"gx\":" << Num(d.gx) << ",\"gy\":" << Num(d.gy) << ",\"sentKbps\":" << Num(kbps)
              << ",\"forwardKbps\":" << Num(double(d.mesh->Stats().forwardedBytes) * 8 / (end + drain)) << ",\"interest\":" << (d.server ? n : int(interest[std::size_t(d.id)].size())) << "}";
        }
        t << "],\"links\":[";
        bool first = true;
        for (const Node& d : nodes) {
            for (const auto& [other, rtt] : d.mesh->Links()) {
                if (other <= d.id) { continue; }
                const TransportStats st = d.transport->Stats(d.mesh->LinkPeer(other));
                t << (first ? "" : ",") << "{\"a\":" << d.id << ",\"b\":" << other << ",\"rtt\":" << Num(rtt) << ",\"loss\":" << Num(st.packetLoss)
                  << ",\"bytes\":" << (st.bytesSent + st.bytesReceived) << ",\"at\":" << Num(d.mesh->LinkedAt(other)) << "}";
                first = false;
            }
        }
        t << "],\"routes\":[";
        first = true;
        if (!server) {
            for (const Node& d : nodes) {
                if (d.server) { continue; } // (the relay server has no interest set of its own)
                for (MeshNodeId b : interest[std::size_t(d.id)]) {
                    const MeshRoute r = d.mesh->Route(b);
                    if (r.kind == MeshRoute::Kind::Relay) { t << (first ? "" : ",") << "[" << d.id << "," << r.via << "," << b << "," << Num(r.rttMs) << "]", first = false; }
                    else if (r.kind == MeshRoute::Kind::None) { t << (first ? "" : ",") << "[" << d.id << ",-1," << b << ",0]", first = false; }
                }
            }
        }
        t << "],\"flights\":[";
        for (std::size_t i = 0; i < flights.size(); ++i) {
            const Flight& f = flights[i];
            t << (i ? "," : "") << "[" << Num(f.t0) << "," << Num(f.t1) << "," << f.src << "," << f.via << "," << f.dst << "]";
        }
        t << "],\"timeline\":[";
        for (int b = 0; b < bins; ++b) {
            auto& v = binLatency[std::size_t(b)];
            t << (b ? "," : "") << "[" << b * 500 << "," << Num(binExpected[std::size_t(b)] ? double(binDelivered[std::size_t(b)]) / double(binExpected[std::size_t(b)]) : 1) << "," << Num(Percentile(v, 0.95)) << "]";
        }
        t << "]}";
        std::ofstream(opt.traceDir + "/" + sc.Name() + ".json") << t.str();
    }
    return summary;
}

std::vector<std::string> Split(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    for (std::string part; std::getline(ss, part, ',');) { if (!part.empty()) { out.push_back(part); } }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::string profiles = "all", sizes, modes, json;
    int shard = -1, shards = 1;
    bool list = false;
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--profile") { profiles = next(); }
        else if (a == "--sizes") { sizes = next(); }
        else if (a == "--modes") { modes = next(); }
        else if (a == "--shard") { const std::string v = next(); std::sscanf(v.c_str(), "%d/%d", &shard, &shards); }
        else if (a == "--json") { json = next(); }
        else if (a == "--trace") { opt.traceDir = next(); }
        else if (a == "--seconds") { opt.measureMs = std::atof(next().c_str()) * 1000; }
        else if (a == "--seed") { opt.seed = std::uint64_t(std::atoll(next().c_str())); }
        else if (a == "--list") { list = true; }
        else if (a == "--verbose") { opt.verbose = true; }
        else if (a == "--workload") { opt.workload = next(); if (opt.workload != "avatar" && opt.workload != "state") { std::fprintf(stderr, "net_sim: --workload avatar|state\n"); return 2; } }
        else {
            std::printf("usage: net_sim [--list] [--profile lan,broadband,global,hostile|all] [--sizes 1,2,...] [--modes p2p,p2p-direct,server]\n"
                        "               [--shard I/N] [--json FILE] [--trace DIR] [--seconds MEASURE] [--seed S] [--workload avatar|state]\n");
            return 2;
        }
    }
    const auto wantP = Split(profiles), wantM = Split(modes), wantS = Split(sizes);
    std::vector<Scenario> run;
    for (const Scenario& s : AllScenarios(shards)) {
        if (profiles != "all" && std::find(wantP.begin(), wantP.end(), s.profile) == wantP.end()) { continue; }
        if (!wantM.empty() && std::find(wantM.begin(), wantM.end(), s.mode) == wantM.end()) { continue; }
        if (!wantS.empty() && std::find(wantS.begin(), wantS.end(), std::to_string(s.size)) == wantS.end()) { continue; }
        if (shard >= 0 && s.shard != shard) { continue; }
        run.push_back(s);
    }
    if (list) {
        for (const Scenario& s : run) { std::printf("%-28s shard %d/%d  cost %.0f\n", s.Name().c_str(), s.shard, shards, s.cost); }
        return 0;
    }
    std::string all = "[";
    int failures = 0;
    for (std::size_t i = 0; i < run.size(); ++i) {
        const std::string r = Run(run[i], opt);
        std::printf("%s\n", r.c_str());
        std::fflush(stdout);
        all += (i ? ",\n" : "\n") + r;
        failures += r.find("\"delivered\":-1") != std::string::npos;
    }
    all += "\n]\n";
    if (!json.empty()) { std::ofstream(json) << all; }
    return failures ? 1 : 0;
}
