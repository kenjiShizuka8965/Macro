#include "macro/net/HttpClient.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include "macro/core/Strings.hpp"
#include "Resolver.hpp"
#include "tls/Tls.hpp"

#if defined(__wasi__) || defined(__EMSCRIPTEN__)
#define MACRO_HTTP_BROWSER 1
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
namespace {
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
void CloseSocket(SocketHandle s) { closesocket(s); }
void NonBlocking(SocketHandle s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
bool WouldBlock() { const int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY; }
void EnsureSockets() { static const bool once = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }(); (void)once; }
int PollWritable(SocketHandle s) { WSAPOLLFD p{s, POLLWRNORM, 0}; return WSAPoll(&p, 1, 0); }
constexpr int kNoSignal = 0;
} // namespace
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
namespace {
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
void CloseSocket(SocketHandle s) { close(s); }
void NonBlocking(SocketHandle s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EALREADY; }
void EnsureSockets() {}
int PollWritable(SocketHandle s) { pollfd p{s, POLLOUT, 0}; return poll(&p, 1, 0); }
#if defined(MSG_NOSIGNAL)
constexpr int kNoSignal = MSG_NOSIGNAL;
#else
constexpr int kNoSignal = 0;
#endif
} // namespace
#endif

namespace macro::net {

std::string_view HttpResponse::Header(std::string_view name) const {
    for (const auto& [k, v] : headers) { if (EqualsIgnoreCase(k, name)) { return v; } }
    return {};
}

bool ParseHttpUrl(std::string_view url, HttpUrl& out) {
    out = {};
    if (url.substr(0, 7) == "http://") { url.remove_prefix(7); }
    else if (url.substr(0, 8) == "https://") { url.remove_prefix(8), out.secure = true, out.port = 443; }
    else { return false; }
    const std::size_t slash = std::min(url.find('/'), url.find('?'));
    std::string_view authority = url.substr(0, slash);
    out.target = slash == std::string_view::npos ? "/" : std::string(url.substr(slash));
    if (!out.target.empty() && out.target[0] == '?') { out.target.insert(0, "/"); }
    if (const std::size_t hash = out.target.find('#'); hash != std::string::npos) { out.target.resize(hash); }
    if (const std::size_t at = authority.rfind('@'); at != std::string_view::npos) { authority.remove_prefix(at + 1); } // (no user info)
    std::size_t colon = authority.rfind(':');
    if (!authority.empty() && authority[0] == '[') { // [IPv6]:port
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) { return false; }
        out.host = std::string(authority.substr(1, close - 1));
        colon = close + 1 < authority.size() && authority[close + 1] == ':' ? close + 1 : std::string_view::npos;
    } else {
        out.host = std::string(authority.substr(0, colon));
    }
    if (colon != std::string_view::npos) {
        unsigned port = 0;
        for (char c : authority.substr(colon + 1)) { if (c < '0' || c > '9') { return false; } port = port * 10 + unsigned(c - '0'); if (port > 65535) { return false; } }
        if (port == 0) { return false; }
        out.port = std::uint16_t(port);
    }
    return !out.host.empty();
}

namespace {
double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/// A URL relative to `base` (Location headers): absolute, //host/..., /path or path.
std::string Resolve(const std::string& base, std::string_view location) {
    if (location.substr(0, 7) == "http://" || location.substr(0, 8) == "https://") { return std::string(location); }
    HttpUrl b;
    if (!ParseHttpUrl(base, b)) { return std::string(location); }
    const std::string origin = std::string(b.secure ? "https://" : "http://") + b.host + ((b.port == (b.secure ? 443 : 80)) ? "" : ":" + std::to_string(b.port));
    if (location.substr(0, 2) == "//") { return std::string(b.secure ? "https:" : "http:") + std::string(location); }
    if (!location.empty() && location[0] == '/') { return origin + std::string(location); }
    std::string dir = b.target.substr(0, b.target.find('?'));
    dir.resize(dir.rfind('/') + 1);
    return origin + dir + std::string(location);
}
} // namespace

#if defined(MACRO_HTTP_BROWSER)
// The browser build: fetch() does the work (apps/web/macro_web.js, imports "http_*"). The browser decompresses,
// follows redirects and applies CORS; bodies arrive whole (onBody gets them in one piece).
extern "C" {
__attribute__((import_module("macro"), import_name("http_start"))) int macro_http_start(const char* method, int methodLen, const char* url, int urlLen,
                                                                                     const char* headers, int headersLen, const void* body, int bodyLen, int timeoutMs);
__attribute__((import_module("macro"), import_name("http_state"))) int macro_http_state(int h); // 0 waiting, 1 done, 2 failed
__attribute__((import_module("macro"), import_name("http_status"))) int macro_http_status(int h);
__attribute__((import_module("macro"), import_name("http_meta"))) int macro_http_meta(int h, void* out, int capacity); // final URL \n headers (or the error)
__attribute__((import_module("macro"), import_name("http_body"))) int macro_http_body(int h, void* out, int capacity); // size when out is null
__attribute__((import_module("macro"), import_name("http_free"))) void macro_http_free(int h); // (aborts a request still running)
}
struct HttpClient::Impl {
    struct Request { std::uint32_t id; int handle; std::string url; std::function<void(std::span<const std::byte>)> onBody; };
    std::vector<Request> requests;
    std::uint32_t next = 1;
};
HttpClient::HttpClient() : m(std::make_unique<Impl>()) {}
HttpClient::~HttpClient() {
    for (const Impl::Request& r : m->requests) { macro_http_free(r.handle); }
}
std::uint32_t HttpClient::Send(HttpRequest request) {
    HttpUrl u;
    if (!ParseHttpUrl(request.url, u)) { return 0; }
    std::string headers = "User-Agent: " + userAgent + "\n"; // (browsers may ignore it)
    for (const auto& [k, v] : request.headers) { headers += k + ": " + v + "\n"; }
    const int h = macro_http_start(request.method.data(), int(request.method.size()), request.url.data(), int(request.url.size()), headers.data(), int(headers.size()),
                                   request.body.data(), int(request.body.size()), int(request.timeoutMs));
    if (h <= 0) { return 0; }
    m->requests.push_back({m->next, h, request.url, std::move(request.onBody)});
    return m->next++;
}
void HttpClient::Cancel(std::uint32_t id) {
    std::erase_if(m->requests, [id](const Impl::Request& r) { if (r.id == id) { macro_http_free(r.handle); } return r.id == id; });
}
void HttpClient::Poll(std::vector<HttpResponse>& out) {
    for (std::size_t i = 0; i < m->requests.size();) {
        Impl::Request& q = m->requests[i];
        const int state = macro_http_state(q.handle);
        if (state == 0) { ++i; continue; }
        HttpResponse r;
        r.id = q.id, r.url = q.url;
        std::string meta(std::size_t(std::max(0, macro_http_meta(q.handle, nullptr, 0))), '\0');
        macro_http_meta(q.handle, meta.data(), int(meta.size()));
        if (state == 2) {
            r.error = meta.empty() ? "fetch failed" : meta;
        } else {
            r.status = macro_http_status(q.handle);
            std::string_view rest = meta;
            const std::size_t nl = rest.find('\n');
            if (nl != std::string_view::npos && nl > 0) { r.url = std::string(rest.substr(0, nl)); }
            rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
            while (!rest.empty()) {
                const std::size_t end = std::min(rest.find('\n'), rest.size());
                const std::string_view line = rest.substr(0, end);
                if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
                    std::string_view v = line.substr(colon + 1);
                    while (!v.empty() && v.front() == ' ') { v.remove_prefix(1); }
                    r.headers.emplace_back(std::string(line.substr(0, colon)), std::string(v));
                }
                rest.remove_prefix(std::min(rest.size(), end + 1));
            }
            const int size = macro_http_body(q.handle, nullptr, 0);
            if (std::size_t(std::max(0, size)) > maxBodyBytes) {
                r.error = "too large", r.status = 0;
            } else {
                r.body.resize(std::size_t(std::max(0, size)));
                macro_http_body(q.handle, r.body.data(), size);
                if (q.onBody) { q.onBody(r.body), r.body.clear(); }
            }
        }
        macro_http_free(q.handle);
        out.push_back(std::move(r));
        m->requests.erase(m->requests.begin() + std::ptrdiff_t(i));
    }
}
void HttpClient::SetDecompressor(Decompressor) {} // (the browser decompresses)
void HttpClient::UseCodecs(const IMediaCodecs*) {}
std::size_t HttpClient::Pending() const { return m->requests.size(); }
std::size_t HttpClient::IdleConnections() const { return 0; }
#else

struct HttpClient::Impl {
    struct Conn {
        SocketHandle socket = kNoSocket;
        std::string key; ///< host:port
        bool connected = false;
        bool reused = false;
        double idleSince = 0;
        std::shared_ptr<tls::Session> tls; ///< https: the TLS session over this socket
        std::string cipherOut;             ///< https: encrypted bytes not yet sent
    };
    struct Request {
        std::uint32_t id = 0;
        HttpRequest req;
        HttpUrl url;
        std::string currentUrl;
        double deadline = 0;
        int redirects = 0;
        Conn conn;
        enum class State { Connect, Handshake, Send, Head, Body, Done } state = State::Connect;
        std::string out;      ///< request bytes not yet sent
        std::size_t sent = 0;
        std::string in;       ///< received, not yet parsed
        HttpResponse resp;
        enum class Framing { Length, Chunked, Close, None } framing = Framing::Close;
        std::uint64_t remaining = 0;   ///< Length: body bytes left; Chunked: bytes left in this chunk
        bool chunkTrailer = false;     ///< Chunked: reading the trailer after the last chunk
        bool keepAlive = true;
        std::unique_ptr<dns::Lookup> lookup; ///< the host name being looked up (Connect)
        bool gotBytes = false;
        bool retried = false;
    };
    std::map<std::uint32_t, Request> active;
    std::vector<Conn> idle;
    std::uint32_t next = 1;
    Decompressor decompress;
    HttpClient* self = nullptr;

    static void Drop(Conn& c) { if (c.socket != kNoSocket) { CloseSocket(c.socket); } c.socket = kNoSocket, c.connected = false, c.tls.reset(), c.cipherOut.clear(); }

    /// A non-blocking connect: 1 done, 0 still going, -1 failed. (macOS and Windows refuse send() on a socket that
    /// is still connecting, where Linux only says "would block".)
    static int ConnectDone(Conn& c) {
        if (c.connected) { return 1; }
        const int ready = PollWritable(c.socket);
        if (ready == 0) { return 0; }
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(c.socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
        if (ready < 0 || err != 0) { return -1; }
        c.connected = true;
        return 1;
    }
    /// Sends what is queued in cipherOut (https) - false on a socket error.
    static bool FlushCipher(Conn& c) {
        while (!c.cipherOut.empty()) {
            const auto n = send(c.socket, c.cipherOut.data(), int(c.cipherOut.size()), kNoSignal);
            if (n > 0) { c.cipherOut.erase(0, std::size_t(n)); continue; }
            return n < 0 && WouldBlock();
        }
        return true;
    }
    /// Reads what the socket has into `into`; `closed` when the peer closed it (or it failed).
    static void RawRecv(Conn& c, std::string& into, bool& closed) {
        char buffer[16384];
        for (;;) {
            const auto n = recv(c.socket, buffer, int(sizeof buffer), 0);
            if (n > 0) { into.append(buffer, std::size_t(n)); if (into.size() > (1u << 20)) { return; } continue; }
            if (n == 0 || !WouldBlock()) { closed = true; }
            return;
        }
    }

    /// 1: a connection is on its way (state set), 0: still looking the host up, -1: failed (resp.error).
    int Open(Request& r) {
        if (!r.lookup) {
            r.conn = {};
            r.conn.key = r.url.host + ":" + std::to_string(r.url.port);
            for (auto it = idle.begin(); it != idle.end(); ++it) { // a kept-alive connection to the same host
                if (it->key == r.conn.key) { r.conn = *it, r.conn.reused = true; idle.erase(it); r.state = Request::State::Send; return 1; }
            }
            r.lookup = std::make_unique<dns::Lookup>(r.url.host, r.url.port); // (a background lookup: the frame never waits)
        }
        const dns::Result found = r.lookup->Poll();
        if (!found.done) { return 0; }
        r.lookup.reset();
        if (!found.ok) { r.resp.error = found.error; return -1; }
        const SocketHandle s = socket(found.family, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoSocket) { r.resp.error = "no socket"; return -1; }
        NonBlocking(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
#if defined(SO_NOSIGPIPE)
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); // (macOS: no MSG_NOSIGNAL; a closed peer must not kill us)
#endif
        const int c = connect(s, reinterpret_cast<const sockaddr*>(found.address), socklen_t(found.length));
        if (c != 0 && !WouldBlock()) { CloseSocket(s); r.resp.error = "cannot connect to " + r.conn.key; return -1; }
        r.conn.socket = s;
        r.state = Request::State::Send; // (send() reports when the connect finished or failed)
        if (r.url.secure) {
            std::string error;
            tls::Options o;
            o.host = r.url.host, o.extraCaPem = self->extraCaPem;
            r.conn.tls = tls::Create(o, error);
            if (!r.conn.tls) { Drop(r.conn); r.resp.error = "https: " + error; return -1; }
            r.state = Request::State::Handshake;
        }
        return 1;
    }

    void Begin(Request& r) {
        r.out.clear(), r.sent = 0, r.in.clear(), r.gotBytes = false;
        r.resp.status = 0, r.resp.headers.clear(), r.resp.body.clear(), r.resp.url = r.currentUrl;
        r.out = r.req.method + " " + r.url.target + " HTTP/1.1\r\nHost: " + r.url.host + (r.url.port == (r.url.secure ? 443 : 80) ? "" : ":" + std::to_string(r.url.port)) + "\r\n";
        bool agent = false, accept = false;
        for (const auto& [k, v] : r.req.headers) {
            agent |= EqualsIgnoreCase(k, "user-agent"), accept |= EqualsIgnoreCase(k, "accept-encoding");
            r.out += k + ": " + v + "\r\n";
        }
        if (!agent) { r.out += "User-Agent: " + self->userAgent + "\r\n"; }
        if (!accept && decompress) { r.out += "Accept-Encoding: gzip, deflate\r\n"; }
        if (!r.req.body.empty() || r.req.method == "POST" || r.req.method == "PUT") { r.out += "Content-Length: " + std::to_string(r.req.body.size()) + "\r\n"; }
        r.out += "\r\n";
        r.out.append(reinterpret_cast<const char*>(r.req.body.data()), r.req.body.size());
    }

    /// Parses the status line + headers once they are all in `in`. False: not yet (or failed: error set).
    bool ParseHead(Request& r) {
        const std::size_t end = r.in.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (r.in.size() > 64 * 1024) { r.resp.error = "response head too large"; }
            return false;
        }
        const std::string_view head(r.in.data(), end);
        const std::size_t lineEnd = head.find("\r\n");
        const std::string_view status = head.substr(0, lineEnd);
        if (status.substr(0, 5) != "HTTP/" || status.size() < 12) { r.resp.error = "not an HTTP response"; return false; }
        r.resp.status = std::atoi(std::string(status.substr(9, 3)).c_str());
        const bool http10 = status.substr(5, 3) == "1.0";
        for (std::size_t pos = lineEnd; pos != std::string_view::npos && pos < head.size();) {
            pos += 2;
            const std::size_t next = head.find("\r\n", pos), colon = head.find(':', pos);
            const std::string_view line = head.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
            if (colon != std::string_view::npos && colon - pos < line.size()) {
                std::string key = AsciiLower(std::string(line.substr(0, colon - pos)));
                r.resp.headers.push_back({std::move(key), std::string(TrimAscii(line.substr(colon - pos + 1)))});
            }
            pos = next;
        }
        r.in.erase(0, end + 4);
        const std::string_view te = r.resp.Header("transfer-encoding"), cl = r.resp.Header("content-length"), connection = r.resp.Header("connection");
        r.keepAlive = http10 ? EqualsIgnoreCase(connection, "keep-alive") : !EqualsIgnoreCase(connection, "close");
        if (r.req.method == "HEAD" || r.resp.status == 204 || r.resp.status == 304 || (r.resp.status >= 100 && r.resp.status < 200)) {
            r.framing = Request::Framing::None;
        } else if (te.find("chunked") != std::string_view::npos) {
            r.framing = Request::Framing::Chunked, r.remaining = 0, r.chunkTrailer = false;
        } else if (!cl.empty()) {
            r.framing = Request::Framing::Length, r.remaining = std::strtoull(std::string(cl).c_str(), nullptr, 10);
            if (r.remaining > self->maxBodyBytes) { r.resp.error = "too large"; return false; }
        } else {
            r.framing = Request::Framing::Close, r.keepAlive = false;
        }
        return true;
    }

    void Append(Request& r, const char* data, std::size_t n) {
        if (n == 0) { return; }
        if (r.req.onBody && !Encoded(r)) { r.req.onBody({reinterpret_cast<const std::byte*>(data), n}); return; }
        if (r.resp.body.size() + n > self->maxBodyBytes) { r.resp.error = "too large"; return; }
        r.resp.body.insert(r.resp.body.end(), reinterpret_cast<const std::byte*>(data), reinterpret_cast<const std::byte*>(data) + n);
    }
    bool Encoded(const Request& r) const {
        const std::string_view ce = r.resp.Header("content-encoding");
        return decompress && (EqualsIgnoreCase(ce, "gzip") || EqualsIgnoreCase(ce, "deflate"));
    }

    /// Consumes body bytes from `in`; true when the body is complete.
    bool ParseBody(Request& r, bool closed) {
        switch (r.framing) {
            case Request::Framing::None: return true;
            case Request::Framing::Close:
                Append(r, r.in.data(), r.in.size()), r.in.clear();
                return closed;
            case Request::Framing::Length: {
                const std::size_t n = std::size_t(std::min<std::uint64_t>(r.remaining, r.in.size()));
                Append(r, r.in.data(), n), r.in.erase(0, n), r.remaining -= n;
                return r.remaining == 0;
            }
            case Request::Framing::Chunked:
                for (;;) {
                    if (r.chunkTrailer) { // trailer lines until an empty one
                        const std::size_t eol = r.in.find("\r\n");
                        if (eol == std::string::npos) { return false; }
                        r.in.erase(0, eol + 2);
                        if (eol == 0) { return true; }
                        continue;
                    }
                    if (r.remaining > 0) {
                        const std::size_t n = std::size_t(std::min<std::uint64_t>(r.remaining, r.in.size()));
                        Append(r, r.in.data(), n), r.in.erase(0, n), r.remaining -= n;
                        if (r.remaining > 0) { return false; }
                        r.remaining = ~std::uint64_t(0); // (the CRLF after the chunk comes next)
                    }
                    if (r.remaining == ~std::uint64_t(0)) {
                        if (r.in.size() < 2) { return false; }
                        if (r.in[0] != '\r' || r.in[1] != '\n') { r.resp.error = "bad chunk"; return false; }
                        r.in.erase(0, 2), r.remaining = 0;
                    }
                    const std::size_t eol = r.in.find("\r\n");
                    if (eol == std::string::npos) { if (r.in.size() > 1024) { r.resp.error = "bad chunk"; } return false; }
                    char* end = nullptr;
                    const std::uint64_t size = std::strtoull(r.in.c_str(), &end, 16);
                    if (end == r.in.c_str() || size > self->maxBodyBytes) { r.resp.error = "bad chunk"; return false; }
                    r.in.erase(0, eol + 2);
                    if (size == 0) { r.chunkTrailer = true; continue; }
                    r.remaining = size;
                }
        }
        return false;
    }

    /// One step of a request. True when it finished (resp.error set if it failed).
    bool Step(Request& r) {
        if (NowMs() > r.deadline) { r.resp.error = "timed out"; return true; }
        if (r.state == Request::State::Connect) {
            const int opened = Open(r);
            if (opened < 0) { return true; }
            if (opened == 0) { return false; }
            Begin(r);
        }
        bool closed = false;
        if (r.state == Request::State::Handshake || r.state == Request::State::Send) {
            const int c = ConnectDone(r.conn);
            if (c == 0) { return false; }
            if (c < 0) { return Retry(r, "cannot connect to " + r.conn.key); }
        }
        if (r.state == Request::State::Handshake) { // https: TLS first (our socket, the OS library's crypto)
            if (!FlushCipher(r.conn)) { return Retry(r, "cannot connect to " + r.conn.key); }
            std::string cipher;
            RawRecv(r.conn, cipher, closed);
            r.conn.tls->PutCipher(std::as_bytes(std::span(cipher)));
            const tls::Session::Progress p = r.conn.tls->Handshake();
            r.conn.tls->TakeCipher(r.conn.cipherOut);
            if (!FlushCipher(r.conn)) { return Retry(r, "cannot connect to " + r.conn.key); }
            if (p == tls::Session::Progress::Failed) { r.resp.error = "https: " + r.conn.tls->Error(); return true; }
            if (p == tls::Session::Progress::Working) { return closed ? Retry(r, "connection closed during the TLS handshake") : false; }
            r.state = Request::State::Send;
        }
        if (r.state == Request::State::Send) {
            if (r.conn.tls) {
                if (r.sent == 0 && !r.out.empty()) {
                    if (!r.conn.tls->Write(std::as_bytes(std::span(r.out)))) { return Retry(r, "https: " + r.conn.tls->Error()); }
                    r.conn.tls->TakeCipher(r.conn.cipherOut), r.sent = r.out.size();
                }
                if (!FlushCipher(r.conn)) { return Retry(r, "cannot send to " + r.conn.key); }
                if (!r.conn.cipherOut.empty()) { return false; }
            } else {
                while (r.sent < r.out.size()) {
                    const auto n = send(r.conn.socket, r.out.data() + r.sent, int(r.out.size() - r.sent), kNoSignal);
                    if (n > 0) { r.sent += std::size_t(n); continue; }
                    if (n < 0 && WouldBlock()) { return false; }
                    return Retry(r, "cannot send to " + r.conn.key);
                }
            }
            r.state = Request::State::Head;
        }
        const std::size_t before = r.in.size();
        if (r.conn.tls) {
            std::string cipher;
            RawRecv(r.conn, cipher, closed);
            r.conn.tls->PutCipher(std::as_bytes(std::span(cipher)));
            if (!r.conn.tls->Read(r.in)) { closed = true; }
            r.conn.tls->TakeCipher(r.conn.cipherOut); // (TLS 1.3 may answer: key updates, tickets)
            FlushCipher(r.conn);
        } else {
            RawRecv(r.conn, r.in, closed);
        }
        r.gotBytes |= r.in.size() > before;
        if (r.state == Request::State::Head) {
            if (!ParseHead(r)) {
                if (!r.resp.error.empty()) { return true; }
                if (closed) { return Retry(r, r.gotBytes || r.conn.reused ? "connection closed before a response" : "cannot connect to " + r.conn.key); }
                return false;
            }
            r.state = Request::State::Body;
        }
        const bool complete = ParseBody(r, closed);
        if (!r.resp.error.empty()) { return true; }
        if (!complete) {
            if (closed) { r.resp.error = "connection closed in the middle of the body"; return true; }
            return false;
        }
        // finished: keep the connection for the next request to this host, or close it
        if (r.keepAlive && !closed && r.in.empty()) { r.conn.idleSince = NowMs(), r.conn.reused = false; idle.push_back(r.conn); }
        else { Drop(r.conn); }
        r.conn.socket = kNoSocket;
        if (r.resp.status >= 300 && r.resp.status < 400 && r.resp.status != 304 && !r.resp.Header("location").empty() && r.redirects < r.req.maxRedirects) {
            const std::string to = Resolve(r.currentUrl, r.resp.Header("location"));
            HttpUrl u;
            if (ParseHttpUrl(to, u)) {
                ++r.redirects, r.currentUrl = to, r.url = u, r.retried = false;
                if (r.resp.status == 303 || ((r.resp.status == 301 || r.resp.status == 302) && r.req.method == "POST")) { r.req.method = "GET", r.req.body.clear(); }
                r.state = Request::State::Connect;
                return Step(r);
            }
        }
        if (Encoded(r)) {
            std::vector<std::byte> plain;
            if (!decompress(r.resp.Header("content-encoding"), r.resp.body, plain)) { r.resp.error = "cannot decompress the body"; return true; }
            r.resp.body = std::move(plain);
            if (r.req.onBody) { r.req.onBody(r.resp.body), r.resp.body.clear(); }
        }
        return true;
    }

    /// A kept-alive connection the server had closed: try once more on a fresh one.
    bool Retry(Request& r, std::string why) {
        const bool canRetry = r.conn.reused && !r.gotBytes && !r.retried;
        Drop(r.conn);
        if (!canRetry) { r.resp.error = std::move(why); return true; }
        r.retried = true, r.state = Request::State::Connect;
        return Step(r);
    }
};

HttpClient::HttpClient() : m(std::make_unique<Impl>()) { m->self = this; EnsureSockets(); }
HttpClient::~HttpClient() {
    for (auto& [id, r] : m->active) { Impl::Drop(r.conn); }
    for (auto& c : m->idle) { Impl::Drop(c); }
}

std::uint32_t HttpClient::Send(HttpRequest request) {
    HttpUrl u;
    if (!ParseHttpUrl(request.url, u)) { return 0; }
    const std::uint32_t id = m->next++;
    Impl::Request& r = m->active[id];
    r.id = id, r.url = u, r.currentUrl = request.url, r.deadline = NowMs() + request.timeoutMs, r.req = std::move(request);
    r.resp.id = id;
    return id;
}

void HttpClient::Cancel(std::uint32_t id) {
    const auto it = m->active.find(id);
    if (it == m->active.end()) { return; }
    Impl::Drop(it->second.conn);
    m->active.erase(it);
}

void HttpClient::Poll(std::vector<HttpResponse>& out) {
    for (auto it = m->active.begin(); it != m->active.end();) {
        Impl::Request& r = it->second;
        const bool done = r.state == Impl::Request::State::Done || m->Step(r);
        if (!done) { ++it; continue; }
        if (!r.resp.error.empty()) { Impl::Drop(r.conn); }
        r.resp.id = it->first, r.resp.url = r.currentUrl;
        out.push_back(std::move(r.resp));
        it = m->active.erase(it);
    }
    // idle connections: closed after 30 s, or when the server closed them (a readable socket with no request)
    const double now = NowMs();
    for (auto it = m->idle.begin(); it != m->idle.end();) {
        char probe;
        const auto n = recv(it->socket, &probe, 1, MSG_PEEK);
        const bool dead = n == 0 || (n < 0 && !WouldBlock()) || (n > 0 && !it->tls); // (TLS may send tickets while idle)
        if (dead || now - it->idleSince > 30000) { Impl::Drop(*it), it = m->idle.erase(it); }
        else { ++it; }
    }
}

void HttpClient::SetDecompressor(Decompressor d) { m->decompress = std::move(d); }
void HttpClient::UseCodecs(const IMediaCodecs* codecs) {
    if (!codecs) { m->decompress = nullptr; return; }
    m->decompress = [this, codecs](std::string_view encoding, std::span<const std::byte> in, std::vector<std::byte>& out) {
        auto r = codecs->Decompress(in, EqualsIgnoreCase(encoding, "deflate") ? "zlib" : "gzip", maxBodyBytes);
        if (!r && EqualsIgnoreCase(encoding, "deflate")) { r = codecs->Decompress(in, "deflate", maxBodyBytes); } // (raw, from old servers)
        if (!r) { return false; }
        out.assign(r->begin(), r->end());
        return true;
    };
}
std::size_t HttpClient::Pending() const { return m->active.size(); }
std::size_t HttpClient::IdleConnections() const { return m->idle.size(); }
#endif
std::string HttpClient::TlsLibrary() { return tls::Library(); }

} // namespace macro::net
