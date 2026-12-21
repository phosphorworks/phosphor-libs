// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ExtForeignToplevelList.h>

#include "qpa/ext_foreign_toplevel_list_protocol.h"
#include "qtwaylanddisplay_internal.h"
#include "waylandconnectionstate_internal.h"

#include <QHash>
#include <QLoggingCategory>
#include <QPointer>
#include <QThread>

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(lcExtForeignToplevel, "phosphorwayland.extforeigntoplevel")

namespace PhosphorWayland {

namespace {

constexpr uint32_t kMaxToplevelListVersion = 1;

struct AdvertisedGlobal
{
    uint32_t name = 0;
    uint32_t version = 0;
};

} // namespace

// =====================================================================
// ExtForeignToplevelHandle::Private
// =====================================================================

class ExtForeignToplevelHandle::Private
{
public:
    enum DirtyFlag : uint8_t {
        DirtyNone = 0,
        DirtyIdentifier = 1u << 0,
        DirtyTitle = 1u << 1,
        DirtyAppId = 1u << 2,
    };

    ExtForeignToplevelHandle* owner = nullptr;
    QPointer<ExtForeignToplevelList> list;
    std::shared_ptr<WaylandConnectionState> connection;
    struct ext_foreign_toplevel_handle_v1* handle = nullptr;

    QString identifier;
    QString title;
    QString appId;

    QString pendingIdentifier;
    QString pendingTitle;
    QString pendingAppId;
    uint8_t dirtyFlags = DirtyNone;

    bool initialized = false;
    bool closed = false;

    void destroyProxy(bool sendDestroy) noexcept
    {
        if (!handle) {
            return;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(handle), nullptr);
        if (sendDestroy && (!connection || !connection->closed)) {
            ext_foreign_toplevel_handle_v1_destroy(handle);
        }
        handle = nullptr;
    }

    static void handleClosed(void* data, struct ext_foreign_toplevel_handle_v1*);
    static void handleDone(void* data, struct ext_foreign_toplevel_handle_v1*);

    static void handleTitle(void* data, struct ext_foreign_toplevel_handle_v1*, const char* rawTitle)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->closed) {
            return;
        }
        self->pendingTitle = rawTitle ? QString::fromUtf8(rawTitle) : QString();
        self->dirtyFlags |= DirtyTitle;
    }

    static void handleAppId(void* data, struct ext_foreign_toplevel_handle_v1*, const char* rawAppId)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->closed) {
            return;
        }
        self->pendingAppId = rawAppId ? QString::fromUtf8(rawAppId) : QString();
        self->dirtyFlags |= DirtyAppId;
    }

    static void handleIdentifier(void* data, struct ext_foreign_toplevel_handle_v1*, const char* rawIdentifier)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->closed) {
            return;
        }
        self->pendingIdentifier = rawIdentifier ? QString::fromUtf8(rawIdentifier) : QString();
        self->dirtyFlags |= DirtyIdentifier;
    }

    static constexpr struct ext_foreign_toplevel_handle_v1_listener s_handleListener = {
        .closed = &handleClosed,
        .done = &handleDone,
        .title = &handleTitle,
        .app_id = &handleAppId,
        .identifier = &handleIdentifier,
    };
};

// =====================================================================
// ExtForeignToplevelList::Private
// =====================================================================

class ExtForeignToplevelList::Private
{
public:
    ExtForeignToplevelList* owner = nullptr;
    QPointer<QtWaylandClient::QWaylandDisplay> qtDisplay;
    std::shared_ptr<WaylandConnectionState> connection;
    struct wl_registry* registry = nullptr;
    bool ownsRegistry = false;

    std::vector<AdvertisedGlobal> advertised;
    struct ext_foreign_toplevel_list_v1* listProxy = nullptr;
    uint32_t listName = 0;

    bool stopping = false;
    bool finished = false;
    bool reportedAvailable = false;
    bool suppressAvailableSignal = false;

    QList<QPointer<ExtForeignToplevelHandle>> pendingHandles;
    QList<QPointer<ExtForeignToplevelHandle>> toplevelList;
    QHash<QString, QPointer<ExtForeignToplevelHandle>> byIdentifier;

    [[nodiscard]] bool isCurrentlyAvailable() const noexcept
    {
        return listProxy != nullptr && !finished;
    }

    void reportAvailability()
    {
        const bool now = isCurrentlyAvailable();
        if (now == reportedAvailable) {
            return;
        }
        reportedAvailable = now;
        if (suppressAvailableSignal) {
            return;
        }
        QPointer<ExtForeignToplevelList> guard(owner);
        if (guard) {
            Q_EMIT guard->availableChanged(now);
        }
    }

    void removePending(ExtForeignToplevelHandle* handle)
    {
        pendingHandles.removeIf([handle](const QPointer<ExtForeignToplevelHandle>& entry) {
            return !entry || entry.data() == handle;
        });
    }

    void publishHandle(ExtForeignToplevelHandle* handle)
    {
        removePending(handle);
        if (!handle) {
            return;
        }
        toplevelList.append(QPointer<ExtForeignToplevelHandle>(handle));
        if (!handle->d->identifier.isEmpty()) {
            byIdentifier.insert(handle->d->identifier, QPointer<ExtForeignToplevelHandle>(handle));
        }
    }

    void removePublished(ExtForeignToplevelHandle* handle)
    {
        if (!handle) {
            return;
        }
        toplevelList.removeIf([handle](const QPointer<ExtForeignToplevelHandle>& entry) {
            return !entry || entry.data() == handle;
        });
        if (!handle->d->identifier.isEmpty()) {
            const auto it = byIdentifier.find(handle->d->identifier);
            if (it != byIdentifier.end() && it.value().data() == handle) {
                byIdentifier.erase(it);
            }
        }
    }

    /// Tear down every handle proxy child-before-parent, clear containers, and
    /// return the snapshot of previously published handles for signal delivery.
    [[nodiscard]] QList<QPointer<ExtForeignToplevelHandle>> takeAndCloseAllHandles(bool sendDestroy, bool deletePending)
    {
        QList<QPointer<ExtForeignToplevelHandle>> pendingSnapshot = std::exchange(pendingHandles, {});
        QList<QPointer<ExtForeignToplevelHandle>> publishedSnapshot = std::exchange(toplevelList, {});
        byIdentifier.clear();

        for (const auto& entry : std::as_const(pendingSnapshot)) {
            if (!entry) {
                continue;
            }
            entry->d->closed = true;
            entry->d->destroyProxy(sendDestroy);
            if (deletePending) {
                entry->deleteLater();
            }
        }

        for (const auto& entry : std::as_const(publishedSnapshot)) {
            if (!entry) {
                continue;
            }
            entry->d->closed = true;
            entry->d->destroyProxy(sendDestroy);
        }

        return publishedSnapshot;
    }

    static void notifyClosedHandles(QPointer<ExtForeignToplevelList> listGuard,
                                    const QList<QPointer<ExtForeignToplevelHandle>>& publishedSnapshot)
    {
        for (const auto& entry : publishedSnapshot) {
            if (!entry) {
                continue;
            }
            Q_EMIT entry->closedChanged();
            if (listGuard && entry) {
                Q_EMIT listGuard->toplevelRemoved(entry.data());
            }
            if (entry) {
                entry->deleteLater();
            }
        }
    }

    void destroyListProxy(bool sendDestroy) noexcept
    {
        if (!listProxy) {
            return;
        }
        wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(listProxy), nullptr);
        if (sendDestroy && (!connection || !connection->closed)) {
            ext_foreign_toplevel_list_v1_destroy(listProxy);
        }
        listProxy = nullptr;
        listName = 0;
    }

    /// Bind the first queued global when no list proxy is bound.
    /// Returns true if `finished` transitioned from true to false.
    bool bindAdvertised()
    {
        if (listProxy || !registry || advertised.empty() || (connection && connection->closed)) {
            return false;
        }
        const AdvertisedGlobal global = advertised.front();
        const uint32_t bindVersion = std::min(global.version, kMaxToplevelListVersion);
        listProxy = static_cast<struct ext_foreign_toplevel_list_v1*>(
            wl_registry_bind(registry, global.name, &ext_foreign_toplevel_list_v1_interface, bindVersion));
        if (!listProxy) {
            qCWarning(lcExtForeignToplevel) << "Failed to bind ext_foreign_toplevel_list_v1";
            return false;
        }
        listName = global.name;
        stopping = false;
        const bool wasFinished = finished;
        finished = false;
        ext_foreign_toplevel_list_v1_add_listener(listProxy, &s_listListener, this);
        qCDebug(lcExtForeignToplevel).nospace() << "Bound ext_foreign_toplevel_list_v1 v" << bindVersion;
        return wasFinished;
    }

    void bindGlobal(struct wl_registry* reg, uint32_t name, const char* interface, uint32_t version)
    {
        if (!reg || !interface || version == 0
            || std::strcmp(interface, ext_foreign_toplevel_list_v1_interface.name) != 0) {
            return;
        }
        const auto existing = std::find_if(advertised.begin(), advertised.end(), [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });
        if (existing == advertised.end()) {
            advertised.push_back(AdvertisedGlobal{name, version});
        }
        if (!ownsRegistry) {
            registry = reg;
        }
        if (listProxy) {
            return;
        }
        const bool wasFinished = bindAdvertised();
        if (!listProxy) {
            return;
        }
        if (connection) {
            connection->flush();
        }

        QPointer<ExtForeignToplevelList> guard(owner);
        if (wasFinished && !suppressAvailableSignal && guard) {
            Q_EMIT guard->finishedChanged();
        }
        if (guard) {
            guard->d->reportAvailability();
        }
    }

    void handleGlobalRemoval(uint32_t name)
    {
        std::erase_if(advertised, [name](const AdvertisedGlobal& g) {
            return g.name == name;
        });
        if (!listProxy || name != listName) {
            return;
        }
        qCDebug(lcExtForeignToplevel) << "ext_foreign_toplevel_list_v1 global removed";
        const bool sendDestroy = !connection || !connection->closed;
        // Destroy child handles before destroying the list proxy and before emitting signals.
        const auto published = takeAndCloseAllHandles(sendDestroy, true);
        destroyListProxy(sendDestroy);
        const bool wasFinished = bindAdvertised();
        if (sendDestroy && connection) {
            connection->flush();
        }

        QPointer<ExtForeignToplevelList> guard(owner);
        notifyClosedHandles(guard, published);
        if (wasFinished && !suppressAvailableSignal && guard) {
            Q_EMIT guard->finishedChanged();
        }
        if (guard) {
            guard->d->reportAvailability();
        }
    }

    void abandonConnection(bool notify)
    {
        auto oldConn = connection;
        QPointer<ExtForeignToplevelList> guard(owner);

        // Clear all proxies and manager state before notifying child callbacks.
        const auto published = takeAndCloseAllHandles(false, notify);
        destroyListProxy(false);
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
        }
        registry = nullptr;
        ownsRegistry = false;
        stopping = false;
        advertised.clear();

        if (oldConn) {
            oldConn->markClosed();
        }
        if (!notify || !guard) {
            return;
        }
        notifyClosedHandles(guard, published);
        if (guard) {
            guard->d->reportAvailability();
        }
    }

    void teardown(bool notify)
    {
        const bool sendDestroy = connection && !connection->closed;
        // Destroy all child handles before destroying the list object.
        const auto published = takeAndCloseAllHandles(sendDestroy, notify);
        destroyListProxy(sendDestroy);
        if (registry && ownsRegistry) {
            wl_proxy_set_user_data(reinterpret_cast<struct wl_proxy*>(registry), nullptr);
            if (sendDestroy) {
                wl_registry_destroy(registry);
            }
        }
        registry = nullptr;
        ownsRegistry = false;
        advertised.clear();
        if (sendDestroy && connection) {
            connection->flush();
        }
        if (connection) {
            connection->display = nullptr;
        }
        if (!notify) {
            return;
        }
        QPointer<ExtForeignToplevelList> guard(owner);
        notifyClosedHandles(guard, published);
        if (guard) {
            guard->d->reportAvailability();
        }
    }

    static void handleGlobal(void* data, struct wl_registry* reg, uint32_t name, const char* interface,
                             uint32_t version)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->bindGlobal(reg, name, interface, version);
    }

    static void handleGlobalRemove(void* data, struct wl_registry*, uint32_t name)
    {
        if (!data) {
            return;
        }
        static_cast<Private*>(data)->handleGlobalRemoval(name);
    }

    static void handleToplevel(void* data, struct ext_foreign_toplevel_list_v1*,
                               struct ext_foreign_toplevel_handle_v1* rawHandle)
    {
        if (!data) {
            ext_foreign_toplevel_handle_v1_destroy(rawHandle);
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopping || self->finished) {
            ext_foreign_toplevel_handle_v1_destroy(rawHandle);
            return;
        }

        auto p = std::make_unique<ExtForeignToplevelHandle::Private>();
        ExtForeignToplevelHandle::Private* raw = p.get();
        auto* handle = new ExtForeignToplevelHandle(std::move(p));
        handle->setParent(self->owner);
        raw->owner = handle;
        raw->list = self->owner;
        raw->connection = self->connection;
        raw->handle = rawHandle;

        ext_foreign_toplevel_handle_v1_add_listener(rawHandle, &ExtForeignToplevelHandle::Private::s_handleListener,
                                                    raw);
        self->pendingHandles.append(QPointer<ExtForeignToplevelHandle>(handle));
    }

    static void handleFinished(void* data, struct ext_foreign_toplevel_list_v1*)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        const bool wasFinished = self->finished;
        self->finished = true;
        self->stopping = false;
        const uint32_t finishedName = self->listName;
        std::erase_if(self->advertised, [finishedName](const AdvertisedGlobal& g) {
            return g.name == finishedName;
        });
        self->destroyListProxy(true);
        if (self->connection) {
            self->connection->flush();
        }

        QPointer<ExtForeignToplevelList> guard(self->owner);
        self->reportAvailability();
        if (!wasFinished && guard) {
            Q_EMIT guard->finishedChanged();
        }
        if (guard) {
            Q_EMIT guard->finished();
        }
    }

    static constexpr struct wl_registry_listener s_registryListener = {
        .global = &handleGlobal,
        .global_remove = &handleGlobalRemove,
    };

    static constexpr struct ext_foreign_toplevel_list_v1_listener s_listListener = {
        .toplevel = &handleToplevel,
        .finished = &handleFinished,
    };
};

// =====================================================================
// Cross-class handlers
// =====================================================================

std::shared_ptr<WaylandConnectionState> extForeignToplevelHandleConnection(const ExtForeignToplevelHandle& handle)
{
    return handle.d ? handle.d->connection : nullptr;
}

void ExtForeignToplevelHandle::Private::handleDone(void* data, struct ext_foreign_toplevel_handle_v1*)
{
    if (!data) {
        return;
    }
    auto* self = static_cast<Private*>(data);
    if (self->closed) {
        return;
    }

    QPointer<ExtForeignToplevelHandle> ownerGuard(self->owner);
    QPointer<ExtForeignToplevelList> listGuard = self->list;

    if (!self->initialized) {
        if ((self->dirtyFlags & DirtyIdentifier) != 0) {
            self->identifier = self->pendingIdentifier;
        }
        if ((self->dirtyFlags & DirtyTitle) != 0) {
            self->title = self->pendingTitle;
        }
        if ((self->dirtyFlags & DirtyAppId) != 0) {
            self->appId = self->pendingAppId;
        }
        self->dirtyFlags = DirtyNone;
        self->initialized = true;

        if (listGuard) {
            listGuard->d->publishHandle(self->owner);
            if (ownerGuard) {
                Q_EMIT listGuard->toplevelAdded(ownerGuard.data());
            }
        }
        return;
    }

    // Apply every dirty field atomically before emitting signals so any slot
    // observes the complete committed batch.
    const bool idChanged = (self->dirtyFlags & DirtyIdentifier) != 0 && self->identifier != self->pendingIdentifier;
    const bool titleChanged = (self->dirtyFlags & DirtyTitle) != 0 && self->title != self->pendingTitle;
    const bool appIdChanged = (self->dirtyFlags & DirtyAppId) != 0 && self->appId != self->pendingAppId;
    const QString oldIdentifier = self->identifier;

    if (idChanged) {
        self->identifier = self->pendingIdentifier;
    }
    if (titleChanged) {
        self->title = self->pendingTitle;
    }
    if (appIdChanged) {
        self->appId = self->pendingAppId;
    }
    self->dirtyFlags = DirtyNone;

    if (idChanged && listGuard) {
        if (!oldIdentifier.isEmpty()) {
            const auto it = listGuard->d->byIdentifier.find(oldIdentifier);
            if (it != listGuard->d->byIdentifier.end() && it.value().data() == self->owner) {
                listGuard->d->byIdentifier.erase(it);
            }
        }
        if (!self->identifier.isEmpty()) {
            listGuard->d->byIdentifier.insert(self->identifier, ownerGuard);
        }
    }

    if (idChanged && ownerGuard) {
        Q_EMIT ownerGuard->identifierChanged();
    }
    if (titleChanged && ownerGuard) {
        Q_EMIT ownerGuard->titleChanged();
    }
    if (appIdChanged && ownerGuard) {
        Q_EMIT ownerGuard->appIdChanged();
    }
    if (ownerGuard) {
        Q_EMIT ownerGuard->done();
    }
}

void ExtForeignToplevelHandle::Private::handleClosed(void* data, struct ext_foreign_toplevel_handle_v1*)
{
    if (!data) {
        return;
    }
    auto* self = static_cast<Private*>(data);
    if (self->closed) {
        return;
    }

    QPointer<ExtForeignToplevelHandle> ownerGuard(self->owner);
    QPointer<ExtForeignToplevelList> listGuard = self->list;
    const bool wasInitialized = self->initialized;

    self->closed = true;
    self->destroyProxy(true);
    if (self->connection) {
        self->connection->flush();
    }

    if (!wasInitialized) {
        if (listGuard) {
            listGuard->d->removePending(self->owner);
        }
        if (ownerGuard) {
            ownerGuard->deleteLater();
        }
        return;
    }

    if (listGuard) {
        listGuard->d->removePublished(self->owner);
    }
    if (ownerGuard) {
        Q_EMIT ownerGuard->closedChanged();
    }
    if (listGuard && ownerGuard) {
        Q_EMIT listGuard->toplevelRemoved(ownerGuard.data());
    }
    if (ownerGuard) {
        ownerGuard->deleteLater();
    }
}

// =====================================================================
// ExtForeignToplevelHandle
// =====================================================================

ExtForeignToplevelHandle::ExtForeignToplevelHandle(std::unique_ptr<Private> p)
    : QObject(nullptr)
    , d(std::move(p))
{
}

ExtForeignToplevelHandle::~ExtForeignToplevelHandle()
{
    d->destroyProxy(true);
}

QString ExtForeignToplevelHandle::identifier() const
{
    return d->identifier;
}

QString ExtForeignToplevelHandle::title() const
{
    return d->title;
}

QString ExtForeignToplevelHandle::appId() const
{
    return d->appId;
}

bool ExtForeignToplevelHandle::isClosed() const
{
    return d->closed;
}

struct ext_foreign_toplevel_handle_v1* ExtForeignToplevelHandle::rawHandle() const
{
    if (d->closed || (d->connection && d->connection->closed)) {
        return nullptr;
    }
    return d->handle;
}

// =====================================================================
// ExtForeignToplevelList
// =====================================================================

ExtForeignToplevelList::ExtForeignToplevelList(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;

    QtWaylandClient::QWaylandDisplay* qtDisplay = qtWaylandDisplay();
    if (qtDisplay) {
        const bool onGuiThread = QThread::currentThread() == qtDisplay->thread();
        Q_ASSERT_X(onGuiThread, "ExtForeignToplevelList", "construct on the GUI thread");
        if (!onGuiThread) {
            qCWarning(lcExtForeignToplevel) << "ExtForeignToplevelList constructed off the GUI thread stays inert";
            qtDisplay = nullptr;
        }
    }
    if (!qtDisplay) {
        qCDebug(lcExtForeignToplevel) << "No Wayland display. ExtForeignToplevelList stays inert";
        return;
    }

    d->qtDisplay = qtDisplay;
    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = qtDisplay->wl_display();

    const auto onGlobalAdded = [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
        if (!d->qtDisplay) {
            return;
        }
        struct wl_display* currentDisplay = d->qtDisplay->wl_display();
        if (!currentDisplay) {
            return;
        }
        if (d->connection && (d->connection->closed || d->connection->display != currentDisplay)) {
            QPointer<ExtForeignToplevelList> self(this);
            d->abandonConnection(true);
            if (!self || !d->qtDisplay) {
                return;
            }
            d->connection = std::make_shared<WaylandConnectionState>();
            d->connection->display = currentDisplay;
            trackQtDisplayClose(d->qtDisplay.data(), d->connection);
        }
        d->bindGlobal(global.registry, global.id, global.interface.toLatin1().constData(), global.version);
    };

    d->suppressAvailableSignal = true;
    const auto globals = qtDisplay->globals();
    for (const auto& global : globals) {
        onGlobalAdded(global);
    }
    d->suppressAvailableSignal = false;

    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalAdded, this, onGlobalAdded);
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalRemoved, this,
            [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
                if (d->connection
                    && (d->connection->closed
                        || (d->connection->display && wl_display_get_error(d->connection->display) != 0))) {
                    d->abandonConnection(true);
                    return;
                }
                d->handleGlobalRemoval(global.id);
            });
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::connected, this, [this] {
        if (d->qtDisplay && d->connection
            && (d->connection->closed || d->connection->display != d->qtDisplay->wl_display())) {
            d->abandonConnection(true);
        }
    });
    connect(qtDisplay, &QObject::destroyed, this, [this] {
        d->qtDisplay = nullptr;
        d->abandonConnection(true);
    });
    trackQtDisplayClose(qtDisplay, d->connection);
}

ExtForeignToplevelList::ExtForeignToplevelList(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    if (!display) {
        qCDebug(lcExtForeignToplevel) << "No Wayland display. ExtForeignToplevelList stays inert";
        return;
    }

    d->connection = std::make_shared<WaylandConnectionState>();
    d->connection->display = display;
    d->registry = wl_display_get_registry(display);
    if (!d->registry) {
        qCWarning(lcExtForeignToplevel) << "Failed to acquire wl_registry for ExtForeignToplevelList";
        d->connection->display = nullptr;
        return;
    }
    d->ownsRegistry = true;
    wl_registry_add_listener(d->registry, &Private::s_registryListener, d.get());
    d->connection->flush();
}

ExtForeignToplevelList::~ExtForeignToplevelList()
{
    d->teardown(false);
}

bool ExtForeignToplevelList::isAvailable() const
{
    return d->isCurrentlyAvailable();
}

bool ExtForeignToplevelList::isFinished() const
{
    return d->finished;
}

QList<ExtForeignToplevelHandle*> ExtForeignToplevelList::toplevels() const
{
    QList<ExtForeignToplevelHandle*> result;
    result.reserve(d->toplevelList.size());
    for (const auto& entry : std::as_const(d->toplevelList)) {
        if (entry && !entry->isClosed()) {
            result.append(entry.data());
        }
    }
    return result;
}

ExtForeignToplevelHandle* ExtForeignToplevelList::findByIdentifier(const QString& identifier) const
{
    if (identifier.isEmpty()) {
        return nullptr;
    }
    const auto it = d->byIdentifier.constFind(identifier);
    if (it == d->byIdentifier.constEnd() || !it.value() || it.value()->isClosed()) {
        return nullptr;
    }
    return it.value().data();
}

void ExtForeignToplevelList::stop()
{
    if (d->stopping || d->finished || !d->listProxy) {
        return;
    }
    if (d->connection && d->connection->closed) {
        return;
    }
    d->stopping = true;
    ext_foreign_toplevel_list_v1_stop(d->listProxy);
    if (d->connection) {
        d->connection->flush();
    }
}

} // namespace PhosphorWayland
