#include "macro/net/BlobTransfer.hpp"
#include <algorithm>
#include <cstring>
#include <utility>
#include "macro/net/Serialize.hpp"
extern "C" {
#include "monocypher.h"
}

namespace macro::net {
namespace {
using Key = std::pair<std::uint32_t, std::uint64_t>;
constexpr std::size_t kChunkHeader = 1 + 8 + 8;
void Put64(std::vector<std::byte>& b, std::uint64_t v) { for (int i = 0; i < 8; ++i) { b.push_back(std::byte(v >> (8 * i))); } }
std::uint64_t Get64(const std::byte* p) { std::uint64_t v = 0; for (int i = 0; i < 8; ++i) { v |= std::uint64_t(std::uint8_t(p[i])) << (8 * i); } return v; }

// BLAKE2b-256 of `size` bytes read through `source` (in 64 KB pieces: a big file is never loaded whole)
bool HashOf(const BlobTransfer::Source& source, std::uint64_t size, std::array<std::uint8_t, 32>& out) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 32);
    std::vector<std::byte> buf(64 * 1024);
    for (std::uint64_t at = 0; at < size;) {
        const std::size_t want = std::size_t(std::min<std::uint64_t>(buf.size(), size - at));
        const std::size_t got = source(at, std::span<std::byte>(buf.data(), want));
        if (got == 0) { return false; }
        crypto_blake2b_update(&ctx, reinterpret_cast<const std::uint8_t*>(buf.data()), got);
        at += got;
    }
    crypto_blake2b_final(&ctx, out.data());
    return true;
}
}

BlobTransfer::BlobTransfer(INetTransport& transport, std::uint8_t channel) : BlobTransfer(transport, channel, Options{}) {}
BlobTransfer::BlobTransfer(INetTransport& transport, std::uint8_t channel, Options options) : m_transport(transport), m_channel(channel), m_options(options) {}

std::uint64_t BlobTransfer::Offer(PeerId peer, std::string name, std::uint64_t size, Source source) {
    Outgoing o;
    o.info.id = m_nextId++, o.info.name = std::move(name), o.info.size = size, o.source = std::move(source);
    if (!HashOf(o.source, size, o.info.hash)) { Fail(peer, o.info, false, "could not read the source"); return 0; }
    std::vector<std::byte> m{std::byte('O')};
    Put64(m, o.info.id), Put64(m, size);
    for (std::uint8_t b : o.info.hash) { m.push_back(std::byte(b)); }
    BitWriter w;
    w.String(o.info.name);
    m.insert(m.end(), w.Bytes().begin(), w.Bytes().end());
    m_transport.Send(peer, m_channel, m);
    const std::uint64_t id = o.info.id;
    m_out[{peer.value, id}] = std::move(o);
    return id;
}

std::uint64_t BlobTransfer::Offer(PeerId peer, std::string name, std::shared_ptr<const std::vector<std::byte>> data) {
    const std::uint64_t size = data->size();
    return Offer(peer, std::move(name), size, [data](std::uint64_t offset, std::span<std::byte> out) {
        const std::size_t n = std::size_t(std::min<std::uint64_t>(out.size(), data->size() - std::min<std::uint64_t>(offset, data->size())));
        std::memcpy(out.data(), data->data() + offset, n);
        return n;
    });
}

void BlobTransfer::Accept(PeerId peer, std::uint64_t id) {
    const auto it = m_in.find({peer.value, id});
    if (it == m_in.end() || it->second.accepted) { return; }
    it->second.memory = true;
    it->second.bytes.reserve(std::size_t(it->second.info.size));
    Accept(peer, id, {}, 0, {});
}

void BlobTransfer::Accept(PeerId peer, std::uint64_t id, Sink sink, std::uint64_t have, Source readHave) {
    const auto it = m_in.find({peer.value, id});
    if (it == m_in.end() || it->second.accepted) { return; }
    Incoming& in = it->second;
    in.accepted = true, in.sink = std::move(sink), in.readHave = std::move(readHave);
    in.have = std::min(have, in.info.size), in.received = in.have;
    std::vector<std::byte> m{std::byte('A')};
    Put64(m, id), Put64(m, in.have);
    m_transport.Send(peer, m_channel, m);
}

void BlobTransfer::Decline(PeerId peer, std::uint64_t id, std::string why) {
    m_in.erase({peer.value, id});
    std::vector<std::byte> m{std::byte('X')};
    Put64(m, id);
    BitWriter w;
    w.Bool(true), w.String(why); // (true: about the sender's blob)
    m.insert(m.end(), w.Bytes().begin(), w.Bytes().end());
    m_transport.Send(peer, m_channel, m);
}

void BlobTransfer::Cancel(PeerId peer, std::uint64_t id, std::string why) {
    const bool mine = m_out.erase({peer.value, id}) != 0;
    if (!mine) { m_in.erase({peer.value, id}); }
    std::vector<std::byte> m{std::byte('X')};
    Put64(m, id);
    BitWriter w;
    w.Bool(!mine), w.String(why); // (whose blob: the receiver of this message's own outgoing one when we cancel an incoming)
    m.insert(m.end(), w.Bytes().begin(), w.Bytes().end());
    m_transport.Send(peer, m_channel, m);
}

void BlobTransfer::Fail(PeerId peer, const BlobInfo& info, bool incoming, std::string why) {
    BlobEvent e;
    e.type = BlobEvent::Type::Failed, e.peer = peer, e.info = info, e.error = std::move(why), e.incoming = incoming;
    m_events.push_back(std::move(e));
}

bool BlobTransfer::OnMessage(const NetEvent& event) {
    if (event.type != NetEvent::Type::Message || event.channel != m_channel || event.payload.empty()) { return false; }
    const std::byte* p = event.payload.data();
    const std::size_t n = event.payload.size();
    const PeerId peer = event.peer;
    switch (char(p[0])) {
    case 'O': {
        if (n < 1 + 8 + 8 + 32) { return true; }
        Incoming in;
        in.info.id = Get64(p + 1), in.info.size = Get64(p + 9);
        std::memcpy(in.info.hash.data(), p + 17, 32);
        BitReader r(std::span<const std::byte>(p + 49, n - 49));
        in.info.name = r.String(4096);
        if (!r.Ok()) { return true; }
        if (in.info.size > m_options.maxIncomingBytes) { Decline(peer, in.info.id, "too large"); Fail(peer, in.info, true, "too large"); return true; }
        BlobEvent e;
        e.type = BlobEvent::Type::Offered, e.peer = peer, e.info = in.info;
        m_in[{peer.value, in.info.id}] = std::move(in);
        m_events.push_back(std::move(e));
        return true;
    }
    case 'A': {
        if (n < 17) { return true; }
        const auto it = m_out.find({peer.value, Get64(p + 1)});
        if (it == m_out.end() || it->second.started) { return true; }
        it->second.started = true, it->second.next = std::min(Get64(p + 9), it->second.info.size);
        return true;
    }
    case 'X': {
        if (n < 9) { return true; }
        const std::uint64_t id = Get64(p + 1);
        BitReader r(std::span<const std::byte>(p + 9, n - 9));
        const bool aboutOurs = r.Bool();
        const std::string why = r.String(1024);
        if (aboutOurs) {
            if (const auto it = m_out.find({peer.value, id}); it != m_out.end()) { Fail(peer, it->second.info, false, "peer: " + why), m_out.erase(it); }
        } else if (const auto it = m_in.find({peer.value, id}); it != m_in.end()) {
            Fail(peer, it->second.info, true, "peer: " + why), m_in.erase(it);
        }
        return true;
    }
    case 'C': {
        if (n < kChunkHeader) { return true; }
        const auto it = m_in.find({peer.value, Get64(p + 1)});
        if (it == m_in.end() || !it->second.accepted) { return true; }
        Incoming& in = it->second;
        const std::uint64_t offset = Get64(p + 9);
        const std::span<const std::byte> bytes(p + kChunkHeader, n - kChunkHeader);
        if (offset != in.received || offset + bytes.size() > in.info.size) { // (reliable + ordered: anything else is not ours)
            Cancel(peer, in.info.id, "bad chunk"), Fail(peer, in.info, true, "bad chunk");
            return true;
        }
        if (in.memory) { in.bytes.insert(in.bytes.end(), bytes.begin(), bytes.end()); }
        else if (in.sink && !in.sink(offset, bytes)) { const BlobInfo info = in.info; Cancel(peer, info.id, "receiver could not store it"); Fail(peer, info, true, "sink refused"); return true; }
        in.received += bytes.size();
        if (in.received >= in.nextProgress) {
            BlobEvent e;
            e.type = BlobEvent::Type::Progress, e.peer = peer, e.info = in.info, e.done = in.received;
            m_events.push_back(std::move(e));
            in.nextProgress = in.received + std::max<std::uint64_t>(in.info.size / 20, 1); // (~5% steps)
        }
        return true;
    }
    case 'E': {
        if (n < 9) { return true; }
        const auto it = m_in.find({peer.value, Get64(p + 1)});
        if (it == m_in.end() || !it->second.accepted) { return true; }
        Incoming in = std::move(it->second);
        m_in.erase(it);
        if (in.received != in.info.size) { Fail(peer, in.info, true, "ended early"); return true; }
        // the hash over everything: the resumed prefix (read back) + what arrived
        std::array<std::uint8_t, 32> got{};
        bool ok = false;
        if (in.memory) {
            crypto_blake2b(got.data(), 32, reinterpret_cast<const std::uint8_t*>(in.bytes.data()), in.bytes.size());
            ok = true;
        } else if (in.readHave || in.have == 0) {
            Source read = in.readHave;
            ok = read ? HashOf(read, in.info.size, got) : false;
        }
        if (!ok || got != in.info.hash) { Fail(peer, in.info, true, ok ? "hash mismatch" : "cannot read it back to check (no readHave)"); return true; }
        BlobEvent e;
        e.type = BlobEvent::Type::Completed, e.peer = peer, e.info = in.info, e.done = in.received, e.data = std::move(in.bytes);
        m_events.push_back(std::move(e));
        return true;
    }
    default:
        return false;
    }
}

void BlobTransfer::OnDisconnected(PeerId peer) {
    for (auto it = m_out.begin(); it != m_out.end();) {
        if (it->first.first == peer.value) { Fail(peer, it->second.info, false, "peer left"), it = m_out.erase(it); } else { ++it; }
    }
    for (auto it = m_in.begin(); it != m_in.end();) {
        if (it->first.first == peer.value) { Fail(peer, it->second.info, true, "peer left"), it = m_in.erase(it); } else { ++it; }
    }
}

void BlobTransfer::Update() {
    for (auto it = m_out.begin(); it != m_out.end();) {
        Outgoing& o = it->second;
        const PeerId peer{it->first.first};
        // (the transport's queue for this peer stays under the window: other lanes and other transfers keep moving)
        while (o.started && !o.ended && m_transport.Stats(peer).queuedBytes < m_options.windowBytes) {
            if (o.next >= o.info.size) {
                std::vector<std::byte> m{std::byte('E')};
                Put64(m, o.info.id);
                m_transport.Send(peer, m_channel, m);
                o.ended = true;
                break;
            }
            const std::size_t want = std::size_t(std::min<std::uint64_t>(m_options.chunkBytes, o.info.size - o.next));
            m_scratch.assign(kChunkHeader + want, std::byte{0});
            m_scratch[0] = std::byte('C');
            for (int i = 0; i < 8; ++i) { m_scratch[1 + i] = std::byte(o.info.id >> (8 * i)), m_scratch[9 + i] = std::byte(o.next >> (8 * i)); }
            const std::size_t got = o.source(o.next, std::span<std::byte>(m_scratch.data() + kChunkHeader, want));
            if (got == 0) { break; } // (source not ready / failed: try next frame)
            m_scratch.resize(kChunkHeader + got);
            if (!m_transport.Send(peer, m_channel, m_scratch)) { break; }
            o.next += got;
        }
        if (o.ended) {
            BlobEvent e;
            e.type = BlobEvent::Type::Sent, e.peer = peer, e.info = o.info, e.done = o.info.size, e.incoming = false;
            m_events.push_back(std::move(e));
            it = m_out.erase(it);
        } else {
            ++it;
        }
    }
}

std::vector<BlobEvent> BlobTransfer::TakeEvents() { return std::exchange(m_events, {}); }

} // namespace macro::net
