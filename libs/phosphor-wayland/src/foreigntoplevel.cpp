// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/ForeignToplevel.h>
#include "qpa/layershellintegration.h"
#include "qpa/foreign_toplevel_protocol.h"

#include <QGuiApplication>
#include <QHash>
#include <QLoggingCategory>
#include <QPointer>
#include <QScreen>
#include <QVarLengthArray>
#include <QWindow>

// Private Qt Wayland: no public API gives the wl_output of a QScreen, the wl_surface of a QWindow or Qt's seats.
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>
#include <QtWaylandClient/private/qwaylandscreen_p.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>

Q_LOGGING_CATEGORY(lcForeignToplevel, "phosphorwayland.foreigntoplevel")

namespace PhosphorWayland {

// =====================================================================
// ForeignToplevel::Private
// =====================================================================

class ForeignToplevel::Private
{
public:
    enum StateFlag : uint8_t {
        StateNone = 0,
        StateMaximized = 1u << 0,
        StateMinimized = 1u << 1,
        StateActivated = 1u << 2,
        StateFullscreen = 1u << 3,
        StateClosed = 1u << 4,
    };
    enum DirtyFlag : uint8_t {
        DirtyNone = 0,
        DirtyTitle = 1u << 0,
        DirtyAppId = 1u << 1,
        DirtyState = 1u << 2,
        DirtyOutputs = 1u << 3,
        DirtyParent = 1u << 4,
    };

    ForeignToplevel* owner = nullptr;
    QPointer<ForeignToplevelManager> manager;
    struct zwlr_foreign_toplevel_handle_v1* handle = nullptr;
    uint32_t version = 1;

    // Committed state — what callers see via the property accessors.
    QString title;
    QString appId;
    QList<QPointer<QScreen>> outputs;
    QPointer<ForeignToplevel> parentToplevel;

    // Pending state collected between protocol events.
    // The protocol batches updates with a done event, so handleDone() commits pending state and emits signals.
    QString pendingTitle;
    QString pendingAppId;
    QList<QPointer<QScreen>> pendingOutputs;
    QPointer<ForeignToplevel> pendingParent;

    uint8_t stateFlags = StateNone;
    uint8_t pendingStateFlags = StateNone;
    uint8_t dirtyFlags = DirtyNone;

    static QScreen* screenForOutput(struct wl_output* output);
    static struct wl_output* outputForScreen(QScreen* screen);

    // ─── Protocol event handlers ────────────────────────────────────────
    //
    // Every handler must null-check `data`: ~ForeignToplevelManager nulls
    // the per-handle user_data via `wl_proxy_set_user_data(handle, nullptr)`
    // before destroying the handle, so any in-flight queued event for that
    // handle that hasn't dispatched yet lands here with data == nullptr.
    // Without the guard we'd dereference freed Private memory.

    static void handleTitle(void* data, struct zwlr_foreign_toplevel_handle_v1*, const char* title)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        const QString s = QString::fromUtf8(title);
        if (self->pendingTitle != s) {
            self->pendingTitle = s;
            self->dirtyFlags |= DirtyTitle;
        }
    }

    static void handleAppId(void* data, struct zwlr_foreign_toplevel_handle_v1*, const char* appId)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        const QString s = QString::fromUtf8(appId);
        if (self->pendingAppId != s) {
            self->pendingAppId = s;
            self->dirtyFlags |= DirtyAppId;
        }
    }

    static void handleOutputEnter(void* data, struct zwlr_foreign_toplevel_handle_v1*, struct wl_output* output)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        QScreen* screen = screenForOutput(output);
        if (!screen) {
            return;
        }
        // Sync pendingOutputs from current outputs on first dirty mutation
        // this batch — pending must reflect "current state + this batch's
        // changes" so a remove-only batch doesn't accidentally re-add.
        if ((self->dirtyFlags & DirtyOutputs) == 0) {
            self->pendingOutputs = self->outputs;
            self->dirtyFlags |= DirtyOutputs;
        }
        for (const auto& s : self->pendingOutputs) {
            if (s.data() == screen) {
                return; // already present
            }
        }
        self->pendingOutputs.append(QPointer<QScreen>(screen));
    }

    static void handleOutputLeave(void* data, struct zwlr_foreign_toplevel_handle_v1*, struct wl_output* output)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        QScreen* screen = screenForOutput(output);
        if (!screen) {
            return;
        }
        if ((self->dirtyFlags & DirtyOutputs) == 0) {
            self->pendingOutputs = self->outputs;
            self->dirtyFlags |= DirtyOutputs;
        }
        self->pendingOutputs.removeIf([screen](const QPointer<QScreen>& s) {
            return s.data() == screen;
        });
    }

    static void handleState(void* data, struct zwlr_foreign_toplevel_handle_v1*, struct wl_array* state)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        uint8_t nextState = StateNone;
        // Defensive: a misbehaving compositor can send a wl_array whose
        // size isn't a multiple of sizeof(uint32_t) — walk only complete
        // entries to avoid reading past the buffer end.
        if (state->size % sizeof(uint32_t) != 0) {
            qCWarning(lcForeignToplevel) << "Compositor sent malformed state array; ignoring";
            return;
        }
        const uint32_t* values = static_cast<const uint32_t*>(state->data);
        const size_t count = state->size / sizeof(uint32_t);
        for (size_t i = 0; i < count; ++i) {
            switch (values[i]) {
            case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED:
                nextState |= StateMaximized;
                break;
            case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED:
                nextState |= StateMinimized;
                break;
            case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED:
                nextState |= StateActivated;
                break;
            case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN:
                nextState |= StateFullscreen;
                break;
            default:
                break;
            }
        }
        if (nextState != self->pendingStateFlags) {
            self->pendingStateFlags = nextState;
            self->dirtyFlags |= DirtyState;
        }
    }

    static void handleParent(void* data, struct zwlr_foreign_toplevel_handle_v1*,
                             struct zwlr_foreign_toplevel_handle_v1* parent);

    static void handleClosed(void* data, struct zwlr_foreign_toplevel_handle_v1*);

    static void handleDone(void* data, struct zwlr_foreign_toplevel_handle_v1*)
    {
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        if ((self->dirtyFlags & DirtyTitle) != 0) {
            self->title = self->pendingTitle;
            self->dirtyFlags &= static_cast<uint8_t>(~DirtyTitle);
            Q_EMIT self->owner->titleChanged();
        }
        if ((self->dirtyFlags & DirtyAppId) != 0) {
            self->appId = self->pendingAppId;
            self->dirtyFlags &= static_cast<uint8_t>(~DirtyAppId);
            Q_EMIT self->owner->appIdChanged();
        }
        if ((self->dirtyFlags & DirtyState) != 0) {
            self->stateFlags = static_cast<uint8_t>((self->stateFlags & StateClosed) | self->pendingStateFlags);
            self->dirtyFlags &= static_cast<uint8_t>(~DirtyState);
            Q_EMIT self->owner->stateChanged();
        }
        if ((self->dirtyFlags & DirtyOutputs) != 0) {
            self->outputs = self->pendingOutputs;
            self->dirtyFlags &= static_cast<uint8_t>(~DirtyOutputs);
            Q_EMIT self->owner->outputsChanged();
        }
        if ((self->dirtyFlags & DirtyParent) != 0) {
            self->parentToplevel = self->pendingParent;
            self->dirtyFlags &= static_cast<uint8_t>(~DirtyParent);
            Q_EMIT self->owner->parentToplevelChanged();
        }
    }
};

// =====================================================================
// ForeignToplevelManager::Private
// =====================================================================

class ForeignToplevelManager::Private
{
public:
    ForeignToplevelManager* owner = nullptr;
    bool stopped = false;
    // Dense storage indexed by handle for O(1) CoW toplevels() snapshots and
    // O(1) swap-and-pop removal on close.
    QList<ForeignToplevel*> toplevelList;
    QList<struct zwlr_foreign_toplevel_handle_v1*> handleList;
    QHash<struct zwlr_foreign_toplevel_handle_v1*, qsizetype> indexByHandle;

    void addToplevel(struct zwlr_foreign_toplevel_handle_v1* handle, ForeignToplevel* tl)
    {
        const auto it = indexByHandle.find(handle);
        if (it != indexByHandle.end()) {
            toplevelList[it.value()] = tl;
            return;
        }
        const qsizetype idx = toplevelList.size();
        toplevelList.append(tl);
        handleList.append(handle);
        indexByHandle.insert(handle, idx);
    }

    ForeignToplevel* findToplevel(struct zwlr_foreign_toplevel_handle_v1* handle) const
    {
        const auto it = indexByHandle.constFind(handle);
        return (it != indexByHandle.constEnd()) ? toplevelList.at(it.value()) : nullptr;
    }

    void removeToplevel(struct zwlr_foreign_toplevel_handle_v1* handle)
    {
        const auto it = indexByHandle.find(handle);
        if (it == indexByHandle.end()) {
            return;
        }
        const qsizetype idx = it.value();
        indexByHandle.erase(it);
        Q_ASSERT(idx >= 0 && idx < toplevelList.size());
        Q_ASSERT(toplevelList.size() == handleList.size());
        if (idx < 0 || idx >= toplevelList.size() || toplevelList.size() != handleList.size()) {
            return;
        }
        const qsizetype last = toplevelList.size() - 1;
        if (idx != last) {
            toplevelList[idx] = toplevelList.at(last);
            handleList[idx] = handleList.at(last);
            indexByHandle[handleList.at(idx)] = idx;
        }
        toplevelList.pop_back();
        handleList.pop_back();
    }

    static void handleToplevel(void* data, struct zwlr_foreign_toplevel_manager_v1*,
                               struct zwlr_foreign_toplevel_handle_v1* handle)
    {
        // Manager dtor sets user_data to nullptr before destroying its
        // Private — any event still in flight after that point lands here
        // with a null pointer. Destroy the orphan handle to avoid a leak,
        // then bail (no Private to dispatch into).
        if (!data) {
            zwlr_foreign_toplevel_handle_v1_destroy(handle);
            return;
        }
        auto* self = static_cast<Private*>(data);
        if (self->stopped) {
            // We told the compositor to stop, but in-flight events may still
            // arrive. Destroy the orphan handle so we don't leak.
            zwlr_foreign_toplevel_handle_v1_destroy(handle);
            return;
        }

        auto p = std::make_unique<ForeignToplevel::Private>();
        ForeignToplevel::Private* raw = p.get();
        auto* tl = new ForeignToplevel(std::move(p));
        raw->owner = tl;
        raw->manager = self->owner;
        raw->handle = handle;
        // Read the version from the per-HANDLE proxy, not from the
        // manager. The protocol allows handles to be bound at a
        // version different from the manager itself (though in
        // practice every known compositor binds them at the same
        // version). Using the handle's own version is the
        // spec-correct read.
        raw->version = wl_proxy_get_version(reinterpret_cast<wl_proxy*>(handle));

        static const struct zwlr_foreign_toplevel_handle_v1_listener listener = {
            .title = ForeignToplevel::Private::handleTitle,
            .app_id = ForeignToplevel::Private::handleAppId,
            .output_enter = ForeignToplevel::Private::handleOutputEnter,
            .output_leave = ForeignToplevel::Private::handleOutputLeave,
            .state = ForeignToplevel::Private::handleState,
            .done = ForeignToplevel::Private::handleDone,
            .closed = ForeignToplevel::Private::handleClosed,
            .parent = ForeignToplevel::Private::handleParent,
        };
        zwlr_foreign_toplevel_handle_v1_add_listener(handle, &listener, raw);

        self->addToplevel(handle, tl);
        Q_EMIT self->owner->toplevelAdded(tl);
    }

    static void handleFinished(void* data, struct zwlr_foreign_toplevel_manager_v1*)
    {
        // `finished` is the protocol's destructor event — libwayland
        // will reclaim the proxy after this handler returns. Notify
        // the integration so its destructor doesn't try to stop() a
        // proxy that's about to be freed (CVE-class UAF if the
        // integration's dtor runs after this handler but before
        // wl_display teardown). The clear is idempotent — safe even
        // if the integration is already torn down.
        if (auto* integration = LayerShellIntegration::instance()) {
            integration->clearForeignToplevelManager();
        }
        // Same dangling-listener guard as handleToplevel: if the manager's
        // Private has already been destroyed, `data` was set to nullptr
        // and there's nothing left to mark stopped. The proxy itself is
        // owned by LayerShellIntegration and will be reclaimed by the
        // wl_display teardown.
        if (!data) {
            return;
        }
        auto* self = static_cast<Private*>(data);
        self->stopped = true;
    }
};

// =====================================================================
// Cross-class helpers
// =====================================================================

QScreen* ForeignToplevel::Private::screenForOutput(struct wl_output* output)
{
    if (!output) {
        return nullptr;
    }
    // Walk Qt's screens looking for one whose underlying wl_output matches.
    // QtWayland's QWaylandScreen exposes the wl_output pointer through its
    // private API.
    const auto screens = QGuiApplication::screens();
    for (QScreen* screen : screens) {
        if (!screen || !screen->handle()) {
            continue;
        }
        auto* wlScreen = dynamic_cast<QtWaylandClient::QWaylandScreen*>(screen->handle());
        if (wlScreen && wlScreen->output() == output) {
            return screen;
        }
    }
    return nullptr;
}

struct wl_output* ForeignToplevel::Private::outputForScreen(QScreen* screen)
{
    if (!screen || !screen->handle()) {
        return nullptr;
    }
    auto* wlScreen = dynamic_cast<QtWaylandClient::QWaylandScreen*>(screen->handle());
    return wlScreen ? wlScreen->output() : nullptr;
}

void ForeignToplevel::Private::handleParent(void* data, struct zwlr_foreign_toplevel_handle_v1*,
                                            struct zwlr_foreign_toplevel_handle_v1* parent)
{
    if (!data) {
        return;
    }
    auto* self = static_cast<Private*>(data);
    ForeignToplevel* parentObj = nullptr;
    if (parent && self->manager) {
        parentObj = self->manager->d->findToplevel(parent);
    }
    if (self->pendingParent.data() != parentObj) {
        self->pendingParent = parentObj;
        self->dirtyFlags |= DirtyParent;
    }
}

void ForeignToplevel::Private::handleClosed(void* data, struct zwlr_foreign_toplevel_handle_v1*)
{
    if (!data) {
        return;
    }
    auto* self = static_cast<Private*>(data);
    QPointer<ForeignToplevel> ownerGuard(self->owner);
    QPointer<ForeignToplevelManager> managerGuard = self->manager;
    self->stateFlags |= StateClosed;

    QVarLengthArray<QPointer<ForeignToplevel>, 4> reparentedSiblings;
    // Detach from manager first so any listener iterating manager->toplevels()
    // does not see this entry.
    if (managerGuard) {
        managerGuard->d->removeToplevel(self->handle);

        // Phase 1: clear parent links in place before emitting any signals.
        for (ForeignToplevel* sibling : std::as_const(managerGuard->d->toplevelList)) {
            if (!sibling) {
                continue;
            }
            auto& sd = *sibling->d;
            if (sd.parentToplevel.data() == self->owner) {
                sd.parentToplevel.clear();
                reparentedSiblings.append(QPointer<ForeignToplevel>(sibling));
            }
            if (sd.pendingParent.data() == self->owner) {
                sd.pendingParent.clear();
                sd.dirtyFlags &= static_cast<uint8_t>(~DirtyParent);
            }
        }
    }
    if (self->handle) {
        wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(self->handle), nullptr);
        zwlr_foreign_toplevel_handle_v1_destroy(self->handle);
        self->handle = nullptr;
    }

    // Phase 2: emit parentToplevelChanged() through QPointer guards in case a
    // slot destroys the manager or sibling toplevels.
    for (const QPointer<ForeignToplevel>& sibling : std::as_const(reparentedSiblings)) {
        if (sibling) {
            Q_EMIT sibling->parentToplevelChanged();
        }
    }

    if (ownerGuard) {
        Q_EMIT ownerGuard->closedChanged();
    }
    if (managerGuard && ownerGuard) {
        Q_EMIT managerGuard->toplevelRemoved(ownerGuard.data());
    }
    if (ownerGuard) {
        ownerGuard->deleteLater();
    }
}

// =====================================================================
// ForeignToplevelManager
// =====================================================================

ForeignToplevelManager::ForeignToplevelManager(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;

    auto* integration = LayerShellIntegration::instance();
    if (!integration) {
        qCWarning(lcForeignToplevel) << "ForeignToplevelManager: PhosphorWayland integration not loaded —"
                                     << "auto-fit panel surfaces won't see toplevel events";
        return;
    }
    auto* manager = integration->foreignToplevelManager();
    if (!manager) {
        qCDebug(lcForeignToplevel) << "Compositor doesn't advertise zwlr_foreign_toplevel_manager_v1 — "
                                      "ForeignToplevelManager will be inert";
        return;
    }

    static const struct zwlr_foreign_toplevel_manager_v1_listener listener = {
        .toplevel = Private::handleToplevel,
        .finished = Private::handleFinished,
    };
    zwlr_foreign_toplevel_manager_v1_add_listener(manager, &listener, d.get());
}

ForeignToplevelManager::~ForeignToplevelManager()
{
    // Don't call stop() here — the protocol's manager object is owned by
    // LayerShellIntegration, not us. If we call stop() the compositor will
    // tear down the global, breaking subsequent ForeignToplevelManager
    // instances. The integration's destructor stops the manager instead.

    // Sever the listener's data pointer FIRST. The static handlers
    // (handleToplevel / handleFinished) read `data` and our null-checks
    // there bail out cleanly, so any event that arrives between now and
    // the proxy's eventual reclamation by wl_display teardown can't
    // dereference our about-to-be-freed Private. Without this, the
    // `finished` event the integration's stop() solicits could land on
    // dangling memory if it arrives after we go away.
    //
    // Use the raw-proxy accessor that bypasses the
    // availability gate: when the compositor has already removed the
    // global, `foreignToplevelManager()` returns nullptr and the
    // listener-data nulling would be skipped — leaving the dangling
    // pointer for any in-flight event to dereference.
    if (auto* integration = LayerShellIntegration::instance()) {
        if (auto* manager = integration->rawForeignToplevelManagerProxy()) {
            wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(manager), nullptr);
        }
    }

    // Destroy the per-toplevel handles synchronously. Use `delete` (not
    // deleteLater) — at process shutdown the QCoreApplication event loop
    // may already be gone, in which case deleteLater queues into a sink
    // and the objects leak with a Qt warning.
    //
    // QPointer snapshot defends against the case where a consumer slot
    // queued a `deleteLater()` on a toplevel before we got here: that
    // toplevel may already be in the QObject deferred-delete sink, and
    // `delete tl` would race with the pending DeferredDelete event.
    // Each QPointer auto-clears the moment the QObject is destroyed,
    // so we delete only entries that are still alive.
    QList<QPointer<ForeignToplevel>> snapshot;
    snapshot.reserve(d->toplevelList.size());
    for (ForeignToplevel* tl : std::as_const(d->toplevelList)) {
        snapshot.append(QPointer<ForeignToplevel>(tl));
    }
    d->toplevelList.clear();
    d->handleList.clear();
    d->indexByHandle.clear();
    for (auto& tlp : snapshot) {
        ForeignToplevel* tl = tlp.data();
        if (!tl) {
            continue;
        }
        if (tl->d->handle) {
            // Symmetric with the manager-proxy nulling above: clear the
            // per-handle listener data before destroying so any in-flight
            // event (queued before destroy round-trips) lands on null
            // and our handlers can null-check rather than dereference
            // a freed Private. Each handle's `add_listener` was set to
            // tl->d (a raw Private*) in handleToplevel.
            wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(tl->d->handle), nullptr);
            zwlr_foreign_toplevel_handle_v1_destroy(tl->d->handle);
            tl->d->handle = nullptr;
        }
        delete tl;
    }
}

bool ForeignToplevelManager::isSupported()
{
    auto* integration = LayerShellIntegration::instance();
    return integration && integration->foreignToplevelManager();
}

QList<ForeignToplevel*> ForeignToplevelManager::toplevels() const
{
    return d->toplevelList;
}

void ForeignToplevelManager::stop()
{
    if (d->stopped) {
        return;
    }
    d->stopped = true;
    auto* integration = LayerShellIntegration::instance();
    if (!integration) {
        return;
    }
    auto* manager = integration->foreignToplevelManager();
    if (manager) {
        zwlr_foreign_toplevel_manager_v1_stop(manager);
    }
}

// =====================================================================
// ForeignToplevel
// =====================================================================

ForeignToplevel::ForeignToplevel(std::unique_ptr<Private> p)
    : QObject(nullptr)
    , d(std::move(p))
{
}

ForeignToplevel::~ForeignToplevel()
{
    if (d->handle) {
        wl_proxy_set_user_data(reinterpret_cast<wl_proxy*>(d->handle), nullptr);
        zwlr_foreign_toplevel_handle_v1_destroy(d->handle);
        d->handle = nullptr;
    }
}

QString ForeignToplevel::title() const
{
    return d->title;
}

QString ForeignToplevel::appId() const
{
    return d->appId;
}

bool ForeignToplevel::isMaximized() const
{
    return (d->stateFlags & Private::StateMaximized) != 0;
}

bool ForeignToplevel::isMinimized() const
{
    return (d->stateFlags & Private::StateMinimized) != 0;
}

bool ForeignToplevel::isActivated() const
{
    return (d->stateFlags & Private::StateActivated) != 0;
}

bool ForeignToplevel::isFullscreen() const
{
    return (d->stateFlags & Private::StateFullscreen) != 0;
}

QList<QScreen*> ForeignToplevel::outputs() const
{
    QList<QScreen*> result;
    result.reserve(d->outputs.size());
    for (const auto& s : d->outputs) {
        if (s) {
            result.append(s.data());
        }
    }
    return result;
}

ForeignToplevel* ForeignToplevel::parentToplevel() const
{
    return d->parentToplevel.data();
}

bool ForeignToplevel::isClosed() const
{
    return (d->stateFlags & Private::StateClosed) != 0;
}

void ForeignToplevel::activate()
{
    if (!d->handle) {
        return;
    }
    auto* integration = LayerShellIntegration::instance();
    if (!integration || !integration->display()) {
        return;
    }
    auto seats = integration->display()->inputDevices();
    if (seats.isEmpty()) {
        qCWarning(lcForeignToplevel) << "activate(): no seat available";
        return;
    }
    struct wl_seat* seat = seats.first()->wl_seat();
    if (!seat) {
        return;
    }
    zwlr_foreign_toplevel_handle_v1_activate(d->handle, seat);
}

void ForeignToplevel::close()
{
    if (d->handle) {
        zwlr_foreign_toplevel_handle_v1_close(d->handle);
    }
}

void ForeignToplevel::setMaximized(bool maximized)
{
    if (!d->handle) {
        return;
    }
    if (maximized) {
        zwlr_foreign_toplevel_handle_v1_set_maximized(d->handle);
    } else {
        zwlr_foreign_toplevel_handle_v1_unset_maximized(d->handle);
    }
}

void ForeignToplevel::setMinimized(bool minimized)
{
    if (!d->handle) {
        return;
    }
    if (minimized) {
        zwlr_foreign_toplevel_handle_v1_set_minimized(d->handle);
    } else {
        zwlr_foreign_toplevel_handle_v1_unset_minimized(d->handle);
    }
}

void ForeignToplevel::setFullscreen(bool fullscreen, QScreen* output)
{
    if (!d->handle) {
        return;
    }
    if (d->version < 2) {
        qCDebug(lcForeignToplevel) << "setFullscreen: protocol v1 — silently ignored";
        return;
    }
    if (fullscreen) {
        struct wl_output* wlOutput = output ? Private::outputForScreen(output) : nullptr;
        zwlr_foreign_toplevel_handle_v1_set_fullscreen(d->handle, wlOutput);
    } else {
        zwlr_foreign_toplevel_handle_v1_unset_fullscreen(d->handle);
    }
}

void ForeignToplevel::setRectangle(QWindow* surface, const QRect& rect)
{
    if (!d->handle || !surface) {
        return;
    }
    auto* platformWindow = surface->handle();
    if (!platformWindow) {
        qCDebug(lcForeignToplevel) << "setRectangle: window has no platform handle — ignored";
        return;
    }
    auto* wlWindow = dynamic_cast<QtWaylandClient::QWaylandWindow*>(platformWindow);
    if (!wlWindow) {
        qCDebug(lcForeignToplevel) << "setRectangle: window is not a Wayland window — ignored";
        return;
    }
    struct wl_surface* wlSurface = wlWindow->wlSurface();
    if (!wlSurface) {
        return;
    }
    zwlr_foreign_toplevel_handle_v1_set_rectangle(d->handle, wlSurface, rect.x(), rect.y(), rect.width(),
                                                  rect.height());
}

} // namespace PhosphorWayland
