// Port mapping: ask the home router to forward a public UDP port to us, so players behind it are reachable directly
// (no hole punching, no relay). Tries, in order: PCP (RFC 6887) and NAT-PMP (RFC 6886) - UDP to the default gateway's
// port 5351 - then UPnP IGD (SSDP discovery, then SOAP AddPortMapping over HTTP). Runs on its own thread (routers
// can take seconds to answer), renews at half the lease and removes the mapping when stopped. Native only.
//
//   PortMapper map;
//   map.Start(transport.LocalPort());
//   ... later: if (map.State() == PortMapper::Status::Mapped) invite.addresses.push_back(map.External());
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include "macro/net/Datagram.hpp"

namespace macro::net {

struct PortMapperOptions {
    std::uint32_t leaseSeconds = 3600;
    std::string description = "MacroEngine";
    /// Tests / unusual networks: the gateway to ask (PCP / NAT-PMP, "a.b.c.d") instead of the default route's, its
    /// port, and a UPnP device description URL instead of SSDP discovery. Empty / 0: discover.
    std::string gateway;
    std::uint16_t gatewayPort = 5351;
    std::string upnpDescription;
    bool pcp = true, natPmp = true, upnp = true;
    int timeoutMs = 2500; ///< per protocol attempt
};

class PortMapper {
public:
    enum class Status : std::uint8_t { Idle, Trying, Mapped, Failed };
    using Options = PortMapperOptions;
    PortMapper();
    ~PortMapper(); ///< removes the mapping (best effort) and joins the thread
    PortMapper(const PortMapper&) = delete;
    PortMapper& operator=(const PortMapper&) = delete;

    /// Starts mapping UDP `internalPort` (asks for the same external port; the router may give another).
    void Start(std::uint16_t internalPort, Options options = {});
    void Stop();
    Status State() const noexcept { return m_status.load(); }
    /// The public address now (port included); valid once Mapped.
    NetAddress External() const;
    /// "pcp", "nat-pmp", "upnp" or "" - and why it failed ("no gateway answered", ...).
    std::string Protocol() const;
    std::string Error() const;

    /// The default IPv4 gateway (Linux / macOS / Windows), "" if unknown.
    static std::string DefaultGateway();

private:
    struct Impl;
    std::unique_ptr<Impl> m;
    std::atomic<Status> m_status{Status::Idle};
};

} // namespace macro::net
