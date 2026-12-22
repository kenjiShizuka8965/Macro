// Shared time: a client's estimate of the server's clock, good to about a millisecond on a stable link - the base
// for ordering events across players (who fired first), scheduling inputs for a server tick, and lag compensation.
//
//   client: every frame   if (auto req = clock.Request(localMs)) transport.Send(server, ch, *req);       (unreliable)
//           on a reply    clock.OnReply(bytes, localMs);
//           then          clock.ServerTime(localMs)  - smooth, never jumps back;  clock.InputLeadMs() - send this far ahead
//   server: on a request  ClockServer::Answer(bytes, serverMs, reply) and send `reply` back.
//
// How: NTP-style exchanges (client time t0 -> server time ts -> client time t1: offset = ts - (t0 + t1) / 2). A
// sample's error is at most half the queueing it met, so only the lowest-round-trip samples count (queues add delay,
// they never remove it). Clock rates differ by tens of ppm (~1 ms in 30 s), so the rate is fitted over the last
// minute of good samples. The game clock is slewed towards the estimate (at most 0.5% faster or slower) so it never
// jumps or runs backwards; only the first sync, or an error over 250 ms, steps it. The remaining error is
// dominated by route asymmetry (the two directions taking different times), which no end-to-end method can see.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <vector>

namespace macro::net {

class ClockServer {
public:
    /// Fills `reply` for a request (false if it is not one).
    static bool Answer(std::span<const std::byte> request, double serverNowMs, std::vector<std::byte>& reply) {
        if (request.size() != 9 || char(request[0]) != 'T') { return false; }
        reply.assign(request.begin(), request.end());
        reply.resize(17);
        std::memcpy(reply.data() + 9, &serverNowMs, 8);
        return true;
    }
};

class ClockClient {
public:
    /// A request to send now, or nothing (every 100 ms for the first 2 s, then every `intervalMs`).
    std::optional<std::vector<std::byte>> Request(double localMs, double intervalMs = 500) {
        if (localMs < m_nextRequest) { return std::nullopt; }
        m_nextRequest = localMs + (m_samples.size() < 20 ? 100 : intervalMs);
        std::vector<std::byte> r(9);
        r[0] = std::byte{'T'};
        std::memcpy(r.data() + 1, &localMs, 8);
        return r;
    }
    void OnReply(std::span<const std::byte> reply, double localMs) {
        if (reply.size() != 17 || char(reply[0]) != 'T') { return; }
        double t0 = 0, ts = 0;
        std::memcpy(&t0, reply.data() + 1, 8), std::memcpy(&ts, reply.data() + 9, 8);
        const double rtt = localMs - t0;
        if (rtt < 0 || rtt > 5000) { return; }
        m_samples.push_back({(t0 + localMs) / 2, ts - (t0 + localMs) / 2, rtt});
        while (m_samples.size() > 240 || (m_samples.size() > 20 && localMs - m_samples.front().at > 60000)) { m_samples.pop_front(); }
        Fit(localMs);
        if (!m_synced || std::abs(Target(localMs) - Applied(localMs)) > 250) { // first sync (or lost): step
            m_applied = Target(localMs) - localMs, m_appliedAt = localMs, m_synced = true;
        }
    }
    bool Synced() const { return m_synced; }
    /// The server's clock as the game should use it (monotonic, slewed).
    double ServerTime(double localMs) {
        if (!m_synced) { return localMs; }
        // slew the applied offset towards the estimate, at most 0.5% of elapsed time
        const double elapsed = std::max(0.0, localMs - m_appliedAt);
        const double want = Target(localMs) - localMs - m_applied;
        const double step = std::max(-0.005 * elapsed, std::min(0.005 * elapsed, want));
        m_applied += step, m_appliedAt = localMs;
        return localMs + m_applied;
    }
    double RoundTripMs() const { return m_bestRtt; }
    /// How far the smoothed clock may be off: half the spread between the best samples' round trips + the slew still to go.
    double UncertaintyMs() const { return m_spread / 2; }
    /// Send inputs this far ahead of the server time they are for: half the 95th-percentile round trip + 1 ms, so
    /// 19 in 20 arrive in time (a robust margin: rare long stalls do not inflate it).
    double InputLeadMs() const { return m_p95Rtt / 2 + 1; }
    /// How fast our clock runs compared with the server's (parts per million; positive: ours is fast).
    double DriftPpm() const { return -m_rate * 1e6; }

private:
    struct Sample { double at, offset, rtt; };
    double Target(double localMs) const { return localMs + m_offset + m_rate * (localMs - m_ref); }
    double Applied(double localMs) const { return localMs + m_applied; }
    void Fit(double now) {
        // the best quarter of the samples by round trip (at least 4): least queueing, least error
        std::vector<Sample> s(m_samples.begin(), m_samples.end());
        std::sort(s.begin(), s.end(), [](const Sample& a, const Sample& b) { return a.rtt < b.rtt; });
        const std::size_t keep = std::max<std::size_t>(std::min<std::size_t>(4, s.size()), s.size() / 4);
        s.resize(keep);
        m_bestRtt = s.front().rtt, m_spread = s.back().rtt - s.front().rtt;
        std::vector<double> rtts;
        for (const Sample& x : m_samples) { rtts.push_back(x.rtt); }
        std::sort(rtts.begin(), rtts.end());
        m_p95Rtt = rtts[std::min(rtts.size() - 1, rtts.size() * 95 / 100)];
        // offset(t) = a + rate * (t - ref): least squares over the kept samples (rate only once they span 10 s)
        double mt = 0, mo = 0;
        for (const Sample& x : s) { mt += x.at, mo += x.offset; }
        mt /= double(keep), mo /= double(keep);
        double sto = 0, stt = 0;
        for (const Sample& x : s) { sto += (x.at - mt) * (x.offset - mo), stt += (x.at - mt) * (x.at - mt); }
        const double span = s.empty() ? 0 : std::max_element(s.begin(), s.end(), [](const Sample& a, const Sample& b) { return a.at < b.at; })->at -
                                             std::min_element(s.begin(), s.end(), [](const Sample& a, const Sample& b) { return a.at < b.at; })->at;
        m_rate = span > 10000 && stt > 0 ? std::max(-500e-6, std::min(500e-6, sto / stt)) : 0;
        m_ref = mt, m_offset = mo;
        (void)now;
    }
    std::deque<Sample> m_samples;
    double m_nextRequest = 0, m_offset = 0, m_rate = 0, m_ref = 0, m_applied = 0, m_appliedAt = 0;
    double m_bestRtt = 0, m_spread = 0, m_p95Rtt = 0;
    bool m_synced = false;
};

} // namespace macro::net
