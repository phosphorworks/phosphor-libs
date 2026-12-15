// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorLayer/ILayerShellTransport.h>

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace PhosphorLayer {

Q_DECLARE_LOGGING_CATEGORY(lcPhosphorLayer)

/**
 * Shared scaffolding for transport classes that need to broadcast
 * compositor-lost to a registered callback list. Thread-safe; callbacks
 * are invoked OUTSIDE the mutex so a callback that re-registers (or
 * otherwise re-enters the transport) can't deadlock. Once fired, future
 * addCallback() invocations fire immediately so late registrants still
 * see the event.
 *
 * Stores cookies and callbacks in parallel arrays (SoA).
 * removeCallback() scans contiguous 8-byte cookies, removes matches with
 * swap-and-pop, and destroys the removed callback outside m_mutex.
 */
class CompositorLostBroadcaster
{
public:
    using Callback = ILayerShellTransport::CompositorLostCallback;
    using Cookie = ILayerShellTransport::CompositorLostCookie;

    ~CompositorLostBroadcaster()
    {
        clear();
    }

    /// Drain all registered callbacks under the lock and destroy them outside
    /// m_mutex so a callback destructor that re-enters removeCallback() cannot
    /// deadlock. Transport destructors call this before destroying m_impl.
    void clear()
    {
        std::vector<Callback> leftover;
        {
            QMutexLocker lock(&m_mutex);
            m_cookies.clear();
            leftover.swap(m_callbacks);
        }
    }

    /// Register a callback. Returns a non-zero cookie; 0 indicates the
    /// callback was rejected (null). If fire() has already run, the
    /// callback is invoked immediately (outside the mutex) and the cookie
    /// is still valid-but-inert — passing it to @ref removeCallback is a
    /// harmless no-op. Cookies are monotonically assigned and never
    /// reused within a single broadcaster.
    [[nodiscard]] Cookie addCallback(Callback cb)
    {
        if (!cb) {
            return 0;
        }
        Cookie cookie;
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

    /// Remove a previously-registered callback. No-op for unknown cookies
    /// (including 0 and cookies whose callbacks have already fired).
    void removeCallback(Cookie cookie)
    {
        if (cookie == 0) {
            return;
        }
        Callback removed;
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

    /// Fire every registered callback exactly once. Idempotent.
    void fire()
    {
        std::vector<Callback> snapshot;
        {
            QMutexLocker lock(&m_mutex);
            if (m_fired) {
                return;
            }
            m_fired = true;
            m_cookies.clear();
            snapshot.swap(m_callbacks);
        }
        // Invoke outside the mutex so callbacks that call back into the
        // transport (or any code that acquires another lock) can't
        // deadlock on re-entry.
        for (const auto& cb : snapshot) {
            if (cb) {
                cb();
            }
        }
    }

    /// Hook QGuiApplication::aboutToQuit to fire(). Returns the
    /// connection handle so the caller can disconnect in its dtor. Safe
    /// to call with `qGuiApp == nullptr` (returns an empty Connection).
    QMetaObject::Connection hookAboutToQuit()
    {
        if (auto* app = qGuiApp) {
            return QObject::connect(app, &QGuiApplication::aboutToQuit, [this] {
                fire();
            });
        }
        return {};
    }

private:
    QMutex m_mutex;
    std::vector<Cookie> m_cookies;
    std::vector<Callback> m_callbacks;
    Cookie m_nextCookie = 0;
    bool m_fired = false;
};

} // namespace PhosphorLayer
