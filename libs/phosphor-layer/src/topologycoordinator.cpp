// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayer/ILayerShellTransport.h>
#include <PhosphorLayer/IScreenProvider.h>
#include <PhosphorLayer/TopologyCoordinator.h>

#include "internal.h"

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace PhosphorLayer {

class TopologyCoordinator::Impl
{
public:
    Impl(TopologyCoordinator* q, IScreenProvider* screens, ILayerShellTransport* transport, TopologyConfig cfg)
        : m_q(q)
        , m_screens(screens)
        , m_transport(transport)
        , m_cfg(cfg)
    {
        m_debounceTimer.setSingleShot(true);
        if (cfg.debounceMs < 0) {
            qCWarning(lcPhosphorLayer) << "TopologyCoordinator: negative debounceMs" << cfg.debounceMs
                                       << "— clamping to 0";
        }
        m_debounceTimer.setInterval(qMax(0, cfg.debounceMs));
        QObject::connect(&m_debounceTimer, &QTimer::timeout, q, [this] {
            fireSync();
        });

        if (m_screens) {
            if (auto* n = m_screens->notifier()) {
                QObject::connect(n, &ScreenProviderNotifier::screensChanged, q, [this] {
                    onScreensChangedFromProvider();
                });
            } else {
                qCWarning(lcPhosphorLayer)
                    << "TopologyCoordinator: IScreenProvider::notifier() returned nullptr; topology response disabled";
            }
        }

        if (m_transport) {
            // Callback runs on the Wayland dispatch thread (not the GUI
            // thread). Marshal unconditionally to qApp — QPointer is NOT
            // thread-safe for reads concurrent with GUI-thread destruction,
            // so testing it here would race. Liveness check happens in the
            // GUI-thread lambda under QPointer's documented single-thread
            // invariant. The removeCompositorLostCallback in ~Impl severs
            // the subscription before ~TopologyCoordinator returns, so any
            // already-queued invocation with a stale raw pointer is safe
            // because `qp` is re-captured here by value and the auto-null
            // happens on ~QObject (GUI thread), which cannot race with a
            // callback that has already transitioned to GUI-thread context.
            QPointer<TopologyCoordinator> qp = m_q;
            m_compositorLostCookie = m_transport->addCompositorLostCallback([qp]() mutable {
                QMetaObject::invokeMethod(
                    qApp,
                    [qp]() {
                        if (!qp) {
                            return;
                        }
                        Q_EMIT qp->compositorRestarted();
                    },
                    Qt::QueuedConnection);
            });
        }
    }

    ~Impl()
    {
        shutdown();
    }

    void shutdown()
    {
        // Stop the debounce timer eagerly so no new fireSync() starts during teardown.
        m_debounceTimer.stop();

        // Unsubscribe before destruction so the broadcaster does not invoke a
        // stale lambda after aboutToQuit fires.
        if (m_transport && m_compositorLostCookie != 0) {
            const auto cookie = m_compositorLostCookie;
            m_compositorLostCookie = 0;
            m_transport->removeCompositorLostCallback(cookie);
        }

        // Drain callbacks into local vectors after clearing index arrays so any
        // callback destructor re-entering detachSyncCallback() observes empty,
        // consistent state.
        std::vector<SyncCallback> leftover;
        std::vector<SyncCallback> leftoverPending;
        m_ids.clear();
        m_alive.clear();
        m_deadCount = 0;
        leftover.swap(m_callbacks);
        m_pendingIds.clear();
        leftoverPending.swap(m_pendingCallbacks);
    }

    void onScreensChangedFromProvider()
    {
        if (m_cfg.debugLogDiffs) {
            qCDebug(lcPhosphorLayer) << "TopologyCoordinator: screensChanged from provider, debouncing"
                                     << m_cfg.debounceMs << "ms";
        }
        if (!m_debouncing) {
            m_debouncing = true;
            Q_EMIT m_q->screensChanging();
        }
        m_debounceTimer.start();
    }

    CallbackId attach(SyncCallback cb)
    {
        const CallbackId id = m_nextId++;
        if (!cb) {
            return id;
        }
        if (m_fireDepth > 0) {
            if (m_pendingIds.size() == m_pendingIds.capacity()
                || m_pendingCallbacks.size() == m_pendingCallbacks.capacity()) {
                const std::size_t curCap = std::max(m_pendingIds.capacity(), m_pendingCallbacks.capacity());
                const std::size_t nextCap = curCap == 0 ? 4 : curCap * 2;
                m_pendingIds.reserve(nextCap);
                m_pendingCallbacks.reserve(nextCap);
            }
            m_pendingIds.push_back(id);
            m_pendingCallbacks.push_back(std::move(cb));
            return id;
        }
        appendActive(id, std::move(cb));
        return id;
    }

    void detach(CallbackId id)
    {
        if (id == 0) {
            return;
        }
        const auto it = std::lower_bound(m_ids.begin(), m_ids.end(), id);
        if (it != m_ids.end() && *it == id) {
            const std::size_t idx = static_cast<std::size_t>(it - m_ids.begin());
            if (m_alive[idx] == 0) {
                return;
            }
            m_alive[idx] = 0;
            ++m_deadCount;
            if (m_fireDepth > 0) {
                return;
            }
            // Swap the callback out before compacting so a re-entrant destructor
            // observes consistent array state and runs immediately on detach.
            SyncCallback removed;
            removed.swap(m_callbacks[idx]);
            if (m_deadCount == m_ids.size()) {
                m_ids.clear();
                m_callbacks.clear();
                m_alive.clear();
                m_deadCount = 0;
            } else if (m_ids.size() >= 16 && m_deadCount * 2 >= m_ids.size()) {
                compactDeadEntries();
            }
            return;
        }
        if (!m_pendingIds.empty()) {
            const auto pit = std::lower_bound(m_pendingIds.begin(), m_pendingIds.end(), id);
            if (pit != m_pendingIds.end() && *pit == id) {
                const std::size_t pidx = static_cast<std::size_t>(pit - m_pendingIds.begin());
                SyncCallback removed;
                removed.swap(m_pendingCallbacks[pidx]);
                m_pendingIds.erase(pit);
                m_pendingCallbacks.erase(m_pendingCallbacks.begin() + static_cast<std::ptrdiff_t>(pidx));
            }
        }
    }

    void fireSync()
    {
        m_debouncing = false;
        if (m_cfg.debugLogDiffs) {
            qCDebug(lcPhosphorLayer) << "TopologyCoordinator: firing" << (m_ids.size() - m_deadCount)
                                     << "sync callbacks";
        }
        // Iterate the dense sorted arrays in place without copying.
        // Callbacks attached during fireSync() queue in m_pending* so m_callbacks
        // cannot reallocate mid-loop and new callbacks wait for the next cycle.
        // Callbacks detached during fireSync() flip m_alive[i] to 0 and compact
        // after the loop so a self-detaching callback keeps its captures valid.
        const QPointer<TopologyCoordinator> alive(m_q);
        ++m_fireDepth;
        const std::size_t count = m_ids.size();
        for (std::size_t i = 0; i < count; ++i) {
            if (!alive) {
                return;
            }
            if (m_alive[i] != 0 && m_callbacks[i]) {
                // Swap the executing callback onto the stack without copying so
                // its captures remain valid even if the callback destroys this
                // TopologyCoordinator before returning.
                SyncCallback current;
                current.swap(m_callbacks[i]);
                current();
                if (!alive) {
                    return;
                }
                current.swap(m_callbacks[i]);
            }
        }
        if (!alive) {
            return;
        }
        --m_fireDepth;
        if (m_fireDepth == 0) {
            finishFireCleanup();
        }
        if (alive) {
            Q_EMIT m_q->screensChanged();
        }
    }

    void appendActive(CallbackId id, SyncCallback cb)
    {
        if (m_ids.size() == m_ids.capacity() || m_callbacks.size() == m_callbacks.capacity()
            || m_alive.size() == m_alive.capacity()) {
            const std::size_t curCap = std::max({m_ids.capacity(), m_callbacks.capacity(), m_alive.capacity()});
            const std::size_t nextCap = curCap == 0 ? 4 : curCap * 2;
            m_ids.reserve(nextCap);
            m_callbacks.reserve(nextCap);
            m_alive.reserve(nextCap);
        }
        m_ids.push_back(id);
        m_callbacks.push_back(std::move(cb));
        m_alive.push_back(1);
    }

    void compactDeadEntries(std::vector<SyncCallback>* retiredOut = nullptr)
    {
        std::size_t write = 0;
        const std::size_t n = m_ids.size();
        for (std::size_t read = 0; read < n; ++read) {
            if (m_alive[read] != 0) {
                if (write != read) {
                    m_ids[write] = m_ids[read];
                    m_callbacks[write] = std::move(m_callbacks[read]);
                    m_alive[write] = 1;
                }
                ++write;
            } else if (retiredOut && m_callbacks[read]) {
                retiredOut->push_back(std::move(m_callbacks[read]));
            }
        }
        m_ids.resize(write);
        m_callbacks.resize(write);
        m_alive.resize(write);
        m_deadCount = 0;
    }

    void finishFireCleanup()
    {
        std::vector<SyncCallback> retired;
        if (m_deadCount > 0) {
            compactDeadEntries(&retired);
        }
        if (!m_pendingIds.empty()) {
            const std::size_t pendingCount = m_pendingIds.size();
            const std::size_t needed = m_ids.size() + pendingCount;
            if (needed > m_ids.capacity() || needed > m_callbacks.capacity() || needed > m_alive.capacity()) {
                const std::size_t curCap = std::max({m_ids.capacity(), m_callbacks.capacity(), m_alive.capacity()});
                const std::size_t nextCap = std::max(needed, curCap == 0 ? std::size_t{4} : curCap * 2);
                m_ids.reserve(nextCap);
                m_callbacks.reserve(nextCap);
                m_alive.reserve(nextCap);
            }
            for (std::size_t i = 0; i < pendingCount; ++i) {
                m_ids.push_back(m_pendingIds[i]);
                m_callbacks.push_back(std::move(m_pendingCallbacks[i]));
                m_alive.push_back(1);
            }
            m_pendingIds.clear();
            m_pendingCallbacks.clear();
        }
        // retired destructs here after all arrays are consistent.
    }

    TopologyCoordinator* const m_q;
    IScreenProvider* m_screens;
    ILayerShellTransport* m_transport;
    TopologyConfig m_cfg;

    QTimer m_debounceTimer;
    bool m_debouncing = false;
    int m_fireDepth = 0;
    std::size_t m_deadCount = 0;

    CallbackId m_nextId = 1;
    // Dense sorted parallel SoA arrays ordered by monotonic CallbackId.
    // Preserves registration order without red-black tree nodes or fireSync() copies.
    std::vector<CallbackId> m_ids;
    std::vector<SyncCallback> m_callbacks;
    std::vector<std::uint8_t> m_alive;
    std::vector<CallbackId> m_pendingIds;
    std::vector<SyncCallback> m_pendingCallbacks;

    ILayerShellTransport::CompositorLostCookie m_compositorLostCookie = 0;
};

TopologyCoordinator::TopologyCoordinator(IScreenProvider* screens, ILayerShellTransport* transport, TopologyConfig cfg,
                                         QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>(this, screens, transport, cfg))
{
}

TopologyCoordinator::~TopologyCoordinator()
{
    // Drain callbacks while m_impl is still alive so callback destructors
    // re-entering detachSyncCallback() see valid m_impl state.
    m_impl->shutdown();
}

TopologyCoordinator::CallbackId TopologyCoordinator::attachSyncCallback(SyncCallback cb)
{
    return m_impl->attach(std::move(cb));
}

void TopologyCoordinator::detachSyncCallback(CallbackId id)
{
    m_impl->detach(id);
}

} // namespace PhosphorLayer
