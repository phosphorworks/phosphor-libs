// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QFuture>
#include <QObject>
#include <QString>

#include <cstdint>
#include <memory>

QT_BEGIN_NAMESPACE
class QWindow;
QT_END_NAMESPACE

struct wl_display;
struct wl_seat;
struct wl_surface;

namespace PhosphorWayland {

/// Activation tokens from the compositor, through the standard
/// xdg-activation-v1 protocol.
///
/// A program that starts or wakes another program gives it a token. The other
/// program sends the token with its activation request, and the compositor
/// uses the token to decide if the new window may take focus. A compositor
/// gives focus more readily when the token names the input event that caused
/// the request and the surface that received it.
///
/// Binds `xdg_activation_v1` through Qt's own registry on Qt's Wayland
/// connection, so it works with any Qt Wayland shell integration and waits
/// for nothing. On a session without Wayland, or when the compositor does not
/// advertise `xdg_activation_v1`, it stays inert and every request finishes
/// with an empty token.
///
/// The owner constructs one instance and keeps it while it needs tokens.
/// Call every method on the thread that dispatches the connection: the GUI
/// thread for Qt's display, and for an explicit `wl_display` the thread the
/// instance lives on, which must be the one that dispatches it. Debug builds
/// assert on another thread. Release builds warn, and the call does nothing
/// (a request finishes with an empty token). An instance for Qt's display
/// that is constructed on another thread stays inert.
///
/// On Qt's display it follows Qt's connection: when Qt reconnects to a
/// restarted compositor, the protocol is bound again on the new connection,
/// and the open requests finish with an empty token once it is up. When Qt
/// closes its connection as the QGuiApplication ends, the open requests
/// finish with an empty token and the instance stays inert, so it may
/// outlive the application.
///
/// A future finishes on the dispatching thread, often inside the dispatch of
/// a Wayland event, or inside setDisplay(), the destructor or the end of
/// Qt's connection. A continuation attached with no context object runs
/// right there, so pass a context object to `then()`. Never block on a future
/// on the dispatching thread: the answer can only come from that thread.
class PHOSPHORWAYLAND_EXPORT XdgActivation : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(XdgActivation)
    Q_PROPERTY(bool supported READ isSupported NOTIFY supportedChanged FINAL)

public:
    /// What a token request gives the compositor. Each field is optional: an
    /// empty or null field is not sent.
    struct TokenRequest
    {
        /// The application ID of the program that receives the token.
        QString appId = {};
        /// The surface that received the input event, or the surface of the
        /// program that asks.
        struct wl_surface* surface = nullptr;
        /// The seat of the input event. The serial is sent only with a seat.
        struct wl_seat* seat = nullptr;
        /// The serial of the input event that caused the request.
        uint32_t serial = 0;
    };

    /// Connect to Qt's active Wayland display. Inert on a session without
    /// Wayland. isSupported() is known when this returns, because Qt already
    /// knows the globals.
    explicit XdgActivation(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display (null stays inert). For tests,
    /// and for callers that own a `wl_display` themselves. Construct it on
    /// the thread that dispatches the display. The display must stay
    /// connected while this instance uses it: until setDisplay() moves it to
    /// another display, or until it is destroyed. Both send destroy requests
    /// on the display.
    XdgActivation(struct wl_display* display, QObject* parent);

    /// Finishes each request that has no token yet with an empty token.
    ~XdgActivation() override;

    /// Move an instance on an explicit display to @p display, for a caller
    /// whose connection was replaced. Finishes each request that has no token
    /// yet with an empty token, and binds on @p display as the constructor
    /// does. The old display must still be connected: it gets the destroy
    /// requests of this instance's objects, with no flush. Nothing else is
    /// sent on it. The same display again does nothing. A null display makes
    /// the instance inert. An instance made for Qt's display follows Qt's
    /// reconnects itself and ignores this call.
    void setDisplay(struct wl_display* display);

    /// True while `xdg_activation_v1` is bound. On Qt's display the globals
    /// are known when the constructor returns. On an explicit display they
    /// are known after the first dispatch that answers the constructor's
    /// registry request, and this is false until then. A reconnect of Qt to
    /// a compositor that still has the protocol changes nothing here.
    [[nodiscard]] bool isSupported() const;

    /// The request for @p window and @p appId: the wl_surface of the window,
    /// and the serial and seat of the most recent input event that Qt
    /// received on its Wayland connection. Fields that are not known stay
    /// empty, for example on a session without Wayland or when the window has
    /// no surface.
    [[nodiscard]] static TokenRequest requestFor(QWindow* window, const QString& appId);

    /// Ask the compositor for a token. The request goes to the compositor at
    /// once, so the surface and seat of @p request must be live proxies of
    /// this object's display. An app ID longer than 255 bytes or with control
    /// characters names no application and is not sent. The future finishes
    /// with one result: the token, or an empty string. The result is empty
    /// when the protocol is not supported, when this object moves to another
    /// connection or is destroyed before the compositor answers, or when the
    /// compositor sends a token longer than 1024 bytes, not valid UTF-8 or
    /// with control characters. A request stays open when the compositor
    /// removes the global, because the compositor can still answer it. A
    /// caller that stops waiting cancels the future: the request then ends
    /// with no result, and its protocol object goes with the next event loop
    /// pass.
    [[nodiscard]] QFuture<QString> requestToken(const TokenRequest& request);

    /// requestToken(requestFor(@p window, @p appId)). Only for an instance
    /// made for Qt's display, because requestFor() reads Qt's connection. On
    /// an instance for an explicit display it sends nothing and finishes with
    /// an empty token.
    [[nodiscard]] QFuture<QString> requestToken(QWindow* window, const QString& appId);

Q_SIGNALS:
    void supportedChanged(bool supported);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
