// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/CompositorLost.h>

#include <algorithm>
#include <utility>
#include <vector>

#include <QMutex>
#include <QMutexLocker>

namespace PhosphorWayland {

namespace {

// File-scope broadcaster. Independent of the QPA plugin singleton so that
// callbacks survive plugin reload (Qt may construct/destroy the integration
// across compositor reconnects) and so that consumers can register before
// QGuiApplication starts.
//
// Thread safety: the QPA plugin fires from the Wayland event-dispatch
// context; consumers register from arbitrary threads. The mutex serializes
// register/remove/fire and the callback list snapshot is invoked outside the
// lock so re-entrant calls from inside a callback (e.g. a callback that
// removes itself) don't deadlock.
//
// Stores cookies and callbacks in parallel arrays (SoA).
// remove() scans contiguous 8-byte cookies and removes matches with swap-and-pop
// without striding over std::function objects or shifting tail entries.
class Broadcaster
{
public:
    static Broadcaster& instance()
    {
        static Broadcaster b;
        return b;
    }

    ~Broadcaster()
    {
        // Drain leftover callbacks under the lock and destroy them outside
        // m_mutex so a callback destructor that re-enters remove() cannot deadlock.
        std::vector<CompositorLostCallback> leftover;
        {
            QMutexLocker lock(&m_mutex);
            m_cookies.clear();
            leftover.swap(m_callbacks);
        }
    }

    CompositorLostCookie add(CompositorLostCallback cb)
    {
        if (!cb) {
            return 0;
        }
        CompositorLostCookie cookie;
        bool fireNow = false;
        {
            QMutexLocker lock(&m_mutex);
            cookie = ++m_nextCookie;
            if (m_fired) {
                fireNow = true;
            } else {
                if (m_cookies.size() == m_cookies.capacity() || m_callbacks.size() == m_callbacks.capacity()) {
                    const std::size_t currentCap = std::max(m_cookies.capacity(), m_callbacks.capacity());
                    const std::size_t nextCap = currentCap == 0 ? 4 : currentCap * 2;
                    m_cookies.reserve(nextCap);
                    m_callbacks.reserve(nextCap);
                }
                m_cookies.push_back(cookie);
                m_callbacks.push_back(std::move(cb));
            }
        }
        if (fireNow) {
            cb();
        }
        return cookie;
    }

    void remove(CompositorLostCookie cookie)
    {
        if (cookie == 0) {
            return;
        }
        // Swap the removed callback out under the lock so its destructor runs
        // after m_mutex is released (prevents deadlock on re-entrant cleanup).
        CompositorLostCallback removed;
        {
            QMutexLocker lock(&m_mutex);
            const std::size_t count = m_cookies.size();
            for (std::size_t i = 0; i < count; ++i) {
                if (m_cookies[i] == cookie) {
                    removed.swap(m_callbacks[i]);
                    const std::size_t last = count - 1;
                    if (i != last) {
                        m_cookies[i] = m_cookies[last];
                        m_callbacks[i].swap(m_callbacks[last]);
                    }
                    m_cookies.pop_back();
                    m_callbacks.pop_back();
                    break;
                }
            }
        }
    }

    void fire()
    {
        std::vector<CompositorLostCallback> snapshot;
        {
            QMutexLocker lock(&m_mutex);
            if (m_fired) {
                return;
            }
            m_fired = true;
            m_cookies.clear();
            snapshot.swap(m_callbacks);
        }
        // Invoke outside the mutex: callbacks may re-enter add()/remove().
        for (auto& cb : snapshot) {
            if (cb) {
                cb();
            }
        }
    }

private:
    QMutex m_mutex;
    std::vector<CompositorLostCookie> m_cookies;
    std::vector<CompositorLostCallback> m_callbacks;
    CompositorLostCookie m_nextCookie = 0;
    bool m_fired = false;
};

} // namespace

CompositorLostCookie addCompositorLostCallback(CompositorLostCallback cb)
{
    return Broadcaster::instance().add(std::move(cb));
}

void removeCompositorLostCallback(CompositorLostCookie cookie)
{
    Broadcaster::instance().remove(cookie);
}

// Internal entry point invoked by the QPA plugin when it observes the
// `zwlr_layer_shell_v1` global being removed. Hidden from the public header
// so external code can't synthesise the event; the only legitimate caller is
// `LayerShellIntegration::registryRemoveHandler`.
void fireCompositorLost()
{
    Broadcaster::instance().fire();
}

} // namespace PhosphorWayland
