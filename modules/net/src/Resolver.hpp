#pragma once
// Host names to addresses without blocking the frame: getaddrinfo can take seconds (a slow or missing DNS server),
// so lookups run on one background thread, started on the first name that is not a literal address. Internal to the
// net module (HttpClient, the WebSocket client, PeerTransport::Connect).
#include <cstdint>
#include <memory>
#include <string>

namespace macro::net::dns {

struct Result {
    bool done = false;  ///< false: still looking
    bool ok = false;    ///< done and found
    int family = 0;     ///< AF_INET / AF_INET6
    unsigned char address[128] = {}; ///< sockaddr_storage bytes (port filled in)
    int length = 0;     ///< its size for connect()
    std::string error;
};

class Lookup {
public:
    /// Starts looking up `host`:`port` (TCP). Literal IPv4 / IPv6 addresses resolve at once.
    Lookup(const std::string& host, std::uint16_t port);
    ~Lookup();
    Lookup(const Lookup&) = delete;
    Lookup& operator=(const Lookup&) = delete;
    /// The answer so far (cheap; poll it once a frame).
    Result Poll() const;
    struct Shared; ///< (the worker thread holds it too: a Lookup dropped mid-query is fine)
private:
    std::shared_ptr<Shared> m; ///< (shared with the worker: a Lookup dropped mid-query is fine)
};

/// A found address as 16 bytes (IPv4 as ::ffff:a.b.c.d, the NetAddress form). False when not found.
bool AddressBytes(const Result& r, std::uint8_t ip16[16]);

} // namespace macro::net::dns
