#pragma once
// TLS through the operating system's library, over our own sockets (memory in, memory out: the TLS code never
// touches a socket). Backends: OpenSSL 3 loaded at run time (Linux, BSD), SChannel (Windows, planned),
// Secure Transport (macOS, planned). Internal to the net module: HttpClient (https://) and, later, wss://.
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace macro::net::tls {

class Session {
public:
    virtual ~Session() = default;
    enum class Progress { Working, Done, Failed };
    /// Drives the handshake; call again after feeding received bytes. Done once the connection is secure.
    virtual Progress Handshake() = 0;
    /// Ciphertext that arrived from the socket.
    virtual void PutCipher(std::span<const std::byte> bytes) = 0;
    /// Ciphertext to send (appended to `out`).
    virtual void TakeCipher(std::string& out) = 0;
    /// Plaintext to encrypt (after the handshake). False on failure.
    virtual bool Write(std::span<const std::byte> plain) = 0;
    /// Decrypted plaintext appended to `out`; false when the peer closed the TLS session or it failed.
    virtual bool Read(std::string& out) = 0;
    virtual std::string Error() const = 0;
};

struct Options {
    std::string_view host;      ///< server name: SNI + certificate check
    std::string_view extraCaPem; ///< also trust these certificates (tests, private servers); the system store always
    bool server = false;        ///< (tests / our relay) act as the server with certPem + keyPem
    std::string_view certPem, keyPem;
};

/// A new client (or server) session, or null with `error` set when this system has no usable TLS library.
std::unique_ptr<Session> Create(const Options& options, std::string& error);
/// Whether Create can make server sessions here (OpenSSL only, for now).
bool ServerSupported();
/// Which library Create uses here ("OpenSSL 3.0.13", ...), or empty when none was found.
std::string Library();

} // namespace macro::net::tls
