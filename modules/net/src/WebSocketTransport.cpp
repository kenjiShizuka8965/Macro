#include "macro/net/WebSocketTransport.hpp"
#include "Resolver.hpp"
#include "tls/Tls.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <random>
#include <thread>

#if defined(__wasi__) || defined(__EMSCRIPTEN__)
#define MACRO_WS_BROWSER 1
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using SocketHandle = SOCKET;
static constexpr SocketHandle kNoSocket = INVALID_SOCKET;
static int LastError() { return WSAGetLastError(); }
static bool WouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY; }
static void CloseSocket(SocketHandle s) { closesocket(s); }
static void NonBlocking(SocketHandle s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
static int PollSockets(pollfd* fds, std::size_t n) { return WSAPoll(fds, ULONG(n), 0); }
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
static constexpr SocketHandle kNoSocket = -1;
static int LastError() { return errno; }
static bool WouldBlock(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS; }
static void CloseSocket(SocketHandle s) { close(s); }
static void NonBlocking(SocketHandle s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
static int PollSockets(pollfd* fds, std::size_t n) { return poll(fds, nfds_t(n), 0); }
#endif

namespace macro::net {

namespace {
// Messages with these channel bytes are the transport's own round-trip pings (never an app channel).
constexpr std::uint8_t kPing = 0xFF, kPong = 0xFE;
double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
/// A ping / pong message arrived on a connection: answers pings, folds pongs into the RTT. True when handled.
template <class Reply>
bool HandlePing(std::uint8_t channel, std::span<const std::byte> body, TransportStats& stats, Reply reply) {
    if (channel == kPing) { reply(kPong, body); return true; }
    if (channel != kPong) { return false; }
    if (body.size() == sizeof(double)) {
        double sent;
        std::memcpy(&sent, body.data(), sizeof sent);
        const float rtt = float(std::max(0.1, NowMs() - sent));
        stats.roundTripMs = stats.roundTripMs > 0 ? stats.roundTripMs * 0.8f + rtt * 0.2f : rtt;
    }
    return true;
}
} // namespace

#if defined(MACRO_WS_BROWSER)
// ---------------------------------------------------------------------------------------------- browser
extern "C" {
__attribute__((import_module("macro"), import_name("ws_open"))) int macro_ws_open(const char* url, int length);
__attribute__((import_module("macro"), import_name("ws_state"))) int macro_ws_state(int socket);
__attribute__((import_module("macro"), import_name("ws_send"))) int macro_ws_send(int socket, const void* data, int length);
__attribute__((import_module("macro"), import_name("ws_buffered"))) int macro_ws_buffered(int socket);
__attribute__((import_module("macro"), import_name("ws_peek"))) int macro_ws_peek(int socket);
__attribute__((import_module("macro"), import_name("ws_recv"))) int macro_ws_recv(int socket, void* data, int capacity);
__attribute__((import_module("macro"), import_name("ws_close"))) void macro_ws_close(int socket);
}

struct WebSocketTransport::Impl {
    struct Conn { int socket = 0; std::string url; bool open = false; double lastPing = -1e9; TransportStats stats; };
    std::map<std::uint32_t, Conn> conns;
    std::uint32_t nextId = 1;
    std::uint32_t maxMessage = 64 * 1024;
    std::vector<std::byte> buffer;
    NetPayloadArena rx; ///< payloads handed out by the last Poll
};

WebSocketTransport::WebSocketTransport() : m(std::make_unique<Impl>()) {}
WebSocketTransport::~WebSocketTransport() { for (auto& [id, c] : m->conns) { macro_ws_close(c.socket); } }
bool WebSocketTransport::Listen(std::uint16_t, const TransportDesc&) { return false; }
std::uint16_t WebSocketTransport::LocalPort() const { return 0; }

PeerId WebSocketTransport::Connect(const std::string& address, const TransportDesc& desc) {
    m->maxMessage = desc.maxMessageBytes;
    Impl::Conn c;
    c.url = address, c.socket = macro_ws_open(address.data(), int(address.size()));
    const std::uint32_t id = m->nextId++;
    m->conns[id] = c;
    return PeerId{id};
}

void WebSocketTransport::Disconnect(PeerId peer) {
    const auto it = m->conns.find(peer.value);
    if (it == m->conns.end()) { return; }
    macro_ws_close(it->second.socket);
    m->conns.erase(it);
}

bool WebSocketTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    const auto it = m->conns.find(peer.value);
    if (it == m->conns.end() || !it->second.open || bytes.size() > m->maxMessage) { return false; }
    m->buffer.resize(bytes.size() + 1);
    m->buffer[0] = std::byte(channel);
    std::memcpy(m->buffer.data() + 1, bytes.data(), bytes.size());
    it->second.stats.bytesSent += m->buffer.size();
    return macro_ws_send(it->second.socket, m->buffer.data(), int(m->buffer.size())) != 0;
}

void WebSocketTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    for (auto& [id, c] : m->conns) { Send(PeerId{id}, channel, bytes); }
}

void WebSocketTransport::Poll(std::vector<NetEvent>& out) {
    m->rx.Reset();
    for (auto it = m->conns.begin(); it != m->conns.end();) {
        Impl::Conn& c = it->second;
        const int state = macro_ws_state(c.socket);
        if (state == 1 && !c.open) { c.open = true, out.push_back({NetEvent::Type::Connected, PeerId{it->first}}); }
        for (int size; (size = macro_ws_peek(c.socket)) >= 0;) {
            m->buffer.resize(std::size_t(std::max(size, 1)));
            const int n = macro_ws_recv(c.socket, m->buffer.data(), int(m->buffer.size()));
            if (n < 1) { continue; }
            c.stats.bytesReceived += std::uint64_t(n);
            const std::span<const std::byte> body(m->buffer.data() + 1, std::size_t(n - 1));
            const int socket = c.socket;
            if (HandlePing(std::uint8_t(m->buffer[0]), body, c.stats, [socket](std::uint8_t ch, std::span<const std::byte> b) {
                    std::vector<std::byte> msg(b.size() + 1);
                    msg[0] = std::byte(ch);
                    std::memcpy(msg.data() + 1, b.data(), b.size());
                    macro_ws_send(socket, msg.data(), int(msg.size()));
                })) { continue; }
            NetEvent e{NetEvent::Type::Message, PeerId{it->first}, std::uint8_t(m->buffer[0])};
            e.payload = m->rx.Copy(body);
            out.push_back(std::move(e));
        }
        if (state == 2) {
            out.push_back({NetEvent::Type::Disconnected, PeerId{it->first}, 0, {}, c.open ? "closed" : "could not connect to " + c.url});
            macro_ws_close(c.socket);
            it = m->conns.erase(it);
            continue;
        }
        if (c.open && NowMs() - c.lastPing > 1000) {
            std::byte msg[1 + sizeof(double)];
            const double now = NowMs();
            msg[0] = std::byte(kPing);
            std::memcpy(msg + 1, &now, sizeof now);
            macro_ws_send(c.socket, msg, int(sizeof msg));
            c.lastPing = now;
        }
        c.stats.queuedBytes = std::uint32_t(macro_ws_buffered(c.socket));
        ++it;
    }
}

TransportStats WebSocketTransport::Stats(PeerId peer) const {
    const auto it = m->conns.find(peer.value);
    return it == m->conns.end() ? TransportStats{} : it->second.stats;
}
std::string WebSocketTransport::PeerAddress(PeerId) const { return {}; }
void WebSocketTransport::WaitHandles(std::vector<std::intptr_t>&) const {}
bool WaitReadable(std::span<const std::intptr_t>, int) { return false; } // (a page never blocks)

#else
// ---------------------------------------------------------------------------------------------- native
namespace {

/// SHA-1 (FIPS 180-4), only for the handshake's Sec-WebSocket-Accept (not for security).
std::array<std::uint8_t, 20> Sha1(std::string_view text) {
    std::uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string msg(text);
    const std::uint64_t bits = std::uint64_t(msg.size()) * 8;
    msg.push_back(char(0x80));
    while (msg.size() % 64 != 56) { msg.push_back(0); }
    for (int i = 7; i >= 0; --i) { msg.push_back(char(bits >> (8 * i))); }
    auto rol = [](std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(msg.data() + off + std::size_t(i) * 4);
            w[i] = std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
        }
        for (int i = 16; i < 80; ++i) { w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1); }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            const std::uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    std::array<std::uint8_t, 20> out{};
    for (int i = 0; i < 20; ++i) { out[std::size_t(i)] = std::uint8_t(h[i / 4] >> (24 - 8 * (i % 4))); }
    return out;
}

std::string Base64(const std::uint8_t* data, std::size_t size) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t v = std::uint32_t(data[i]) << 16 | (i + 1 < size ? std::uint32_t(data[i + 1]) << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
        out += k[v >> 18 & 63], out += k[v >> 12 & 63];
        out += i + 1 < size ? k[v >> 6 & 63] : '=';
        out += i + 2 < size ? k[v & 63] : '=';
    }
    return out;
}

std::string AcceptKey(std::string_view key) {
    const auto digest = Sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return Base64(digest.data(), digest.size());
}

std::string Header(std::string_view request, std::string_view name) {
    for (std::size_t pos = 0; (pos = request.find("\r\n", pos)) != std::string_view::npos;) {
        pos += 2;
        const std::size_t colon = request.find(':', pos), end = request.find("\r\n", pos);
        if (colon == std::string_view::npos || end == std::string_view::npos || colon > end) { continue; }
        std::string key(request.substr(pos, colon - pos));
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        if (key == name) {
            std::string_view v = request.substr(colon + 1, end - colon - 1);
            while (!v.empty() && v.front() == ' ') { v.remove_prefix(1); }
            return std::string(v);
        }
    }
    return {};
}

void EnsureSockets() {
#if defined(_WIN32)
    static const bool once = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }();
    (void)once;
#endif
}

} // namespace

struct WebSocketTransport::Impl {
    NetPayloadArena rx;             ///< payloads handed out by the last Poll
    std::vector<std::byte> frameBytes; ///< one unmasked frame (reused)
    enum class State { Connecting, Handshake, Open, Closed };
    struct Conn {
        SocketHandle socket = kNoSocket;
        bool client = false;        ///< we dialled (our frames are masked; we wait for "101")
        bool announced = false;     ///< Connected was reported (so Disconnected is too)
        State state = State::Connecting;
        std::string in, out;        ///< bytes received but not parsed; bytes not yet sent
        std::string host, path, key, address, reason;
        std::vector<std::byte> fragments; ///< a fragmented message so far
        std::uint8_t firstOpcode = 0;     ///< raw mode: text (1) or binary (2), from the message's first frame
        double lastPing = -1e9;
        TransportStats stats;
        std::unique_ptr<dns::Lookup> lookup; ///< a client still looking its server's name up (no socket yet)
        std::unique_ptr<tls::Session> tls; ///< wss://: TLS over the socket (`in` / `out` stay plaintext)
        bool tlsReady = false;
        std::string cipherOut;             ///< wss://: encrypted bytes not yet sent
    };
    SocketHandle listener = kNoSocket;
    std::uint16_t port = 0;
    std::map<std::uint32_t, Conn> conns;
    std::uint32_t nextId = 1;
    std::uint32_t maxMessage = 64 * 1024;
    bool raw = false; ///< plain RFC 6455 messages (WebSocketTransport::raw)
    std::mt19937 rng{std::random_device{}()};

    void Frame(Conn& c, std::uint8_t opcode, const std::byte* data, std::size_t size, std::uint8_t channelPrefix, bool prefixed) {
        const std::size_t total = size + (prefixed ? 1 : 0);
        std::string f;
        f += char(0x80 | opcode);
        const char maskBit = c.client ? char(0x80) : 0;
        if (total < 126) { f += char(maskBit | char(total)); }
        else if (total < 65536) { f += char(maskBit | 126), f += char(total >> 8), f += char(total & 255); }
        else { f += char(maskBit | 127); for (int i = 7; i >= 0; --i) { f += char(std::uint64_t(total) >> (8 * i)); } }
        std::uint8_t mask[4] = {0, 0, 0, 0};
        if (c.client) { const std::uint32_t r = rng(); std::memcpy(mask, &r, 4); f.append(reinterpret_cast<char*>(mask), 4); }
        const std::size_t start = f.size();
        if (prefixed) { f += char(channelPrefix); }
        f.append(reinterpret_cast<const char*>(data), size);
        if (c.client) { for (std::size_t i = start; i < f.size(); ++i) { f[i] = char(std::uint8_t(f[i]) ^ mask[(i - start) % 4]); } }
        c.out += f;
        c.stats.bytesSent += f.size();
    }
    void Close(Conn& c, std::string why) {
        if (c.state == State::Closed) { return; }
        c.state = State::Closed, c.reason = std::move(why);
    }
    /// Parses whole frames out of c.in; messages to `out`.
    void Parse(std::uint32_t id, Conn& c, std::vector<NetEvent>& out) {
        for (;;) {
            if (c.in.size() < 2) { return; }
            const auto* p = reinterpret_cast<const std::uint8_t*>(c.in.data());
            const bool fin = p[0] & 0x80, masked = p[1] & 0x80;
            const std::uint8_t opcode = p[0] & 15;
            std::uint64_t len = p[1] & 127;
            std::size_t head = 2;
            if (len == 126) { if (c.in.size() < 4) { return; } len = std::uint64_t(p[2]) << 8 | p[3], head = 4; }
            else if (len == 127) { if (c.in.size() < 10) { return; } len = 0; for (int i = 0; i < 8; ++i) { len = len << 8 | p[2 + i]; } head = 10; }
            if (len > maxMessage + 16) { Close(c, "message too large"); return; }
            const std::size_t maskAt = head;
            if (masked) { head += 4; }
            if (c.in.size() < head + len) { return; }
            std::vector<std::byte>& payload = frameBytes;
            payload.resize(static_cast<std::size_t>(len));
            for (std::size_t i = 0; i < len; ++i) { payload[i] = std::byte(p[head + i] ^ (masked ? p[maskAt + i % 4] : 0)); }
            c.in.erase(0, head + std::size_t(len));
            c.stats.bytesReceived += head + len;
            if (opcode == 8) { Frame(c, 8, nullptr, 0, 0, false); Close(c, "closed by peer"); return; }
            if (opcode == 9) { Frame(c, 10, payload.data(), payload.size(), 0, false); continue; } // ping -> pong
            if (opcode == 10) { continue; }
            if (opcode == 1 || opcode == 2 || opcode == 0) {
                if (opcode != 0) { c.firstOpcode = opcode; }
                c.fragments.insert(c.fragments.end(), payload.begin(), payload.end());
                if (!fin) { continue; }
                if (raw) { // plain messages: channel 0 = text, 1 = binary
                    NetEvent e{NetEvent::Type::Message, PeerId{id}, std::uint8_t(c.firstOpcode == 2 ? 1 : 0)};
                    e.payload = rx.Copy(c.fragments);
                    out.push_back(std::move(e));
                    c.fragments.clear();
                    continue;
                }
                if (!c.fragments.empty() && HandlePing(std::uint8_t(c.fragments[0]), std::span<const std::byte>(c.fragments).subspan(1), c.stats,
                                                       [&](std::uint8_t ch, std::span<const std::byte> b) { Frame(c, 2, b.data(), b.size(), ch, true); })) {
                    c.fragments.clear();
                    continue;
                }
                if (!c.fragments.empty()) {
                    NetEvent e{NetEvent::Type::Message, PeerId{id}, std::uint8_t(c.fragments[0])};
                    e.payload = rx.Copy(std::span<const std::byte>(c.fragments).subspan(1));
                    out.push_back(std::move(e));
                }
                c.fragments.clear();
            }
        }
    }
};

WebSocketTransport::WebSocketTransport() : m(std::make_unique<Impl>()) { EnsureSockets(); }

WebSocketTransport::~WebSocketTransport() {
    for (auto& [id, c] : m->conns) { if (c.socket != kNoSocket) { CloseSocket(c.socket); } }
    if (m->listener != kNoSocket) { CloseSocket(m->listener); }
}

bool WebSocketTransport::Listen(std::uint16_t port, const TransportDesc& desc) {
    m->maxMessage = desc.maxMessageBytes, m->raw = raw;
    // Dual-stack IPv6 (IPv4 too); IPv4 alone where the machine has no IPv6.
    SocketHandle s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    int off = 0, on = 1;
    sockaddr_storage addr{};
    socklen_t len = 0;
    if (s != kNoSocket) {
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof off);
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);
        auto* a = reinterpret_cast<sockaddr_in6*>(&addr);
        a->sin6_family = AF_INET6, a->sin6_port = htons(port), a->sin6_addr = in6addr_any, len = sizeof *a;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), len) != 0) { CloseSocket(s), s = kNoSocket; }
    }
    if (s == kNoSocket) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoSocket) { return false; }
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);
        addr = {};
        auto* a = reinterpret_cast<sockaddr_in*>(&addr);
        a->sin_family = AF_INET, a->sin_port = htons(port), a->sin_addr.s_addr = htonl(INADDR_ANY), len = sizeof *a;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), len) != 0) { CloseSocket(s); return false; }
    }
    if (listen(s, 64) != 0) { CloseSocket(s); return false; }
    len = sizeof addr;
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    const std::uint16_t bound = addr.ss_family == AF_INET6 ? ntohs(reinterpret_cast<sockaddr_in6*>(&addr)->sin6_port) : ntohs(reinterpret_cast<sockaddr_in*>(&addr)->sin_port);
    NonBlocking(s);
    m->listener = s, m->port = bound;
    return true;
}

std::uint16_t WebSocketTransport::LocalPort() const { return m->port; }

PeerId WebSocketTransport::Connect(const std::string& address, const TransportDesc& desc) {
    m->maxMessage = desc.maxMessageBytes, m->raw = raw;
    std::string rest = address;
    bool secure = false, schemed = false;
    if (rest.rfind("ws://", 0) == 0) { rest = rest.substr(5), schemed = true; }
    else if (rest.rfind("wss://", 0) == 0) { rest = rest.substr(6), secure = true, schemed = true; }
    const std::size_t slash = rest.find('/');
    std::string hostPort = rest.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    std::size_t colon = hostPort.rfind(':');
    if (colon != std::string::npos && hostPort.find(']', colon) != std::string::npos) { colon = std::string::npos; } // ("[::1]" alone)
    if (colon == std::string::npos) {
        if (!schemed) { return PeerId{}; }
        colon = hostPort.size(), hostPort += secure ? ":443" : ":80";
    }
    std::string host = hostPort.substr(0, colon);
    if (host.size() > 1 && host.front() == '[') { host = host.substr(1, host.size() - 2); }
    std::unique_ptr<tls::Session> session;
    if (secure) {
        std::string error;
        tls::Options o;
        o.host = host, o.extraCaPem = extraCaPem;
        session = tls::Create(o, error);
        if (!session) { return PeerId{}; }
    }
    const int portNumber = std::atoi(hostPort.substr(colon + 1).c_str());
    if (portNumber <= 0 || portNumber > 65535) { return PeerId{}; }
    Impl::Conn c; // (the socket comes once the name is looked up, off the frame: Poll -> Dial)
    c.lookup = std::make_unique<dns::Lookup>(host, std::uint16_t(portNumber));
    c.client = true, c.host = hostPort, c.path = path, c.address = hostPort, c.tls = std::move(session);
    if (c.tls) { // (the default port is left out of Host, as browsers do)
        if (hostPort.size() > 4 && hostPort.compare(hostPort.size() - 4, 4, ":443") == 0) { c.host = hostPort.substr(0, hostPort.size() - 4); }
    } else if (hostPort.size() > 3 && hostPort.compare(hostPort.size() - 3, 3, ":80") == 0) { c.host = hostPort.substr(0, hostPort.size() - 3); }
    std::uint8_t nonce[16];
    for (auto& b : nonce) { b = std::uint8_t(m->rng()); }
    c.key = Base64(nonce, 16);
    c.out = "GET " + path + " HTTP/1.1\r\nHost: " + c.host + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + c.key +
            "\r\nSec-WebSocket-Version: 13\r\n\r\n";
    const std::uint32_t id = m->nextId++;
    m->conns[id] = std::move(c);
    return PeerId{id};
}

void WebSocketTransport::Disconnect(PeerId peer) {
    const auto it = m->conns.find(peer.value);
    if (it == m->conns.end()) { return; }
    if (it->second.state == Impl::State::Open) {
        m->Frame(it->second, 8, nullptr, 0, 0, false);
        Impl::Conn& c = it->second;
        if (c.tls && c.tlsReady && c.tls->Write(std::as_bytes(std::span(c.out)))) { c.out.clear(), c.tls->TakeCipher(c.cipherOut); }
        const std::string& wire = c.tls ? c.cipherOut : c.out;
        send(c.socket, wire.data(), int(wire.size()), 0); // best effort
    }
    if (it->second.socket != kNoSocket) { CloseSocket(it->second.socket); }
    m->conns.erase(it);
}

bool WebSocketTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    const auto it = m->conns.find(peer.value);
    if (it == m->conns.end() || it->second.state != Impl::State::Open || bytes.size() > m->maxMessage) { return false; }
    if (raw) { m->Frame(it->second, channel == 0 ? 1 : 2, bytes.data(), bytes.size(), 0, false); return true; } // (text / binary frame)
    m->Frame(it->second, 2, bytes.data(), bytes.size(), channel, true);
    return true;
}

void WebSocketTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    for (auto& [id, c] : m->conns) { Send(PeerId{id}, channel, bytes); }
}

void WebSocketTransport::Poll(std::vector<NetEvent>& out) {
    m->rx.Reset();
    // new connections
    if (m->listener != kNoSocket) {
        for (;;) {
            sockaddr_storage from{};
            socklen_t len = sizeof from;
            const SocketHandle s = accept(m->listener, reinterpret_cast<sockaddr*>(&from), &len);
            if (s == kNoSocket) { break; }
            NonBlocking(s);
            int on = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
            char host[INET6_ADDRSTRLEN] = {};
            std::uint16_t port = 0;
            if (from.ss_family == AF_INET6) {
                const auto* a6 = reinterpret_cast<const sockaddr_in6*>(&from);
                inet_ntop(AF_INET6, &a6->sin6_addr, host, sizeof host), port = ntohs(a6->sin6_port);
            } else {
                const auto* a4 = reinterpret_cast<const sockaddr_in*>(&from);
                inet_ntop(AF_INET, &a4->sin_addr, host, sizeof host), port = ntohs(a4->sin_port);
            }
            Impl::Conn c;
            c.socket = s, c.state = Impl::State::Handshake, c.address = std::string(host) + ":" + std::to_string(port);
            m->conns[m->nextId++] = std::move(c);
        }
    }
    // clients whose server name was being looked up: dial once it is known
    for (auto& [id, c] : m->conns) {
        if (!c.lookup) { continue; }
        const dns::Result found = c.lookup->Poll();
        if (!found.done) { continue; }
        c.lookup.reset();
        SocketHandle s = found.ok ? socket(found.family, SOCK_STREAM, IPPROTO_TCP) : kNoSocket;
        if (s == kNoSocket) { m->Close(c, "could not connect to " + c.address + (found.ok ? "" : " (" + found.error + ")")); continue; }
        NonBlocking(s);
        const int r = connect(s, reinterpret_cast<const sockaddr*>(found.address), socklen_t(found.length));
        if (r != 0 && !WouldBlock(LastError())) { CloseSocket(s); m->Close(c, "could not connect to " + c.address); continue; }
        int on = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
        c.socket = s;
    }
    // connections still dialling: writable = connected
    std::vector<pollfd> fds;
    std::vector<std::uint32_t> ids;
    for (auto& [id, c] : m->conns) {
        if (c.state != Impl::State::Connecting || c.socket == kNoSocket) { continue; }
        pollfd p{};
        p.fd = c.socket, p.events = POLLOUT;
        fds.push_back(p), ids.push_back(id);
    }
    if (!fds.empty() && PollSockets(fds.data(), fds.size()) > 0) {
        for (std::size_t i = 0; i < fds.size(); ++i) {
            Impl::Conn& c = m->conns[ids[i]];
            if (fds[i].revents & (POLLERR | POLLHUP)) { m->Close(c, "could not connect to " + c.address); }
            else if (fds[i].revents & POLLOUT) { c.state = Impl::State::Handshake; }
        }
    }
    char buf[16384];
    for (auto it = m->conns.begin(); it != m->conns.end();) {
        const std::uint32_t id = it->first;
        Impl::Conn& c = it->second;
        if (c.state == Impl::State::Handshake || c.state == Impl::State::Open) {
            for (;;) { // read what arrived
                const auto n = recv(c.socket, buf, int(sizeof buf), 0);
                if (n > 0) {
                    if (c.tls) { c.tls->PutCipher({reinterpret_cast<const std::byte*>(buf), std::size_t(n)}); }
                    else { c.in.append(buf, std::size_t(n)); }
                    continue;
                }
                if (n == 0) { m->Close(c, "closed by peer"); }
                else if (!WouldBlock(LastError())) { m->Close(c, "connection lost"); }
                break;
            }
            if (c.tls && c.state != Impl::State::Closed) { // wss://: handshake first, then decrypt into `in`
                if (!c.tlsReady) {
                    const tls::Session::Progress p = c.tls->Handshake();
                    if (p == tls::Session::Progress::Failed) { m->Close(c, "TLS: " + c.tls->Error()); }
                    c.tlsReady = p == tls::Session::Progress::Done;
                }
                if (c.tlsReady && !c.tls->Read(c.in)) { m->Close(c, "closed by peer"); }
                c.tls->TakeCipher(c.cipherOut);
            }
        }
        if (c.state == Impl::State::Handshake && (!c.tls || c.tlsReady)) {
            const std::size_t end = c.in.find("\r\n\r\n");
            if (end != std::string::npos) {
                const std::string head = c.in.substr(0, end + 2);
                c.in.erase(0, end + 4);
                if (c.client) {
                    if (head.rfind("HTTP/1.1 101", 0) == 0 && Header(head, "sec-websocket-accept") == AcceptKey(c.key)) {
                        c.state = Impl::State::Open, c.announced = true, out.push_back({NetEvent::Type::Connected, PeerId{id}});
                    } else { m->Close(c, "refused by " + c.address); }
                } else {
                    const std::string key = Header(head, "sec-websocket-key");
                    if (key.empty()) {
                        c.out = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
                        m->Close(c, "not a WebSocket request");
                    } else {
                        c.out = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + AcceptKey(key) + "\r\n\r\n";
                        if (const std::string fwd = Header(head, "x-forwarded-for"); !fwd.empty()) { c.address = fwd; } // (behind the TLS front)
                        c.state = Impl::State::Open, c.announced = true, out.push_back({NetEvent::Type::Connected, PeerId{id}});
                    }
                }
            } else if (c.in.size() > 16384) { m->Close(c, "bad handshake"); }
        }
        if (c.state == Impl::State::Open) {
            m->Parse(id, c, out);
            if (const double now = NowMs(); !m->raw && now - c.lastPing > 1000) {
                m->Frame(c, 2, reinterpret_cast<const std::byte*>(&now), sizeof now, kPing, true);
                c.lastPing = now;
            }
        }
        // write what is queued
        if (c.tls && c.state != Impl::State::Connecting) { // wss://: encrypt what is queued, send the ciphertext
            if (c.tlsReady && !c.out.empty()) {
                if (!c.tls->Write(std::as_bytes(std::span(c.out)))) { m->Close(c, "TLS: " + c.tls->Error()); }
                c.out.clear();
            }
            c.tls->TakeCipher(c.cipherOut);
        }
        std::string& wire = c.tls ? c.cipherOut : c.out;
        while (!wire.empty() && c.state != Impl::State::Connecting) {
            const auto n = send(c.socket, wire.data(), int(std::min<std::size_t>(wire.size(), 1 << 20)), 0);
            if (n > 0) { wire.erase(0, std::size_t(n)); continue; }
            if (!WouldBlock(LastError())) { m->Close(c, "connection lost"); wire.clear(); }
            break;
        }
        c.stats.queuedBytes = std::uint32_t(c.out.size() + c.cipherOut.size());
        if (c.state == Impl::State::Closed) {
            if (c.client || c.announced) { out.push_back({NetEvent::Type::Disconnected, PeerId{id}, 0, {}, c.reason}); }
            if (c.socket != kNoSocket) { CloseSocket(c.socket); }
            it = m->conns.erase(it);
            continue;
        }
        ++it;
    }
}

TransportStats WebSocketTransport::Stats(PeerId peer) const {
    const auto it = m->conns.find(peer.value);
    return it == m->conns.end() ? TransportStats{} : it->second.stats;
}

std::string WebSocketTransport::PeerAddress(PeerId peer) const {
    const auto it = m->conns.find(peer.value);
    return it == m->conns.end() ? std::string() : it->second.address;
}
void WebSocketTransport::WaitHandles(std::vector<std::intptr_t>& out) const {
    if (m->listener != kNoSocket) { out.push_back(std::intptr_t(m->listener)); }
    for (const auto& [id, c] : m->conns) { if (c.socket != kNoSocket) { out.push_back(std::intptr_t(c.socket)); } }
}

bool WaitReadable(std::span<const std::intptr_t> handles, int timeoutMs) {
    if (handles.empty()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(timeoutMs, 0)));
        return false;
    }
    std::vector<pollfd> fds(handles.size());
    for (std::size_t i = 0; i < handles.size(); ++i) { fds[i].fd = SocketHandle(handles[i]), fds[i].events = POLLIN; }
#if defined(_WIN32)
    return WSAPoll(fds.data(), ULONG(fds.size()), timeoutMs) > 0;
#else
    return poll(fds.data(), nfds_t(fds.size()), timeoutMs) > 0;
#endif
}
#endif

// ---------------------------------------------------------------------------------------------- MultiTransport
bool MultiTransport::Listen(std::uint16_t port, const TransportDesc& desc) {
    bool any = false;
    for (INetTransport* t : m_parts) { any = t->Listen(port, desc) || any; }
    return any;
}

PeerId MultiTransport::Connect(const std::string& address, const TransportDesc& desc) {
    std::size_t part = 0;
    if (address.rfind("ws://", 0) == 0 || address.rfind("wss://", 0) == 0) {
        for (std::size_t i = 0; i < m_parts.size(); ++i) { if (dynamic_cast<WebSocketTransport*>(m_parts[i])) { part = i; } }
    }
    if (m_parts.empty()) { return PeerId{}; }
    const PeerId inner = m_parts[part]->Connect(address, desc);
    return inner.IsValid() ? Outer(part, inner) : PeerId{};
}

void MultiTransport::Disconnect(PeerId peer) { if (auto [t, p] = Inner(peer); t) { t->Disconnect(p); } }

bool MultiTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    auto [t, p] = Inner(peer);
    return t && t->Send(p, channel, bytes);
}

void MultiTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    for (INetTransport* t : m_parts) { t->Broadcast(channel, bytes); }
}

void MultiTransport::Poll(std::vector<NetEvent>& out) {
    for (std::size_t i = 0; i < m_parts.size(); ++i) {
        m_scratch.clear();
        m_parts[i]->Poll(m_scratch);
        for (NetEvent& e : m_scratch) { e.peer = Outer(i, e.peer); out.push_back(std::move(e)); }
    }
}

TransportStats MultiTransport::Stats(PeerId peer) const { auto [t, p] = Inner(peer); return t ? t->Stats(p) : TransportStats{}; }
std::string MultiTransport::PeerIdentity(PeerId peer) const { auto [t, p] = Inner(peer); return t ? t->PeerIdentity(p) : std::string(); }
std::string MultiTransport::PeerAddress(PeerId peer) const { auto [t, p] = Inner(peer); return t ? t->PeerAddress(p) : std::string(); }

} // namespace macro::net
