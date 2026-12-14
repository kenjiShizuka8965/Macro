#include "macro/core/FramePacer.hpp"

#include <algorithm>

namespace macro {

void FramePacer::Record(double input, double call, double ret) {
    const double work = std::max(0.0, call - input);
    const double interval = m_lastReturn > 0 ? ret - m_lastReturn : 0.0;
    m_lastReturn = ret;
    m_work[m_next] = work;
    m_interval[m_next] = interval;
    m_next = (m_next + 1) % kHistory;
    m_count = std::min(m_count + 1, kHistory);
    // Present blocked for more than 1 ms: vsync (or a full swapchain) is pacing us.
    m_waitedFrames = ret - call > 0.001 ? std::min(m_waitedFrames + 1, 8) : std::max(m_waitedFrames - 2, 0);
    if (m_count < 16 || m_waitedFrames < 4) { m_sleep = 0.0; return; }
    std::array<double, kHistory> w{}, iv{};
    std::copy_n(m_work.begin(), m_count, w.begin());
    std::copy_n(m_interval.begin(), m_count, iv.begin());
    std::sort(w.begin(), w.begin() + std::ptrdiff_t(m_count));
    std::sort(iv.begin(), iv.begin() + std::ptrdiff_t(m_count));
    m_workP95 = std::max(w[(m_count * 95) / 100], work); // a slow frame counts at once
    m_refresh = iv[m_count / 2];                         // the median interval = the refresh period
    // Only a display paces that regularly: a busy GPU or compositor also blocks Present, but at uneven intervals.
    if (m_refresh <= 0.0 || iv[(m_count * 90) / 100] - iv[(m_count * 10) / 100] > 0.1 * m_refresh) { m_sleep = 0.0; return; }
    m_sleep = std::clamp(m_refresh - m_workP95 - margin, 0.0, m_refresh * 0.9);
}

} // namespace macro
