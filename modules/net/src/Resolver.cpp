#include "Resolver.hpp"
#if !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace macro::net::dns {

struct Lookup::Shared {
    std::string host;
    std::uint16_t port = 0;
    mutable std::mutex lock;
    Result result;
};

namespace {
/// The one lookup thread: started on the first host name, works through a queue, ends with the program.
class Worker {
public:
    static Worker& Get() { static Worker w; return w; }
    void Add(std::shared_ptr<Lookup::Shared> s) {
        { std::lock_guard g(m_lock); m_queue.push_back(std::move(s)); if (!m_thread.joinable()) { m_thread = std::thread([this] { Run(); }); } }
        m_wake.notify_one();
    }
    ~Worker() {
        { std::lock_guard g(m_lock); m_stop = true; }
        m_wake.notify_one();
        if (m_thread.joinable()) { m_thread.join(); }
    }
private:
    void Run() {
        for (;;) {
            std::shared_ptr<Lookup::Shared> s;
            {
                std::unique_lock g(m_lock);
                m_wake.wait(g, [this] { return m_stop || !m_queue.empty(); });
                if (m_stop) { return; }
                s = std::move(m_queue.front());
                m_queue.pop_front();
            }
            if (s.use_count() == 1) { continue; } // (nobody waits for it any more)
            Result r;
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_UNSPEC, hints.ai_socktype = SOCK_STREAM;
            const int e = getaddrinfo(s->host.c_str(), std::to_string(s->port).c_str(), &hints, &res); // (blocks: that is why it is here)
            const addrinfo* pick = res; // IPv4 when the name has both (a server on 0.0.0.0 only, "localhost" -> ::1 first)
            for (const addrinfo* a = res; e == 0 && a; a = a->ai_next) { if (a->ai_family == AF_INET) { pick = a; break; } }
            if (e == 0 && pick && pick->ai_addrlen <= sizeof r.address) {
                r.ok = true, r.family = pick->ai_family, r.length = int(pick->ai_addrlen);
                std::memcpy(r.address, pick->ai_addr, pick->ai_addrlen);
            } else {
                r.error = "cannot resolve " + s->host;
            }
            if (res) { freeaddrinfo(res); }
            r.done = true;
            std::lock_guard g(s->lock);
            s->result = std::move(r);
        }
    }
    std::mutex m_lock;
    std::condition_variable m_wake;
    std::deque<std::shared_ptr<Lookup::Shared>> m_queue;
    std::thread m_thread;
    bool m_stop = false;
};
} // namespace

Lookup::Lookup(const std::string& host, std::uint16_t port) : m(std::make_shared<Shared>()) {
    m->host = host, m->port = port;
    sockaddr_in v4{};
    sockaddr_in6 v6{};
    if (inet_pton(AF_INET, host.c_str(), &v4.sin_addr) == 1) { // literal addresses: no lookup
        v4.sin_family = AF_INET, v4.sin_port = htons(port);
        m->result.done = m->result.ok = true, m->result.family = AF_INET, m->result.length = int(sizeof v4);
        std::memcpy(m->result.address, &v4, sizeof v4);
    } else if (inet_pton(AF_INET6, host.c_str(), &v6.sin6_addr) == 1) {
        v6.sin6_family = AF_INET6, v6.sin6_port = htons(port);
        m->result.done = m->result.ok = true, m->result.family = AF_INET6, m->result.length = int(sizeof v6);
        std::memcpy(m->result.address, &v6, sizeof v6);
    } else {
        Worker::Get().Add(m);
    }
}

Lookup::~Lookup() = default;

Result Lookup::Poll() const {
    std::lock_guard g(m->lock);
    return m->result;
}

bool AddressBytes(const Result& r, std::uint8_t ip16[16]) {
    if (!r.ok) { return false; }
    if (r.family == AF_INET) {
        static constexpr std::uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        sockaddr_in s;
        std::memcpy(&s, r.address, sizeof(s));
        std::memcpy(ip16, kMapped, 12), std::memcpy(ip16 + 12, &s.sin_addr, 4);
        return true;
    }
    if (r.family == AF_INET6) {
        sockaddr_in6 s;
        std::memcpy(&s, r.address, sizeof(s));
        std::memcpy(ip16, &s.sin6_addr, 16);
        return true;
    }
    return false;
}

} // namespace macro::net::dns
#endif
