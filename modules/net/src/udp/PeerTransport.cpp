// Our own transport: see PeerTransport.hpp and docs/design/Networking-P2P.md section 7 for the protocol.
#include "macro/net/PeerTransport.hpp"
#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <cstdlib>
#include <random>
#include <unordered_set>

extern "C" {
#include "monocypher.h"
}
#include "Aead.hpp"
#include "../Resolver.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
extern "C" BOOLEAN NTAPI SystemFunction036(PVOID, ULONG); // RtlGenRandom (advapi32)
#pragma comment(lib, "advapi32.lib")
#elif defined(__APPLE__)
#include <stdlib.h>
#elif defined(__linux__)
#include <sys/random.h>
#endif

namespace macro::net {
namespace {

void SecureRandom(void* out, std::size_t n) {
#if defined(_WIN32)
    SystemFunction036(out, ULONG(n));
#elif defined(__APPLE__)
    arc4random_buf(out, n);
#elif defined(__linux__)
    auto* p = static_cast<std::uint8_t*>(out);
    while (n > 0) { const ssize_t got = getrandom(p, n, 0); if (got <= 0) { break; } p += got, n -= std::size_t(got); }
#else
    std::random_device rd; // (the web: no sockets here anyway)
    auto* p = static_cast<std::uint8_t*>(out);
    for (std::size_t i = 0; i < n; ++i) { p[i] = std::uint8_t(rd()); }
#endif
}

enum : std::uint8_t { kHello = 1, kChallenge = 2, kWelcome = 3, kRefused = 4, kPunch = 5, kData = 0x10 };
enum : std::uint8_t { kFrameAck = 1, kFrameMessage = 2, kFramePing = 3, kFrameClose = 4, kFramePad = 5 }; // (pad: the rest of the packet is filler)
enum : std::uint8_t { kFlagReliable = 1, kFlagSequenced = 2, kFlagFragment = 4 };
constexpr std::uint8_t kMagic[4] = {'M', 'C', 'R', '1'};
constexpr std::size_t kDataHeader = 1 + 4 + 8, kMac = 16;
constexpr std::size_t kMaxReassembly = 64u << 20; // per connection (a peer cannot make us hold more)
constexpr std::uint32_t kMaxMessage = 16u << 20;

void Put32(std::vector<std::byte>& b, std::uint32_t v) { for (int i = 0; i < 4; ++i) { b.push_back(std::byte(v >> (8 * i))); } }
void Put64(std::vector<std::byte>& b, std::uint64_t v) { for (int i = 0; i < 8; ++i) { b.push_back(std::byte(v >> (8 * i))); } }
void Put16(std::vector<std::byte>& b, std::uint16_t v) { b.push_back(std::byte(v)), b.push_back(std::byte(v >> 8)); }
void PutBytes(std::vector<std::byte>& b, const void* p, std::size_t n) { const auto* s = static_cast<const std::byte*>(p); b.insert(b.end(), s, s + n); }
std::uint32_t Get32(const std::byte* p) { std::uint32_t v = 0; for (int i = 3; i >= 0; --i) { v = v << 8 | std::uint32_t(p[i]); } return v; }
std::uint64_t Get64(const std::byte* p) { std::uint64_t v = 0; for (int i = 7; i >= 0; --i) { v = v << 8 | std::uint64_t(p[i]); } return v; }
std::uint16_t Get16(const std::byte* p) { return std::uint16_t(std::uint16_t(p[0]) | std::uint16_t(p[1]) << 8); }
const std::uint8_t* U8(const std::byte* p) { return reinterpret_cast<const std::uint8_t*>(p); }
std::uint8_t* U8(std::byte* p) { return reinterpret_cast<std::uint8_t*>(p); }

std::string Fingerprint(const std::array<std::uint8_t, 32>& pub) {
    std::uint8_t h[16];
    crypto_blake2b(h, 16, pub.data(), 32);
    static const char* hex = "0123456789abcdef";
    std::string s = "mcr:";
    for (std::uint8_t b : h) { s += hex[b >> 4], s += hex[b & 15]; }
    return s;
}

void Nonce(std::uint8_t out[24], std::uint64_t pn, std::uint8_t direction) {
    std::memset(out, 0, 24);
    for (int i = 0; i < 8; ++i) { out[i] = std::uint8_t(pn >> (8 * i)); }
    out[8] = direction;
}

} // namespace

// ------------------------------------------------------------------------------------------------- connection state
struct PeerTransport::Connection {
    enum class State : std::uint8_t { Connecting, Accepting, Connected, Closed } state = State::Connecting;
    PeerId peer;
    NetAddress addr;
    NetAddress localAddr{}; ///< server side: our address the client contacted (answers go out from it)
    bool client = false;
    std::uint32_t localId = 0, remoteId = 0;
    std::array<std::uint8_t, 32> ephSecret{}, ephPublic{}, remoteStatic{}, sendKey{}, recvKey{};
    std::uint8_t cookie[16] = {};
    bool haveCookie = false;
    std::string pin;                       ///< client: the host fingerprint we insist on ("" = any)
    std::vector<std::byte> welcome;        ///< server: the Welcome, resent if the client's Hello is repeated
    double helloAt = 0;
    int helloTries = 0;
    std::unique_ptr<dns::Lookup> lookup;   ///< client: the host name still being looked up (no Hello until found)
    // sending
    struct OutMessage {
        std::shared_ptr<const std::vector<std::byte>> data;
        std::uint32_t seq = 0;
        std::uint8_t flags = 0;
        std::uint32_t fragments = 1, acked = 0;
        std::uint32_t fragSize = 0; ///< bytes per fragment, fixed when queued (the path MTU may grow while it is sent)
        std::vector<std::uint8_t> fragAcked;
        double queuedAt = 0;
    };
    struct Channel {
        std::uint32_t nextSeq = 0;
        std::map<std::uint32_t, OutMessage> reliable;          ///< not fully acknowledged yet
        std::deque<std::pair<std::uint32_t, std::uint32_t>> pending; ///< (seq, fragment) to send, reliable
        std::deque<OutMessage> unreliable;                     ///< sent once
        std::size_t unreliableFrag = 0;                        ///< next fragment of unreliable.front()
        double served = 0;                                     ///< bytes sent / weight (fair queuing inside a priority)
        // receiving
        std::uint32_t nextDeliver = 0, lastSequenced = 0;
        bool anySequenced = false;
        struct Partial { std::vector<std::byte> bytes; std::unordered_set<std::uint32_t> seen; std::uint32_t remaining = 0; double started = 0; bool complete = false, reliable = false; };
        std::map<std::uint32_t, Partial> partial;
    };
    std::vector<Channel> channels;
    struct SentFrame { std::uint8_t channel; std::uint32_t seq, fragment; };
    struct SentPacket { std::uint64_t pn; double time; std::uint32_t bytes; bool elicits; std::vector<SentFrame> reliable; };
    std::deque<SentPacket> inFlight;
    std::uint64_t nextPn = 1, largestAcked = 0, recoveryPn = 0;
    std::uint64_t reorder = 3;             ///< packets behind the newest ack before one counts as lost (grows on spurious losses)
    double reorderTime = 1.125;            ///< x RTT, same
    std::deque<std::uint64_t> declaredLost; ///< recent "lost" packet numbers (an ack for one = it was only late)
    // receiving packets
    std::uint64_t largestRecv = 0, recvMask = 0;
    double largestRecvAt = 0;
    bool ackPending = false;
    std::uint32_t unacked = 0;             ///< ack-eliciting packets received since our last ack (16 -> ack at once)
    std::size_t reassembly = 0;
    // timing / congestion
    double srtt = 0, rttvar = 0, lastRecv = 0, lastSend = 0, ptoAt = 0;
    int ptoCount = 0;
    // path MTU probing: the datagram size now, and the probe in flight (its packet number; ~0 = none)
    std::size_t mtu = 0, probeSize = 0;
    std::uint64_t probePn = ~0ull;
    double probeAt = 0, probeSent = 0;
    int probeMisses = 0;
    bool probeDone = false;
    double cwnd = 0, ssthresh = 1e18, bytesInFlight = 0;
    // congestion signals (real-time traffic: random loss on 4G / satellite / Wi-Fi is not congestion; a queue is)
    double minRtt = 0, minRttAt = 0;     ///< lowest round trip over the last 10 s: the path without queues
    double queueingSince = -1;           ///< a "queue" that never drains is a longer route: re-baseline
    // per round trip: the lowest RTT seen in it. Above the baseline by more than max(5 ms, baseline / 4) = a standing
    // queue in some router (jitter alone does not raise a round's minimum): exit slow start, shrink x0.85, no growth
    std::uint64_t roundEndPn = 0;
    double roundMinRtt = 1e18, roundStart = 0, roundAcked = 0; ///< (+ bytes acknowledged in the round: the delivery rate)
    bool standing = false;
    std::uint32_t roundSent = 0, roundLost = 0; ///< packets since the last congestion decision
    bool Queueing() const { return standing || (minRtt > 0 && srtt > minRtt + std::max(10.0, minRtt * 0.5)); }
    double lossEwma = 0;
    std::uint64_t bytesSent = 0, bytesReceived = 0;
    std::string closeReason;

    std::size_t QueuedBytes() const {
        std::size_t n = 0;
        for (const Channel& ch : channels) { n += ch.pending.size() * 1100; for (const auto& m : ch.unreliable) { n += m.data->size(); } }
        return n;
    }
    double Pto() const { return (srtt > 0 ? srtt + std::max(4 * rttvar, 1.0) + 25 : 300) * double(1 << std::min(ptoCount, 6)); }
};

// ------------------------------------------------------------------------------------------------- setup
PeerTransport::PeerTransport(std::unique_ptr<IDatagramSocket> socket, PeerTransportOptions options) : m_socket(std::move(socket)), m_options(options) {
    bool zero = true;
    for (std::uint8_t b : m_options.secretKey) { zero = zero && b == 0; }
    if (zero) { SecureRandom(m_secret.data(), 32); } else { m_secret = m_options.secretKey; }
    crypto_x25519_public_key(m_public.data(), m_secret.data());
    SecureRandom(m_cookieKey.data(), 32);
    SecureRandom(&m_random, sizeof m_random);
    m_random |= 1;
    m_options.mtu = std::clamp<std::size_t>(m_options.mtu, 576, 1400);
}

PeerTransport::~PeerTransport() {
    for (auto& [id, c] : m_byPeer) { if (c->state == Connection::State::Connected) { Close(*c, "transport closed", true); } }
    crypto_wipe(m_secret.data(), 32);
}

std::uint32_t PeerTransport::Random32() {
    m_random ^= m_random << 13, m_random ^= m_random >> 7, m_random ^= m_random << 17;
    return std::uint32_t(m_random >> 16) | 1u;
}

bool PeerTransport::EnsureSocket(std::uint16_t port) {
    if (!m_socket) { m_socket = CreateUdpSocket(); if (!m_socket) { return false; } }
    if (m_socket->LocalPort() != 0) { return port == 0 || m_socket->LocalPort() == port; }
    return m_socket->Bind(port);
}

std::uint16_t PeerTransport::LocalPort() const { return m_socket ? m_socket->LocalPort() : 0; }
std::string PeerTransport::LocalIdentity() const { return Fingerprint(m_public); }
std::string PeerTransport::PeerAddress(PeerId peer) const {
    const Connection* c = Find(peer);
    return c ? c->addr.ToString() : std::string{};
}

std::string PeerTransport::PeerIdentity(PeerId peer) const {
    const Connection* c = Find(peer);
    return c && c->state == Connection::State::Connected ? Fingerprint(c->remoteStatic) : std::string();
}
PeerTransport::Connection* PeerTransport::Find(PeerId peer) const {
    const auto it = m_byPeer.find(peer.value);
    return it == m_byPeer.end() ? nullptr : it->second.get();
}

bool PeerTransport::Listen(std::uint16_t port, const TransportDesc& desc) {
    m_desc = desc;
    m_desc.maxPeers = std::clamp<std::uint32_t>(desc.maxPeers, 1, 1024);
    m_desc.maxMessageBytes = std::min(desc.maxMessageBytes, kMaxMessage);
    if (!EnsureSocket(port)) { return false; }
    m_listening = true;
    return true;
}

PeerId PeerTransport::Connect(const std::string& address, const TransportDesc& desc) {
    if (m_byPeer.empty() && !m_listening) {
        m_desc = desc;
        m_desc.maxPeers = std::clamp<std::uint32_t>(desc.maxPeers, 1, 1024);
        m_desc.maxMessageBytes = std::min(desc.maxMessageBytes, kMaxMessage);
    }
    if (!EnsureSocket(0) || m_byPeer.size() >= m_desc.maxPeers) { return {}; }
    std::string where = address, pin;
    if (const std::size_t hash = address.find('#'); hash != std::string::npos) { where = address.substr(0, hash), pin = address.substr(hash + 1); }
    NetAddress addr;
    std::unique_ptr<dns::Lookup> lookup;
    if (!NetAddress::Parse(where, addr)) { // a name ("host:port"): looked up in the background, the Hello waits for it
        const std::size_t colon = where.rfind(':');
        if (colon == std::string::npos || colon == 0) { return {}; }
        addr.port = std::uint16_t(std::atoi(where.c_str() + colon + 1));
        if (addr.port != 0) { lookup = std::make_unique<dns::Lookup>(where.substr(0, colon), addr.port); }
    }
    if (addr.port == 0) { return {}; }
    auto c = std::make_unique<Connection>();
    c->peer = PeerId{m_nextPeer++}, c->addr = addr, c->client = true, c->pin = pin, c->lookup = std::move(lookup);
    do { c->localId = Random32(); } while (m_byLocalId.count(c->localId));
    SecureRandom(c->ephSecret.data(), 32);
    crypto_x25519_public_key(c->ephPublic.data(), c->ephSecret.data());
    c->channels.resize(m_desc.channels.size());
    c->cwnd = double(m_options.mtu) * 10;
    c->helloAt = -1e9; // (sent by the first Service)
    m_byLocalId[c->localId] = c.get();
    if (!c->lookup) { m_pendingByAddress[addr] = c.get(); }
    const PeerId id = c->peer;
    m_byPeer[id.value] = std::move(c);
    Flush();
    return id;
}

void PeerTransport::Disconnect(PeerId peer) {
    if (Connection* c = Find(peer); c && c->state != Connection::State::Closed) { Close(*c, "disconnected", true); }
}

void PeerTransport::Close(Connection& c, std::string reason, bool tellPeer) {
    if (c.state == Connection::State::Closed) { return; }
    if (tellPeer && c.state == Connection::State::Connected) { // best effort: three copies of a Close frame
        for (int k = 0; k < 3; ++k) {
            std::vector<std::byte> plain;
            plain.push_back(std::byte(kFrameClose));
            const std::string why = reason.substr(0, 200);
            plain.push_back(std::byte(why.size()));
            PutBytes(plain, why.data(), why.size());
            m_packet.clear();
            m_packet.push_back(std::byte(kData)), Put32(m_packet, c.remoteId), Put64(m_packet, c.nextPn);
            const std::size_t at = m_packet.size();
            m_packet.resize(at + plain.size() + kMac);
            std::uint8_t nonce[24];
            Nonce(nonce, c.nextPn++, c.client ? 0 : 1);
            detail::AeadLock(U8(m_packet.data() + at), U8(m_packet.data() + at + plain.size()), c.sendKey.data(), nonce, U8(m_packet.data()), at, U8(plain.data()), plain.size());
            m_socket->SendFrom(c.localAddr, c.addr, m_packet);
        }
    }
    const bool wasConnected = c.state == Connection::State::Connected || c.client;
    c.state = Connection::State::Closed, c.closeReason = std::move(reason);
    if (wasConnected) { m_events.push_back({NetEvent::Type::Disconnected, c.peer, 0, {}, c.closeReason}); }
}

// ------------------------------------------------------------------------------------------------- sending
bool PeerTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    Connection* c = Find(peer);
    if (!c || c->state == Connection::State::Closed || channel >= c->channels.size() || bytes.size() > m_desc.maxMessageBytes) { return false; }
    const Delivery d = m_desc.channels[channel].delivery;
    Connection::Channel& ch = c->channels[channel];
    Connection::OutMessage m;
    m.data = std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end());
    m.seq = ch.nextSeq++;
    m.flags = std::uint8_t((d == Delivery::Reliable ? kFlagReliable : 0) | (d == Delivery::UnreliableSequenced ? kFlagSequenced : 0));
    if (c->mtu == 0) { c->mtu = m_options.mtu; }
    const std::size_t frag = c->mtu - kDataHeader - kMac - 40;
    m.fragSize = std::uint32_t(frag);
    m.fragments = std::max<std::uint32_t>(1, std::uint32_t((bytes.size() + frag - 1) / frag));
    if (m.fragments > 1) { m.flags |= kFlagFragment; }
    m.queuedAt = m_socket->NowMs();
    if (d == Delivery::Reliable) {
        m.fragAcked.assign(m.fragments, 0);
        for (std::uint32_t f = 0; f < m.fragments; ++f) { ch.pending.push_back({m.seq, f}); }
        ch.reliable.emplace(m.seq, std::move(m));
    } else {
        ch.unreliable.push_back(std::move(m));
    }
    return true;
}

void PeerTransport::Punch(const std::string& address) {
    if (!EnsureSocket(0)) { return; }
    NetAddress addr;
    if (!NetAddress::Parse(address.substr(0, address.find('#')), addr) || addr.port == 0) { return; }
    const std::byte punch[1] = {std::byte(kPunch)};
    m_socket->SendTo(addr, punch);
}

void PeerTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    for (auto& [id, c] : m_byPeer) { if (c->state == Connection::State::Connected) { Send(PeerId{id}, channel, bytes); } }
}

void PeerTransport::SendPackets(Connection& c, double now) {
    if (c.mtu == 0) { c.mtu = m_options.mtu; }
    const std::size_t mtu = c.mtu; // (this connection's datagram size: grows when a probe gets through)
    std::vector<std::byte>& plain = m_sendPlain;
    plain.reserve(mtu);
    // lanes in priority order (stable: equal priorities keep their channel order)
    std::vector<std::size_t>& order = m_order;
    order.resize(c.channels.size());
    for (std::size_t i = 0; i < order.size(); ++i) { order[i] = i; }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return m_desc.channels[a].priority < m_desc.channels[b].priority; });
    for (int packets = 0; packets < 512; ++packets) {
        plain.clear();
        Connection::SentPacket sp{c.nextPn, now, 0, false, {}};
        if (c.ackPending) { // ACK: largest + 64-packet bitmap + our delay (0.1 ms units)
            plain.push_back(std::byte(kFrameAck));
            Put64(plain, c.largestRecv), Put64(plain, c.recvMask);
            Put16(plain, std::uint16_t(std::min(65535.0, (now - c.largestRecvAt) * 10)));
            c.ackPending = false, c.unacked = 0;
        }
        const std::size_t room = mtu - kDataHeader - kMac;
        bool full = false;
        // messages, lanes by priority then weight; congestion window limits ack-eliciting data
        // (the top-priority lanes may go 4 packets past the window: realtime traffic never waits behind bulk in flight)
        auto canSend = [&](std::uint8_t priority) { return c.bytesInFlight + double(plain.size()) + double(mtu) <= c.cwnd + (priority == 0 ? 4.0 * double(mtu) : 0.0); };
        for (std::size_t oi = 0; oi < order.size() && !full;) {
            // one priority group: fair queuing by weight inside it (the channel that has been served least per weight
            // goes next; a channel that was idle starts level with the others, so it cannot bank credit)
            std::size_t oj = oi;
            while (oj < order.size() && m_desc.channels[order[oj]].priority == m_desc.channels[order[oi]].priority) { ++oj; }
            auto hasData = [&](Connection::Channel& ch) {
                while (!ch.pending.empty()) {
                    const auto [seq, f] = ch.pending.front();
                    const auto it = ch.reliable.find(seq);
                    if (it != ch.reliable.end() && !it->second.fragAcked[f]) { return true; }
                    ch.pending.pop_front(); // (acknowledged meanwhile)
                }
                while (!ch.unreliable.empty() && now - ch.unreliable.front().queuedAt > 250) { ch.unreliable.pop_front(), ch.unreliableFrag = 0; } // (stale)
                return !ch.unreliable.empty();
            };
            double level = 1e300;
            for (std::size_t k = oi; k < oj; ++k) {
                Connection::Channel& ch = c.channels[order[k]];
                if (hasData(ch)) { level = std::min(level, ch.served); }
            }
            for (std::size_t k = oi; k < oj; ++k) {
                Connection::Channel& ch = c.channels[order[k]];
                if (!hasData(ch)) { ch.served = level < 1e300 ? level : 0; }
            }
            while (!full) {
                std::size_t pick = oj;
                double best = 1e300;
                for (std::size_t k = oi; k < oj; ++k) {
                    Connection::Channel& ch = c.channels[order[k]];
                    if (!hasData(ch)) { continue; }
                    if (ch.served < best) { best = ch.served, pick = k; }
                }
                if (pick == oj) { break; } // (this priority has nothing left)
                const std::size_t chi = order[pick];
                Connection::Channel& ch = c.channels[chi];
                const Connection::OutMessage* m = nullptr;
                std::uint32_t fragment = 0;
                bool reliable = false;
                if (!ch.pending.empty()) {
                    const auto [seq, f] = ch.pending.front();
                    m = &ch.reliable.find(seq)->second, fragment = f, reliable = true;
                } else {
                    m = &ch.unreliable.front(), fragment = std::uint32_t(ch.unreliableFrag);
                }
                const std::size_t fragSize = m->fragSize ? m->fragSize : mtu - kDataHeader - kMac - 40;
                const std::size_t offset = std::size_t(fragment) * fragSize;
                const std::size_t len = std::min(fragSize, m->data->size() - std::min(offset, m->data->size()));
                const std::size_t need = 1 + 1 + 1 + 4 + 2 + ((m->flags & kFlagFragment) ? 8 : 0) + len;
                if (plain.size() + need > room || !canSend(m_desc.channels[chi].priority)) { full = true; break; }
                plain.push_back(std::byte(kFrameMessage)), plain.push_back(std::byte(chi)), plain.push_back(std::byte(m->flags));
                Put32(plain, m->seq), Put16(plain, std::uint16_t(len));
                if (m->flags & kFlagFragment) { Put32(plain, std::uint32_t(offset)), Put32(plain, std::uint32_t(m->data->size())); }
                PutBytes(plain, m->data->data() + offset, len);
                sp.elicits = true;
                ch.served += double(len + 16) / double(std::max<std::uint16_t>(1, m_desc.channels[chi].weight));
                if (reliable) { sp.reliable.push_back({std::uint8_t(chi), m->seq, fragment}), ch.pending.pop_front(); }
                else if (++ch.unreliableFrag >= m->fragments) { ch.unreliable.pop_front(), ch.unreliableFrag = 0; }
            }
            if (!full) { oi = oj; } // (a higher priority with data left blocks the lower ones)
        }
        // keepalive: an idle connection pings (also the probe when the PTO fired)
        if (!sp.elicits && (now - c.lastSend >= m_options.keepaliveMs || c.ptoAt < 0)) {
            plain.push_back(std::byte(kFramePing)), sp.elicits = true;
            if (c.ptoAt < 0) { c.ptoAt = 0; }
        }
        if (plain.empty()) { break; }
        m_packet.clear();
        m_packet.push_back(std::byte(kData)), Put32(m_packet, c.remoteId), Put64(m_packet, c.nextPn);
        const std::size_t at = m_packet.size();
        m_packet.resize(at + plain.size() + kMac);
        std::uint8_t nonce[24];
        Nonce(nonce, c.nextPn, c.client ? 0 : 1);
        detail::AeadLock(U8(m_packet.data() + at), U8(m_packet.data() + at + plain.size()), c.sendKey.data(), nonce, U8(m_packet.data()), at, U8(plain.data()), plain.size());
        // batch: a run of equal-size packets goes out in one call (the last may be shorter); a bigger one starts anew
        if (!m_batch.empty() && (m_packet.size() > m_batchSegment || m_batch.size() + m_packet.size() > 63 * 1024)) {
            EmitBatch(c.localAddr, c.addr);
        }
        if (m_batch.empty()) { m_batchSegment = m_packet.size(); }
        m_batch.insert(m_batch.end(), m_packet.begin(), m_packet.end());
        if (m_packet.size() < m_batchSegment) { EmitBatch(c.localAddr, c.addr); }
        ++c.nextPn;
        c.lastSend = now, c.bytesSent += m_packet.size();
        if (sp.elicits) {
            sp.bytes = std::uint32_t(m_packet.size());
            c.bytesInFlight += sp.bytes, ++c.roundSent;
            if (c.inFlight.empty()) { c.ptoAt = now + c.Pto(); }
            c.inFlight.push_back(std::move(sp));
        }
        if (!full) { break; } // (everything that could go went)
    }
    if (!m_batch.empty()) { EmitBatch(c.localAddr, c.addr); }
    SendMtuProbe(c, now);
}

// ------------------------------------------------------------------------------------------------- receiving
void PeerTransport::Handshake(const Datagram& d, std::uint8_t type) {
    const std::byte* p = d.bytes.data();
    const std::size_t n = d.bytes.size();
    const double now = m_socket->NowMs();
    if (type == kHello) {
        if (!m_listening || n < 1 + 4 + 1 + 4 + 32 + 32 + 16 || std::memcmp(p + 1, kMagic, 4) != 0 || std::uint8_t(p[5]) != 1) { return; }
        if (n < 1000) { return; } // (unpadded hellos are refused: no amplification)
        const std::uint32_t clientId = Get32(p + 6);
        std::array<std::uint8_t, 32> ce{}, cs{};
        std::memcpy(ce.data(), p + 10, 32), std::memcpy(cs.data(), p + 42, 32);
        // already answered (a repeated Hello): the same Welcome again
        for (auto& [id, c] : m_byPeer) {
            if (!c->client && c->addr == d.from && c->remoteId == clientId && c->state != Connection::State::Closed) {
                if (!c->welcome.empty()) { m_socket->SendFrom(d.local, d.from, c->welcome); }
                return;
            }
        }
        // the cookie: keyed hash of (address, client key, 10-second bucket); this one or the previous bucket
        auto cookieFor = [&](std::uint64_t bucket, std::uint8_t out[16]) {
            std::uint8_t msg[18 + 32 + 8];
            std::memcpy(msg, d.from.ip, 16), msg[16] = std::uint8_t(d.from.port), msg[17] = std::uint8_t(d.from.port >> 8);
            std::memcpy(msg + 18, ce.data(), 32);
            for (int i = 0; i < 8; ++i) { msg[50 + i] = std::uint8_t(bucket >> (8 * i)); }
            crypto_blake2b_keyed(out, 16, m_cookieKey.data(), 32, msg, sizeof msg);
        };
        const std::uint64_t bucket = std::uint64_t(now / 10000);
        std::uint8_t want[16], prev[16];
        cookieFor(bucket, want), cookieFor(bucket - 1, prev);
        const std::uint8_t* got = U8(p + 74);
        if (crypto_verify16(got, want) != 0 && crypto_verify16(got, prev) != 0) {
            std::vector<std::byte> ch;
            ch.push_back(std::byte(kChallenge)), Put32(ch, clientId), PutBytes(ch, want, 16);
            m_socket->SendFrom(d.local, d.from, ch);
            return;
        }
        std::size_t live = 0;
        for (auto& [id, c] : m_byPeer) { live += c->state != Connection::State::Closed; }
        if (live >= m_desc.maxPeers) {
            std::vector<std::byte> r;
            r.push_back(std::byte(kRefused)), Put32(r, clientId);
            const char* why = "full";
            PutBytes(r, why, 4);
            m_socket->SendFrom(d.local, d.from, r);
            return;
        }
        auto c = std::make_unique<Connection>();
        c->peer = PeerId{m_nextPeer++}, c->addr = d.from, c->client = false, c->remoteId = clientId, c->remoteStatic = cs;
        c->state = Connection::State::Accepting;
        do { c->localId = Random32(); } while (m_byLocalId.count(c->localId));
        SecureRandom(c->ephSecret.data(), 32);
        crypto_x25519_public_key(c->ephPublic.data(), c->ephSecret.data());
        std::uint8_t ee[32], es[32], se[32], k[64];
        crypto_x25519(ee, c->ephSecret.data(), ce.data());
        crypto_x25519(es, m_secret.data(), ce.data());     // (client eph x our static)
        crypto_x25519(se, c->ephSecret.data(), cs.data()); // (our eph x client static)
        crypto_blake2b_ctx h;
        crypto_blake2b_init(&h, 64);
        crypto_blake2b_update(&h, ee, 32), crypto_blake2b_update(&h, es, 32), crypto_blake2b_update(&h, se, 32);
        crypto_blake2b_update(&h, ce.data(), 32), crypto_blake2b_update(&h, c->ephPublic.data(), 32);
        crypto_blake2b_update(&h, cs.data(), 32), crypto_blake2b_update(&h, m_public.data(), 32);
        crypto_blake2b_final(&h, k);
        std::memcpy(c->recvKey.data(), k, 32), std::memcpy(c->sendKey.data(), k + 32, 32);
        crypto_wipe(ee, 32), crypto_wipe(es, 32), crypto_wipe(se, 32), crypto_wipe(k, 64);
        // Welcome: ids, our keys, and "WLCM" sealed with the new key (proves we hold our static secret)
        std::vector<std::byte>& w = c->welcome;
        w.push_back(std::byte(kWelcome)), Put32(w, clientId), Put32(w, c->localId);
        PutBytes(w, c->ephPublic.data(), 32), PutBytes(w, m_public.data(), 32);
        const std::size_t at = w.size();
        w.resize(at + 4 + kMac);
        std::uint8_t nonce[24];
        Nonce(nonce, ~0ull, 1);
        const std::uint8_t word[4] = {'W', 'L', 'C', 'M'};
        detail::AeadLock(U8(w.data() + at), U8(w.data() + at + 4), c->sendKey.data(), nonce, U8(w.data()), at, word, 4);
        c->localAddr = d.local;
        m_socket->SendFrom(d.local, d.from, w);
        c->channels.resize(m_desc.channels.size());
        c->cwnd = double(m_options.mtu) * 10;
        c->lastRecv = now, c->lastSend = now;
        m_byLocalId[c->localId] = c.get();
        m_byPeer[c->peer.value] = std::move(c);
        return;
    }
    // client side: answers to our Hello
    // (found by our connection id, not by address: a host with several addresses may answer from another one than
    // we dialled; only the authenticated Welcome moves our connection to the address it came from)
    if (n < 5) { return; }
    const auto byId = m_byLocalId.find(Get32(p + 1));
    if (byId == m_byLocalId.end()) { return; }
    Connection& c = *byId->second;
    if (!c.client || c.state != Connection::State::Connecting) { return; }
    if (type == kChallenge && n >= 21) {
        std::memcpy(c.cookie, p + 5, 16), c.haveCookie = true;
        c.helloAt = -1e9, c.helloTries = 0; // (resend now, with the cookie)
        return;
    }
    if (type == kRefused) {
        if (d.from != c.addr) { return; } // (unauthenticated: only from where we dialled)
        m_pendingByAddress.erase(c.addr);
        Close(c, "refused: " + std::string(reinterpret_cast<const char*>(p + 5), n - 5), false);
        return;
    }
    if (type == kWelcome && n >= 1 + 4 + 4 + 32 + 32 + 4 + kMac) {
        std::array<std::uint8_t, 32> se_{}, ss{};
        std::memcpy(se_.data(), p + 9, 32), std::memcpy(ss.data(), p + 41, 32);
        std::uint8_t ee[32], es[32], sE[32], k[64];
        crypto_x25519(ee, c.ephSecret.data(), se_.data());
        crypto_x25519(es, c.ephSecret.data(), ss.data());
        crypto_x25519(sE, m_secret.data(), se_.data());
        crypto_blake2b_ctx h;
        crypto_blake2b_init(&h, 64);
        crypto_blake2b_update(&h, ee, 32), crypto_blake2b_update(&h, es, 32), crypto_blake2b_update(&h, sE, 32);
        crypto_blake2b_update(&h, c.ephPublic.data(), 32), crypto_blake2b_update(&h, se_.data(), 32);
        crypto_blake2b_update(&h, m_public.data(), 32), crypto_blake2b_update(&h, ss.data(), 32);
        crypto_blake2b_final(&h, k);
        std::array<std::uint8_t, 32> send{}, recv{};
        std::memcpy(send.data(), k, 32), std::memcpy(recv.data(), k + 32, 32);
        crypto_wipe(ee, 32), crypto_wipe(es, 32), crypto_wipe(sE, 32), crypto_wipe(k, 64);
        std::uint8_t nonce[24], word[4];
        Nonce(nonce, ~0ull, 1);
        const std::size_t at = 1 + 4 + 4 + 32 + 32;
        if (detail::AeadUnlock(word, U8(p + at + 4), recv.data(), nonce, U8(p), at, U8(p + at), 4) != 0 || std::memcmp(word, "WLCM", 4) != 0) { return; }
        m_pendingByAddress.erase(c.addr);
        c.addr = d.from;
        if (!c.pin.empty() && Fingerprint(ss) != c.pin) { Close(c, "refused: the host is not " + c.pin, false); return; }
        c.remoteId = Get32(p + 5), c.remoteStatic = ss, c.sendKey = send, c.recvKey = recv;
        crypto_wipe(c.ephSecret.data(), 32);
        c.state = Connection::State::Connected, c.lastRecv = now;
        c.ptoAt = -1; // (a ping right away: the server learns the keys work)
        m_events.push_back({NetEvent::Type::Connected, c.peer, 0, {}, {}});
    }
}

void PeerTransport::Receive(const Datagram& d) {
    if (d.bytes.empty()) { return; }
    const std::uint8_t type = std::uint8_t(d.bytes[0]);
    if (type != kData) { Handshake(d, type); return; }
    const std::size_t n = d.bytes.size();
    if (n < kDataHeader + kMac) { return; }
    const std::byte* p = d.bytes.data();
    const auto it = m_byLocalId.find(Get32(p + 1));
    if (it == m_byLocalId.end()) { return; }
    Connection& c = *it->second;
    if (c.state == Connection::State::Closed || c.state == Connection::State::Connecting) { return; }
    const std::uint64_t pn = Get64(p + 5);
    // replay / duplicate window
    if (pn + 64 <= c.largestRecv && c.largestRecv > 64) { return; }
    if (pn <= c.largestRecv && pn != 0) {
        const std::uint64_t bit = c.largestRecv - pn;
        if (bit == 0 || (bit <= 64 && (c.recvMask >> (bit - 1)) & 1)) { return; }
    }
    std::vector<std::byte>& plain = m_recvPlain;
    plain.resize(n - kDataHeader - kMac);
    std::uint8_t nonce[24];
    Nonce(nonce, pn, c.client ? 1 : 0);
    if (detail::AeadUnlock(U8(plain.data()), U8(p + n - kMac), c.recvKey.data(), nonce, U8(p), kDataHeader, U8(p + kDataHeader), plain.size()) != 0) { return; }
    const double now = m_socket->NowMs();
    if (pn > c.largestRecv) {
        const std::uint64_t shift = pn - c.largestRecv;
        c.recvMask = shift >= 64 ? 0 : (c.recvMask << shift);
        if (c.largestRecv && shift <= 64) { c.recvMask |= 1ull << (shift - 1); }
        c.largestRecv = pn, c.largestRecvAt = now;
    } else {
        c.recvMask |= 1ull << (c.largestRecv - pn - 1);
    }
    if (c.addr != d.from) { c.addr = d.from; } // (NAT rebinding: the keys prove who it is)
    c.lastRecv = now, c.bytesReceived += n;
    if (c.state == Connection::State::Accepting) { // the first packet under the new keys: the client is real
        c.state = Connection::State::Connected;
        m_events.push_back({NetEvent::Type::Connected, c.peer, 0, {}, {}});
    }
    HandleFrames(c, plain, now);
    // ack frequency: one ack covers 64 packets, and a busy Poll can take in thousands before it flushes - so after
    // 16 ack-eliciting packets the ack goes out at once (with any data that fits), or the sender would think them lost
    if (c.ackPending && ++c.unacked >= 16 && c.state == Connection::State::Connected) { SendPackets(c, now); }
}

void PeerTransport::FuzzFrames(std::span<const std::byte> plain) {
    if (!m_socket) { return; } // (give it a simulated socket)
    Connection* c = nullptr;
    for (auto& [id, conn] : m_byPeer) { if (conn->state == Connection::State::Connected) { c = conn.get(); } }
    if (!c) { // a fake connected peer (its keys are never used: frames go straight in)
        auto conn = std::make_unique<Connection>();
        conn->peer = PeerId{m_nextPeer++}, conn->state = Connection::State::Connected, conn->localId = Random32();
        if (m_desc.channels.empty()) { m_desc = TransportDesc{}; m_desc.channels.push_back({Delivery::Unreliable}); }
        conn->channels.resize(m_desc.channels.size());
        conn->cwnd = double(m_options.mtu) * 10;
        c = conn.get();
        m_byLocalId[conn->localId] = c;
        m_byPeer[conn->peer.value] = std::move(conn);
    }
    HandleFrames(*c, plain, m_socket->NowMs());
    m_events.clear();
}

void PeerTransport::SendMtuProbe(Connection& c, double now) {
    if (!m_options.mtuProbing || c.probeDone || c.state != Connection::State::Connected || c.probePn != ~0ull) { return; }
    if (c.probeAt == 0) { c.probeAt = now + 1000; return; } // (not during the first second)
    if (now < c.probeAt) { return; }
    std::size_t next = 0;
    for (const std::size_t size : {std::size_t(1280), std::size_t(1400), std::min<std::size_t>(m_options.maxMtu, 1452)}) {
        if (size > c.mtu && size <= m_options.maxMtu) { next = size; break; }
    }
    if (next == 0) { c.probeDone = true; return; }
    // [header][ping, pad...][mac] = next bytes. Outside congestion control: a lost probe means "too big", not "congested".
    std::vector<std::byte>& plain = m_sendPlain;
    plain.assign(next - kDataHeader - kMac, std::byte(0));
    plain[0] = std::byte(kFramePing), plain[1] = std::byte(kFramePad);
    m_packet.clear();
    m_packet.push_back(std::byte(kData)), Put32(m_packet, c.remoteId), Put64(m_packet, c.nextPn);
    const std::size_t at = m_packet.size();
    m_packet.resize(at + plain.size() + kMac);
    std::uint8_t nonce[24];
    Nonce(nonce, c.nextPn, c.client ? 0 : 1);
    detail::AeadLock(U8(m_packet.data() + at), U8(m_packet.data() + at + plain.size()), c.sendKey.data(), nonce, U8(m_packet.data()), at, U8(plain.data()), plain.size());
    m_socket->SendFrom(c.localAddr, c.addr, m_packet);
    c.probePn = c.nextPn++, c.probeSize = next, c.probeSent = now;
    c.bytesSent += m_packet.size();
}

std::size_t PeerTransport::PathMtu(PeerId peer) const {
    const auto it = m_byPeer.find(peer.value);
    return it == m_byPeer.end() ? 0 : (it->second->mtu ? it->second->mtu : m_options.mtu);
}

void PeerTransport::HandleFrames(Connection& c, std::span<const std::byte> plain, double now) {
    std::size_t at = 0;
    while (at < plain.size()) {
        const std::uint8_t f = std::uint8_t(plain[at++]);
        if (f == kFrameAck && at + 18 <= plain.size()) {
            const std::uint64_t largest = Get64(plain.data() + at), mask = Get64(plain.data() + at + 8);
            const double delay = double(Get16(plain.data() + at + 16)) / 10;
            at += 18;
            auto acked = [&](std::uint64_t q) { return q == largest || (q < largest && largest - q <= 64 && (mask >> (largest - q - 1)) & 1); };
            for (auto dit = c.declaredLost.begin(); dit != c.declaredLost.end();) { // spurious losses: reordering, not loss
                if (acked(*dit)) { c.reorder = std::min<std::uint64_t>(c.reorder * 2, 64), c.reorderTime = std::min(c.reorderTime * 1.5, 4.0); dit = c.declaredLost.erase(dit); }
                else { ++dit; }
            }
            if (c.probePn != ~0ull && acked(c.probePn)) { // the path carries the probe's size
                c.mtu = c.probeSize, c.probePn = ~0ull, c.probeMisses = 0, c.probeAt = now + 50;
            }
            bool newest = false;
            double sentAt = 0;
            for (auto pit = c.inFlight.begin(); pit != c.inFlight.end();) {
                if (!acked(pit->pn)) { ++pit; continue; }
                if (pit->pn == largest) { newest = true, sentAt = pit->time; }
                c.bytesInFlight -= pit->bytes, c.roundAcked += pit->bytes;
                for (const auto& fr : pit->reliable) { // fragments acknowledged: a complete message is forgotten
                    auto& ch = c.channels[fr.channel];
                    const auto mit = ch.reliable.find(fr.seq);
                    if (mit == ch.reliable.end() || mit->second.fragAcked[fr.fragment]) { continue; }
                    mit->second.fragAcked[fr.fragment] = 1;
                    if (++mit->second.acked == mit->second.fragments) { ch.reliable.erase(mit); }
                }
                // congestion: grow (slow start below ssthresh, else ~one packet per window) - not while a queue builds
                if (pit->pn > c.recoveryPn && !c.standing) { c.cwnd += c.cwnd < c.ssthresh ? pit->bytes : double(m_options.mtu) * pit->bytes / c.cwnd; }
                c.lossEwma *= 0.95; // (per packet: an ack pulls the loss estimate down, a loss pushes it up)
                pit = c.inFlight.erase(pit);
            }
            if (newest && largest > c.largestAcked) {
                const double sample = std::max(0.05, now - sentAt - std::min(delay, 50.0));
                if (c.srtt == 0) { c.srtt = sample, c.rttvar = sample / 2; }
                else { c.rttvar = 0.75 * c.rttvar + 0.25 * std::fabs(c.srtt - sample), c.srtt = 0.875 * c.srtt + 0.125 * sample; }
                if (c.minRtt == 0 || sample < c.minRtt || now - c.minRttAt > 10000) { c.minRtt = sample, c.minRttAt = now; }
                c.roundMinRtt = std::min(c.roundMinRtt, sample);
            }
            if (largest >= c.roundEndPn && c.roundMinRtt < 1e17) { // a round trip completed: was there a standing queue in it?
                c.standing = c.roundMinRtt > c.minRtt + std::max(5.0, c.minRtt * 0.25);
                if (c.standing) {
                    // drain: to ~1.5x what the path delivered per baseline round trip (the queue goes in a round or
                    // two), at least a 15% step; and out of slow start
                    const double rate = c.roundAcked / std::max(1.0, now - c.roundStart); // bytes per ms, while the queue was full
                    const double bdp = rate * c.minRtt * 1.5;
                    c.cwnd = std::max(double(m_options.mtu) * 4, std::min(c.cwnd * 0.85, std::max(bdp, double(m_options.mtu) * 4)));
                    c.ssthresh = std::min(c.ssthresh, c.cwnd);
                    if (c.queueingSince < 0) { c.queueingSince = now; }
                    else if (now - c.queueingSince > std::max(2000.0, 8 * c.srtt)) { // shrinking did not drain it: a longer route
                        c.minRtt = c.roundMinRtt, c.minRttAt = now, c.queueingSince = -1, c.standing = false;
                    }
                } else {
                    c.queueingSince = -1;
                }
                c.roundEndPn = c.nextPn, c.roundMinRtt = 1e18, c.roundStart = now, c.roundAcked = 0;
            }
            c.largestAcked = std::max(c.largestAcked, largest);
            c.ptoCount = 0;
            c.ptoAt = c.inFlight.empty() ? 0 : now + c.Pto();
            // loss: 3 packets behind the newest acknowledged, or older than 9/8 RTT
            const double lossTime = std::max(c.srtt, 1.0) * c.reorderTime;
            bool lost = false;
            for (auto pit = c.inFlight.begin(); pit != c.inFlight.end();) {
                if (pit->pn < c.largestAcked && (pit->pn + c.reorder <= c.largestAcked || now - pit->time > lossTime)) {
                    c.declaredLost.push_back(pit->pn);
                    if (c.declaredLost.size() > 256) { c.declaredLost.pop_front(); }
                    c.bytesInFlight -= pit->bytes;
                    for (const auto& fr : pit->reliable) { c.channels[fr.channel].pending.push_front({fr.seq, fr.fragment}); }
                    if (pit->pn > c.recoveryPn) { lost = true; }
                    ++c.roundLost;
                    pit = c.inFlight.erase(pit);
                    c.lossEwma = c.lossEwma * 0.95 + 0.05;
                } else {
                    ++pit;
                }
            }
            // losses, once per round trip: back off (x0.7) only when they look like congestion - a queue building in
            // the round trip, or more than 10% of the round lost. Scattered random loss (radio, satellite) is ignored:
            // loss-based halving would throttle a 4G player's game state far below what the link carries.
            if (lost) {
                const double rate = double(c.roundLost) / double(std::max<std::uint32_t>(1, c.roundSent));
                if (c.Queueing() || rate > 0.1) { c.ssthresh = std::max(c.cwnd * 0.7, double(m_options.mtu) * 2), c.cwnd = c.ssthresh; }
                c.recoveryPn = c.nextPn, c.roundSent = 0, c.roundLost = 0;
            }
            c.bytesInFlight = std::max(0.0, c.bytesInFlight);
        } else if (f == kFrameMessage && at + 8 <= plain.size()) {
            const std::uint8_t chi = std::uint8_t(plain[at]), flags = std::uint8_t(plain[at + 1]);
            const std::uint32_t seq = Get32(plain.data() + at + 2);
            const std::size_t len = Get16(plain.data() + at + 6);
            at += 8;
            std::uint32_t offset = 0, total = std::uint32_t(len);
            if (flags & kFlagFragment) {
                if (at + 8 > plain.size()) { break; }
                offset = Get32(plain.data() + at), total = Get32(plain.data() + at + 4), at += 8;
            }
            if (at + len > plain.size() || chi >= c.channels.size()) { break; }
            c.ackPending = true;
            const std::byte* data = plain.data() + at;
            at += len;
            if (total > m_desc.maxMessageBytes || std::size_t(offset) + len > total) { continue; }
            auto& ch = c.channels[chi];
            const bool reliable = flags & kFlagReliable;
            if (reliable && (seq - ch.nextDeliver) > 0x7fffffffu) { continue; } // (already delivered: a retransmission)
            auto deliver = [&](std::uint32_t s, std::span<const std::byte> bytes) {
                if (flags & kFlagSequenced) {
                    if (ch.anySequenced && std::int32_t(s - ch.lastSequenced) <= 0) { return; } // (older than one delivered)
                    ch.anySequenced = true, ch.lastSequenced = s;
                }
                m_events.push_back({NetEvent::Type::Message, c.peer, chi, m_rx.Copy(bytes), {}}); // (no allocation once warm)
            };
            std::vector<std::byte> whole;
            std::span<const std::byte> ready;
            bool complete = false;
            if (!(flags & kFlagFragment)) {
                ready = {data, len}, complete = true; // (straight from the datagram: no copy until delivery)
            } else { // reassembly (fragment size = this fragment's length unless it is the last one)
                auto& part = ch.partial[seq];
                if (part.bytes.empty() && !part.complete) {
                    if (c.reassembly + total > kMaxReassembly || total == 0) { ch.partial.erase(seq); continue; }
                    part.bytes.resize(total), part.started = now, part.remaining = total, part.reliable = reliable;
                    c.reassembly += total;
                }
                if (part.complete || part.bytes.size() != total || len == 0 || !part.seen.insert(offset).second) { continue; } // (duplicates: same offset)
                if (len > part.remaining) { continue; }
                part.remaining -= std::uint32_t(len);
                std::memcpy(part.bytes.data() + offset, data, len);
                if (part.remaining == 0) { whole = std::move(part.bytes), ready = whole, complete = true, c.reassembly -= total; ch.partial.erase(seq); }
            }
            if (!complete) { continue; }
            if (!reliable) { deliver(seq, ready); continue; }
            if (seq == ch.nextDeliver) {
                deliver(seq, ready), ++ch.nextDeliver;
                for (auto pit = ch.partial.find(ch.nextDeliver); pit != ch.partial.end() && pit->second.complete; pit = ch.partial.find(ch.nextDeliver)) {
                    deliver(pit->first, pit->second.bytes);
                    ch.partial.erase(pit), ++ch.nextDeliver;
                }
            } else { // ahead of a missing one: held until the gap fills (the one case that copies into its own vector)
                auto& held = ch.partial[seq];
                held.bytes.assign(ready.begin(), ready.end()), held.complete = true;
            }
        } else if (f == kFramePing) {
            c.ackPending = true;
        } else if (f == kFramePad) {
            break; // (filler to the end: an MTU probe)
        } else if (f == kFrameClose && at < plain.size()) {
            const std::size_t len = std::min<std::size_t>(std::uint8_t(plain[at]), plain.size() - at - 1);
            Close(c, "closed by peer: " + std::string(reinterpret_cast<const char*>(plain.data() + at + 1), len), false);
            return;
        } else {
            break; // (unknown frame: the rest is unreadable)
        }
    }
}

// ------------------------------------------------------------------------------------------------- the frame step
void PeerTransport::Service(Connection& c, double now) {
    if (c.state == Connection::State::Connecting) {
        if (c.lookup) {
            const dns::Result r = c.lookup->Poll();
            if (!r.done) { return; }
            c.lookup.reset();
            if (!dns::AddressBytes(r, c.addr.ip)) { Close(c, "cannot find the host: " + (r.error.empty() ? std::string("no address") : r.error), false); return; }
            m_pendingByAddress[c.addr] = &c;
        }
        if (now - c.helloAt < 250) { return; }
        if (++c.helloTries > 20) { m_pendingByAddress.erase(c.addr); Close(c, "no answer from " + c.addr.ToString(), false); return; }
        c.helloAt = now;
        std::vector<std::byte> h;
        h.push_back(std::byte(kHello)), PutBytes(h, kMagic, 4), h.push_back(std::byte(1)), Put32(h, c.localId);
        PutBytes(h, c.ephPublic.data(), 32), PutBytes(h, m_public.data(), 32);
        if (c.haveCookie) { PutBytes(h, c.cookie, 16); } else { h.resize(h.size() + 16); }
        h.resize(m_options.mtu); // (padded: the answer is never bigger than the question)
        m_socket->SendTo(c.addr, h);
        return;
    }
    if (c.state == Connection::State::Closed) { return; }
    if (now - c.lastRecv > m_options.timeoutMs) { Close(c, "timed out", false); return; }
    if (c.state == Connection::State::Accepting) { // (a client that never confirms frees its slot after 3 s)
        if (now - c.lastRecv > 3000) { Close(c, "handshake not finished", false); }
        return;
    }
    // probe timeout: nothing acknowledged for a while - the oldest packets count as lost, and a probe goes out
    if (!c.inFlight.empty() && c.ptoAt > 0 && now >= c.ptoAt) {
        for (auto pit = c.inFlight.begin(); pit != c.inFlight.end();) {
            if (now - pit->time >= c.Pto()) {
                c.bytesInFlight -= pit->bytes;
                for (const auto& fr : pit->reliable) { c.channels[fr.channel].pending.push_front({fr.seq, fr.fragment}); }
                pit = c.inFlight.erase(pit);
            } else { ++pit; }
        }
        c.bytesInFlight = std::max(0.0, c.bytesInFlight);
        ++c.ptoCount;
        c.ptoAt = -1; // (SendPackets adds a ping)
        // black hole: two probe timeouts in a row at a probed size - the path may have shrunk: back to the safe size
        if (c.ptoCount >= 2 && c.mtu > m_options.mtu) { c.mtu = m_options.mtu, c.probeDone = false, c.probeMisses = 0, c.probeAt = now + 30000; }
    }
    if (c.probePn != ~0ull && now - c.probeSent > std::max(3.0 * c.srtt, 300.0)) { // a probe lost: too big (or bad luck)
        c.probePn = ~0ull, c.probeAt = now + 200;
        if (++c.probeMisses >= 3) { c.probeDone = true; }
    }
    // stale unreliable reassemblies
    for (auto& ch : c.channels) {
        for (auto pit = ch.partial.begin(); pit != ch.partial.end();) {
            if (!pit->second.complete && !pit->second.reliable && now - pit->second.started > 5000) { // (unreliable only: reliable ones always finish)
                c.reassembly -= pit->second.bytes.size();
                pit = ch.partial.erase(pit);
            }
            else { ++pit; }
        }
    }
    SendPackets(c, now);
    if (c.ptoAt < 0 && !c.inFlight.empty()) { c.ptoAt = now + c.Pto(); }
}

void PeerTransport::EmitBatch(const NetAddress& local, const NetAddress& to) {
    if (m_batch.empty()) { return; }
    if (!m_deferSends) {
        m_socket->SendBatchFrom(local, to, m_batch, m_batchSegment);
    } else {
        m_outRecords.push_back({local, to, m_outBytes.size(), m_batch.size(), m_batchSegment});
        m_outBytes.insert(m_outBytes.end(), m_batch.begin(), m_batch.end());
    }
    m_batch.clear();
}

void PeerTransport::Flush() {
    if (!m_socket) { return; }
    const double now = m_socket->NowMs();
    // every connection's packets first, then one SendMany: a server with hundreds of peers makes a few system calls
    // per tick instead of one per peer (acks and state updates are mostly one small packet each)
    m_deferSends = true;
    for (auto& [id, c] : m_byPeer) { Service(*c, now); }
    m_deferSends = false;
    if (!m_outRecords.empty()) {
        m_outRuns.clear();
        for (const OutRecord& r : m_outRecords) { m_outRuns.push_back({r.local, r.to, std::span<const std::byte>(m_outBytes.data() + r.offset, r.size), r.segment}); }
        m_socket->SendMany(m_outRuns);
        m_outRecords.clear(), m_outBytes.clear();
    }
}

void PeerTransport::Poll(std::vector<NetEvent>& out) {
    m_rx.Reset(); // (the payloads handed out by the last Poll are no longer used)
    if (m_socket) {
        for (int round = 0; round < 64; ++round) {
            m_datagrams.clear();
            const std::size_t n = m_socket->Receive(m_datagrams, 256);
            for (const Datagram& d : m_datagrams) { Receive(d); }
            if (n < 256) { break; }
        }
        Flush();
    }
    for (NetEvent& e : m_events) { out.push_back(std::move(e)); }
    m_events.clear();
    // forget closed connections (their Disconnected event is out)
    for (auto it = m_byPeer.begin(); it != m_byPeer.end();) {
        if (it->second->state == Connection::State::Closed) {
            m_byLocalId.erase(it->second->localId);
            for (auto p = m_pendingByAddress.begin(); p != m_pendingByAddress.end();) { if (p->second == it->second.get()) { p = m_pendingByAddress.erase(p); } else { ++p; } }
            it = m_byPeer.erase(it);
        } else { ++it; }
    }
}

TransportStats PeerTransport::Stats(PeerId peer) const {
    TransportStats s;
    const Connection* c = Find(peer);
    if (!c) { return s; }
    s.roundTripMs = float(c->srtt), s.jitterMs = float(c->rttvar), s.packetLoss = float(c->lossEwma);
    s.bytesSent = c->bytesSent, s.bytesReceived = c->bytesReceived;
    s.sendRateKbps = c->srtt > 0 ? float(c->cwnd * 8 / c->srtt) : 0.0f;
    s.queuedBytes = std::uint32_t(std::min<std::size_t>(c->QueuedBytes(), 0xffffffffu));
    s.encrypted = true;
    return s;
}

} // namespace macro::net
