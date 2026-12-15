// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorScripting/LuauWatchdog.h>

#include <algorithm>

#include <pthread.h>

namespace PhosphorScripting {

using Clock = std::chrono::steady_clock;

namespace {
// The shortest wait between two reads of a thread's CPU clock. Without it a
// call a few microseconds short of its budget would wake the watchdog in a
// loop; with it, the interrupt is at most this late in CPU time.
constexpr auto MinCpuRecheck = std::chrono::milliseconds(1);

bool readCpuClock(clockid_t clock, std::chrono::nanoseconds* now)
{
    timespec ts{};
    if (clock_gettime(clock, &ts) != 0) {
        return false;
    }
    *now = std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
    return true;
}
} // namespace

LuauWatchdog::LuauWatchdog()
{
    m_thread = std::thread([this] {
        threadMain();
    });
}

LuauWatchdog::~LuauWatchdog()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_shutdown = true;
    }
    m_cv.notify_one();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

std::size_t LuauWatchdog::findKey(const void* key) const noexcept
{
    const std::size_t count = m_keys.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (m_keys[i] == key) {
            return i;
        }
    }
    return kNotFound;
}

void LuauWatchdog::registerFlag(const void* key, std::shared_ptr<std::atomic<bool>> flag)
{
    if (!key || !flag) {
        return;
    }
    std::shared_ptr<std::atomic<bool>> replacedFlag;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::size_t idx = findKey(key);
        if (idx != kNotFound) {
            if (m_deadlines[idx] != Clock::time_point::max()) {
                m_deadlines[idx] = Clock::time_point::max();
                --m_armedCount;
            }
            replacedFlag = std::move(m_cold[idx].flag);
            m_cold[idx].flag = std::move(flag);
            m_cold[idx].onThreadCpu = false;
            m_generations[idx] = ++m_nextGeneration;
            wake = (key == m_waitKey);
        } else {
            if (m_keys.size() == m_keys.capacity() || m_deadlines.size() == m_deadlines.capacity()
                || m_generations.size() == m_generations.capacity() || m_cold.size() == m_cold.capacity()) {
                const std::size_t curCap =
                    std::max({m_keys.capacity(), m_deadlines.capacity(), m_generations.capacity(), m_cold.capacity()});
                const std::size_t nextCap = curCap == 0 ? 4 : curCap * 2;
                m_keys.reserve(nextCap);
                m_deadlines.reserve(nextCap);
                m_generations.reserve(nextCap);
                m_cold.reserve(nextCap);
            }
            m_keys.push_back(key);
            m_deadlines.push_back(Clock::time_point::max());
            m_generations.push_back(++m_nextGeneration);
            ColdEntry cold;
            cold.flag = std::move(flag);
            m_cold.push_back(std::move(cold));
        }
    }
    if (wake) {
        m_cv.notify_one();
    }
}

void LuauWatchdog::unregister(const void* key)
{
    ColdEntry removed;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::size_t idx = findKey(key);
        if (idx != kNotFound) {
            if (m_deadlines[idx] != Clock::time_point::max()) {
                --m_armedCount;
            }
            removed = std::move(m_cold[idx]);
            const std::size_t last = m_keys.size() - 1;
            if (idx != last) {
                m_keys[idx] = m_keys[last];
                m_deadlines[idx] = m_deadlines[last];
                m_generations[idx] = m_generations[last];
                m_cold[idx] = std::move(m_cold[last]);
            }
            m_keys.pop_back();
            m_deadlines.pop_back();
            m_generations.pop_back();
            m_cold.pop_back();
            wake = (key == m_waitKey);
        }
    }
    if (wake) {
        m_cv.notify_one();
    }
}

void LuauWatchdog::arm(const void* key, int timeoutMs, WatchdogClock clock)
{
    if (timeoutMs <= 0) {
        return;
    }
    const std::chrono::milliseconds budget(timeoutMs);
    clockid_t cpuClock{};
    const bool wantCpu = clock == WatchdogClock::ThreadCpu && pthread_getcpuclockid(pthread_self(), &cpuClock) == 0;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::size_t idx = findKey(key);
        if (idx == kNotFound) {
            return;
        }
        ColdEntry& cold = m_cold[idx];
        std::chrono::nanoseconds cpuNow{0};
        cold.onThreadCpu = wantCpu && readCpuClock(cpuClock, &cpuNow);
        if (cold.onThreadCpu) {
            cold.cpuClock = cpuClock;
            cold.cpuDeadline = cpuNow + budget;
        }
        // Compute the deadline inside the lock so contention cannot push it
        // into the past and fire a spurious interrupt.
        const auto newDeadline = Clock::now() + budget;
        if (m_deadlines[idx] == Clock::time_point::max()) {
            ++m_armedCount;
        }
        m_deadlines[idx] = newDeadline;
        m_generations[idx] = ++m_nextGeneration;
        if (newDeadline < m_waitDeadline) {
            if (newDeadline < m_earliestOverride) {
                m_earliestOverride = newDeadline;
            }
            wake = true;
        }
    }
    if (wake) {
        m_cv.notify_one();
    }
}

void LuauWatchdog::disarm(const void* key)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t idx = findKey(key);
    if (idx != kNotFound) {
        m_generations[idx] = ++m_nextGeneration;
        if (m_deadlines[idx] != Clock::time_point::max()) {
            m_deadlines[idx] = Clock::time_point::max();
            --m_armedCount;
        }
        m_cold[idx].onThreadCpu = false;
    }
}

void LuauWatchdog::threadMain()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_shutdown) {
        if (m_armedCount == 0) {
            m_waitDeadline = Clock::time_point::max();
            m_waitKey = nullptr;
            m_earliestOverride = Clock::time_point::max();
            m_cv.wait(lock, [this] {
                return m_shutdown || m_armedCount > 0;
            });
            continue;
        }

        // Earliest armed deadline across contiguous 8-byte timestamps.
        std::size_t nextIdx = kNotFound;
        auto nextDeadline = Clock::time_point::max();
        const std::size_t count = m_deadlines.size();
        for (std::size_t i = 0; i < count; ++i) {
            if (m_deadlines[i] < nextDeadline) {
                nextDeadline = m_deadlines[i];
                nextIdx = i;
            }
        }
        if (nextIdx == kNotFound) {
            m_armedCount = 0;
            continue;
        }

        const void* nextKey = m_keys[nextIdx];
        const std::uint64_t nextGeneration = m_generations[nextIdx];
        m_waitDeadline = nextDeadline;
        m_waitKey = nextKey;
        m_earliestOverride = Clock::time_point::max();

        const bool predicateWoke = m_cv.wait_until(lock, nextDeadline, [this, nextKey, nextGeneration, nextDeadline] {
            if (m_shutdown) {
                return true;
            }
            if (m_earliestOverride < nextDeadline) {
                return true;
            }
            const std::size_t idx = findKey(nextKey);
            if (idx == kNotFound) {
                return true; // unregistered
            }
            return m_generations[idx] != nextGeneration; // disarmed or re-armed
        });

        m_waitDeadline = Clock::time_point::max();
        m_waitKey = nullptr;
        m_earliestOverride = Clock::time_point::max();

        if (m_shutdown) {
            break;
        }
        if (predicateWoke) {
            continue; // state changed; recompute
        }

        // Deadline fired and the entry still holds the generation we captured:
        // raise the interrupt flag. We touch only the shared atomic, never the
        // engine, so concurrent engine teardown is safe.
        const std::size_t idx = findKey(nextKey);
        if (idx != kNotFound && m_generations[idx] == nextGeneration) {
            ColdEntry& cold = m_cold[idx];
            if (cold.onThreadCpu) {
                std::chrono::nanoseconds cpuNow{0};
                if (readCpuClock(cold.cpuClock, &cpuNow) && cpuNow < cold.cpuDeadline) {
                    const std::chrono::nanoseconds left =
                        std::max<std::chrono::nanoseconds>(cold.cpuDeadline - cpuNow, MinCpuRecheck);
                    m_deadlines[idx] = Clock::now() + std::chrono::ceil<Clock::duration>(left);
                    continue;
                }
            }
            if (m_deadlines[idx] != Clock::time_point::max()) {
                m_deadlines[idx] = Clock::time_point::max();
                --m_armedCount;
            }
            cold.onThreadCpu = false;
            if (cold.flag) {
                cold.flag->store(true, std::memory_order_relaxed);
            }
        }
    }
}

} // namespace PhosphorScripting
