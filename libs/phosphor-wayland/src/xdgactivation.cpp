// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/XdgActivation.h>

#include "qtwaylanddisplay_internal.h"
#include "xdgactivation_internal.h"

#include <QPointer>
#include <QThread>
#include <QWindow>
// Private Qt Wayland: no public API gives the serial and seat of the last
// input event, or the wl_surface of a window without taking its surface lock.
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>
#include <QtWaylandClient/private/qwaylandsurface_p.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>

namespace PhosphorWayland {

namespace {

QFuture<QString> emptyToken()
{
    return QtFuture::makeReadyValueFuture(QString());
}

} // namespace

/// The state of one XdgActivation, and what ties it to the object and to
/// Qt's display.
struct XdgActivation::Private
{
    ActivationState state;
    /// Made with the constructor for Qt's display, whether or not it binds.
    bool fromQtConstructor = false;
    QPointer<QtWaylandClient::QWaylandDisplay> qtDisplay;

    /// Whether this is the thread that dispatches the connection, which
    /// every call and every listener must run on.
    [[nodiscard]] bool onDispatchThread() const
    {
        return QThread::currentThread() == (qtDisplay ? qtDisplay->thread() : state.context->thread());
    }

    static void changed(void* data, bool supported)
    {
        Q_EMIT static_cast<XdgActivation*>(data)->supportedChanged(supported);
    }
};

XdgActivation::XdgActivation(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->state.context = this;
    d->state.changed = &Private::changed;
    d->state.changedData = this;
    d->fromQtConstructor = true;
    QtWaylandClient::QWaylandDisplay* qtDisplay = qtWaylandDisplay();
    if (qtDisplay) {
        // Qt dispatches its connection on the GUI thread, and this instance
        // is used only there.
        const bool onGuiThread = QThread::currentThread() == qtDisplay->thread();
        Q_ASSERT_X(onGuiThread, "XdgActivation", "construct on the GUI thread");
        if (!onGuiThread) {
            qCWarning(lcXdgActivation) << "XdgActivation constructed off the GUI thread stays inert";
            qtDisplay = nullptr;
        }
    }
    if (!qtDisplay) {
        qCDebug(lcXdgActivation) << "No Wayland display. XdgActivation stays inert";
        return;
    }
    d->qtDisplay = qtDisplay;
    // The globals come from Qt's registry, so nothing waits for the
    // compositor: Qt already knows them, and a bind needs no answer. The
    // first report is quiet: support at construction is no change.
    d->state.display = qtDisplay->wl_display();
    const auto added = [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
        if (d->qtDisplay) {
            activationGlobalAdded(d->state, d->qtDisplay->wl_display(), global.registry, global.id,
                                  global.interface.toLatin1().constData(), global.version);
        }
    };
    d->state.changed = nullptr;
    for (const auto& global : qtDisplay->globals()) {
        added(global);
    }
    d->state.reportedSupport = activationSupported(d->state);
    d->state.changed = &Private::changed;
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalAdded, this, added);
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalRemoved, this,
            [this](const QtWaylandClient::QWaylandDisplay::RegistryGlobal& global) {
                activationGlobalRemoved(d->state, global.id);
            });
    // connected() comes after the globals of a new connection.
    connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::connected, this, [this] {
        activationConnected(d->state);
    });
    // Qt has closed the connection by the time its display emits destroyed().
    // Its proxies are gone with it, so only the open requests remain to finish.
    connect(qtDisplay, &QObject::destroyed, this, [this] {
        d->qtDisplay = nullptr;
        activationDisplayClosed(d->state);
    });
}

XdgActivation::XdgActivation(struct wl_display* display, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->state.context = this;
    d->state.changed = &Private::changed;
    d->state.changedData = this;
    attachActivation(d->state, display);
}

XdgActivation::~XdgActivation()
{
    teardownActivation(d->state, ActivationLeave::DestroyAndFlush);
}

void XdgActivation::setDisplay(struct wl_display* display)
{
    if (d->fromQtConstructor) {
        qCWarning(lcXdgActivation) << "setDisplay() is ignored on an instance for Qt's display";
        return;
    }
    const bool onThread = d->onDispatchThread();
    Q_ASSERT_X(onThread, "XdgActivation::setDisplay", "call on the thread that dispatches the display");
    if (!onThread) {
        qCWarning(lcXdgActivation) << "setDisplay() off the dispatching thread is ignored";
        return;
    }
    if (display == d->state.display) {
        return;
    }
    rebindActivation(d->state, display, ActivationLeave::Destroy);
}

bool XdgActivation::isSupported() const
{
    return activationSupported(d->state);
}

XdgActivation::TokenRequest XdgActivation::requestFor(QWindow* window, const QString& appId)
{
    TokenRequest request;
    request.appId = appId;
    QtWaylandClient::QWaylandDisplay* display = qtWaylandDisplay();
    if (!display) {
        return request;
    }
    if (window) {
        // waylandSurface(), not wlSurface(): the latter takes the window's
        // surface lock, which Qt can hold while it emits the surface signals.
        auto* waylandWindow = dynamic_cast<QtWaylandClient::QWaylandWindow*>(window->handle());
        QtWaylandClient::QWaylandSurface* surface = waylandWindow ? waylandWindow->waylandSurface() : nullptr;
        request.surface = surface ? surface->object() : nullptr;
    }
    if (QtWaylandClient::QWaylandInputDevice* device = display->lastInputDevice()) {
        request.seat = device->wl_seat();
        request.serial = display->lastInputSerial();
    }
    return request;
}

QFuture<QString> XdgActivation::requestToken(const TokenRequest& request)
{
    const bool onThread = d->onDispatchThread();
    Q_ASSERT_X(onThread, "XdgActivation::requestToken", "call on the thread that dispatches the display");
    if (!onThread) {
        qCWarning(lcXdgActivation) << "requestToken() off the dispatching thread finishes with an empty token";
        return emptyToken();
    }
    if (!activationSupported(d->state)) {
        return emptyToken();
    }
    return sendActivationRequest(d->state, request.appId, request.surface, request.seat, request.serial);
}

QFuture<QString> XdgActivation::requestToken(QWindow* window, const QString& appId)
{
    // requestFor() reads Qt's window and input state, which only the GUI
    // thread may read.
    const bool onThread = d->onDispatchThread();
    Q_ASSERT_X(onThread, "XdgActivation::requestToken", "call on the thread that dispatches the display");
    if (!onThread) {
        qCWarning(lcXdgActivation) << "requestToken() off the dispatching thread finishes with an empty token";
        return emptyToken();
    }
    if (!d->fromQtConstructor) {
        // requestFor() reads Qt's connection, whose proxies must not go into
        // a request on another connection.
        qCWarning(lcXdgActivation) << "requestToken(QWindow*) needs an instance for Qt's display";
        return emptyToken();
    }
    // An inert instance, such as one constructed off the GUI thread, reads
    // none of Qt's state.
    if (!activationSupported(d->state)) {
        return emptyToken();
    }
    return requestToken(requestFor(window, appId));
}

} // namespace PhosphorWayland
