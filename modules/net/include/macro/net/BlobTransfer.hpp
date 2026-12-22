// Files and blobs over a reliable channel: what server-to-client mod sharing (and level / replay / avatar
// downloads) needs. Works over any INetTransport.
//
//   BlobTransfer blobs(transport, /*channel*/ 3);          // a Reliable channel, low priority (a lane: never slows input)
//   sender:   blobs.Offer(peer, "mods/cars.pak", size, [&](uint64_t offset, std::span<std::byte> out) { read; return n; });
//   receiver: for (auto& e : blobs.TakeEvents())
//                 if (e.type == BlobEvent::Type::Offered) blobs.Accept(e.peer, e.info.id);        // into memory, or
//                 // blobs.Accept(e.peer, e.info.id, sink, haveBytes, readHave) to write to a file / resume
//   each frame: blobs.Update(); and hand every Message on the channel to blobs.OnMessage(event).
//
// Flow: Offer (id, size, BLAKE2b-256 of the whole blob, name) -> Accept (resume offset) or Decline -> chunks of
// 64 KB, kept to `windowBytes` queued in the transport (TransportStats::queuedBytes) so a big download never fills the
// connection's memory or hides other lanes -> End; the receiver hashes everything it has (including a resumed
// prefix) and reports Completed only on a matching hash, else Failed ("hash mismatch"). Either side may Cancel.
// Wire (one message each): 'O' u64 id, u64 size, 32 hash, str name | 'A' u64 id, u64 from | 'X' u64 id, str why |
// 'C' u64 id, u64 offset, bytes | 'E' u64 id.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "macro/net/INetTransport.hpp"

namespace macro::net {

struct BlobInfo {
    std::uint64_t id = 0;
    std::string name;
    std::uint64_t size = 0;
    std::array<std::uint8_t, 32> hash{}; ///< BLAKE2b-256 of the whole blob
};

struct BlobEvent {
    enum class Type : std::uint8_t { Offered, Progress, Completed, Failed, Sent } type = Type::Offered;
    PeerId peer{};
    BlobInfo info;
    std::uint64_t done = 0;        ///< bytes so far (Progress / Completed / Sent)
    std::vector<std::byte> data;   ///< Completed, when received into memory
    std::string error;             ///< Failed: why
    bool incoming = true;          ///< false: about a blob we send
};

class BlobTransfer {
public:
    using Source = std::function<std::size_t(std::uint64_t offset, std::span<std::byte> out)>; ///< fills `out`, returns bytes
    using Sink = std::function<bool(std::uint64_t offset, std::span<const std::byte> bytes)>;  ///< false: stop (disk full...)
    struct Options {
        std::size_t chunkBytes = 64 * 1024;
        std::size_t windowBytes = 1024 * 1024; ///< queued in the transport per transfer at most
        std::uint64_t maxIncomingBytes = 4ull << 30; ///< larger offers fail at once (accepting is the app's choice anyway)
    };
    BlobTransfer(INetTransport& transport, std::uint8_t channel);
    BlobTransfer(INetTransport& transport, std::uint8_t channel, Options options);

    /// Offer `size` bytes to `peer`; the hash is computed now by reading the source once. Returns the transfer id.
    std::uint64_t Offer(PeerId peer, std::string name, std::uint64_t size, Source source);
    std::uint64_t Offer(PeerId peer, std::string name, std::shared_ptr<const std::vector<std::byte>> data);
    /// Take an offered blob into memory (the Completed event carries it).
    void Accept(PeerId peer, std::uint64_t id);
    /// Take it into `sink`; `have` bytes are already there (resume), readable through `readHave` for the final hash.
    void Accept(PeerId peer, std::uint64_t id, Sink sink, std::uint64_t have = 0, Source readHave = {});
    void Decline(PeerId peer, std::uint64_t id, std::string why = "declined");
    void Cancel(PeerId peer, std::uint64_t id, std::string why = "cancelled");

    /// A Message on our channel (returns true when it was ours).
    bool OnMessage(const NetEvent& event);
    /// A peer left: its transfers fail.
    void OnDisconnected(PeerId peer);
    /// Sends the next chunks (within the window).
    void Update();
    std::vector<BlobEvent> TakeEvents();

private:
    struct Outgoing { BlobInfo info; Source source; std::uint64_t next = 0; bool started = false, ended = false; };
    struct Incoming { BlobInfo info; Sink sink; Source readHave; std::uint64_t have = 0, received = 0, nextProgress = 0; bool accepted = false, memory = false; std::vector<std::byte> bytes; };
    void Fail(PeerId peer, const BlobInfo& info, bool incoming, std::string why);

    INetTransport& m_transport;
    std::uint8_t m_channel;
    Options m_options;
    std::uint64_t m_nextId = 1;
    std::map<std::pair<std::uint32_t, std::uint64_t>, Outgoing> m_out; ///< (peer, id)
    std::map<std::pair<std::uint32_t, std::uint64_t>, Incoming> m_in;
    std::vector<BlobEvent> m_events;
    std::vector<std::byte> m_scratch;
};

} // namespace macro::net
