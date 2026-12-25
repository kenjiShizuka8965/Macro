#pragma once
// HTTP/1.1 client: non-blocking, polled once a frame like the transports (no threads, no callbacks inside the
// network code). Keep-alive connections are reused per host, responses may be chunked or gzip'd (through a
// decompressor the caller provides, e.g. IMediaCodecs::Decompress), redirects are followed.
//
//   net::HttpClient http;
//   const auto id = http.Send({.url = "http://example.com/emotes.json"});
//   ... every frame:  responses.clear(); http.Poll(responses);   // finished requests (or failed ones: .error)
//
// https:// uses the operating system's TLS library over our sockets: OpenSSL 3 loaded at run time on Linux (SChannel
// on Windows and Secure Transport on macOS are planned; there https fails with an error for now). In a browser the
// page's fetch() is the planned backend.
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "macro/core/NonCopyable.hpp"

namespace macro { class IMediaCodecs; }

namespace macro::net {

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
    std::string method = "GET";
    std::string url;          ///< http://host[:port]/path?query
    HttpHeaders headers;      ///< extra request headers (Host, Content-Length, Connection are added)
    std::vector<std::byte> body;
    double timeoutMs = 30000; ///< whole request, redirects included
    int maxRedirects = 5;
    /// Optional: called from Poll with each piece of the body as it arrives (the response's body then stays empty).
    std::function<void(std::span<const std::byte>)> onBody;
};

struct HttpResponse {
    std::uint32_t id = 0;
    int status = 0;          ///< 0 when it failed before a response (see error)
    HttpHeaders headers;     ///< names lower-case
    std::vector<std::byte> body;
    std::string url;         ///< the final URL after redirects
    std::string error;       ///< empty on success (any status counts as success: check status)
    /// The value of a header (names compare case-insensitively), or empty.
    std::string_view Header(std::string_view name) const;
    std::string_view Text() const { return {reinterpret_cast<const char*>(body.data()), body.size()}; }
};

/// The parts of an http(s) URL. False if it is not one.
struct HttpUrl {
    bool secure = false;
    std::string host;
    std::uint16_t port = 80;
    std::string target = "/"; ///< path + query
};
bool ParseHttpUrl(std::string_view url, HttpUrl& out);

class HttpClient : public NonCopyable {
public:
    HttpClient();
    ~HttpClient();
    /// Starts a request; its result comes from Poll with the same id. 0 if the URL cannot be used.
    std::uint32_t Send(HttpRequest request);
    void Cancel(std::uint32_t id);
    /// Moves sockets along (connect, send, receive) and appends the requests that finished.
    void Poll(std::vector<HttpResponse>& out);
    /// gzip / deflate bodies (Content-Encoding, passed as `encoding`) are inflated with this; without one, they are
    /// not asked for.
    using Decompressor = std::function<bool(std::string_view encoding, std::span<const std::byte> in, std::vector<std::byte>& out)>;
    void SetDecompressor(Decompressor d);
    /// The usual decompressor: the media codecs' gzip / zlib inflater (HTTP "deflate" is zlib, sometimes raw), capped
    /// at maxBodyBytes. `codecs` must outlive the client; nullptr = no compression asked for.
    void UseCodecs(const IMediaCodecs* codecs);
    std::size_t Pending() const;
    std::size_t IdleConnections() const; ///< kept-alive sockets waiting for the next request to the same host
    std::string userAgent = "MacroEngine";
    std::size_t maxBodyBytes = 64u << 20; ///< larger responses fail ("too large")
    std::string extraCaPem; ///< https: also trust these PEM certificates (a private server, tests); the system's always
    /// The TLS library https uses here ("OpenSSL 3.0.13 ..."), empty when there is none.
    static std::string TlsLibrary();
private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace macro::net
