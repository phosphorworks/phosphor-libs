// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QFuture>
#include <QFutureWatcher>
#include <QLoggingCategory>
#include <QPromise>
#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

struct wl_display;
struct wl_registry;
struct wl_seat;
struct wl_surface;
struct xdg_activation_v1;
struct xdg_activation_token_v1;
class QObject;

Q_DECLARE_LOGGING_CATEGORY(lcXdgActivation)

namespace PhosphorWayland {

/// The xdg_activation_v1 state of one XdgActivation: its connection, its
/// manager and its open token requests. Plain data with one owner, which
/// keeps it at a stable address: it is the user data of its registry and of
/// each token proxy. The free functions below change it.
struct ActivationState
{
    /// A token request on the wire. Owned by `pending` (or `replaced`), and
    /// the user data of its token proxy until the compositor answers.
    struct PendingToken
    {
        ActivationState* owner = nullptr;
        struct xdg_activation_token_v1* token = nullptr;
        QPromise<QString> promise;
        /// Tells the owner that the caller canceled the future.
        std::unique_ptr<QFutureWatcher<QString>> watcher;
    };
    using PendingList = std::vector<std::unique_ptr<PendingToken>>;

    /// One xdg_activation_v1 global that the compositor advertises.
    struct Advertised
    {
        uint32_t name = 0;
        uint32_t version = 0;
    };

    struct wl_display* display = nullptr;
    /// The registry that binds the manager. Owned only on an explicit
    /// display (attachActivation()). On Qt's display, it is the registry of
    /// the last global that activationGlobalAdded() got.
    struct wl_registry* registry = nullptr;
    bool ownsRegistry = false;
    struct xdg_activation_v1* manager = nullptr;
    uint32_t managerName = 0;
    std::vector<Advertised> advertised;
    PendingList pending;
    /// The requests of a connection that Qt replaced. They finish with an
    /// empty token at activationConnected().
    PendingList replaced;
    /// What `changed` last said.
    bool reportedSupport = false;
    /// From the removal of the globals of a broken connection to
    /// activationConnected(): support is reported only once the new
    /// connection is up.
    bool reconnecting = false;
    /// The context object of the cancel connections. It lives as long as
    /// this state, on the thread that dispatches the connection.
    QObject* context = nullptr;
    /// Called when support differs from what it last said. It can destroy
    /// the owner of this state, so each function calls it last and touches
    /// this state no more.
    void (*changed)(void* data, bool supported) = nullptr;
    void* changedData = nullptr;
};

/// What to do with the proxies of a connection that is left.
enum class ActivationLeave {
    /// Destroy them and flush: the connection stays in use elsewhere.
    DestroyAndFlush,
    /// Destroy them without a flush: the caller replaced the connection,
    /// which is still connected but no longer read.
    Destroy,
    /// Forget them, and clear their user data: Qt replaced the broken
    /// connection, keeps it allocated and never reads it again.
    AbandonReplaced,
    /// Forget them without a touch: Qt closed the connection, and the
    /// proxies are gone with it.
    AbandonClosed,
};

[[nodiscard]] bool activationSupported(const ActivationState& state);

/// Track the globals of the explicit @p display through a registry of the
/// state's own. A null display leaves the state inert.
void attachActivation(ActivationState& state, struct wl_display* display);

/// Ask for a token. The state must be supported. An app ID over 255 bytes or
/// with control characters is not sent. A null @p seat sends no serial, and
/// a null @p surface no surface.
[[nodiscard]] QFuture<QString> sendActivationRequest(ActivationState& state, const QString& appId,
                                                     struct wl_surface* surface, struct wl_seat* seat, uint32_t serial);

/// Move an explicit-display state to @p display: leave the old connection as
/// @p how says, attach to the new one, and finish the open requests with an
/// empty token. Can call `changed`.
void rebindActivation(ActivationState& state, struct wl_display* display, ActivationLeave how);

/// Leave the connection for good as @p how says, and finish the open and the
/// replaced requests with an empty token. Calls no `changed`.
void teardownActivation(ActivationState& state, ActivationLeave how);

// Qt's display. Each function mirrors one QWaylandDisplay signal.

/// globalAdded: a global of @p currentDisplay, Qt's connection now. A
/// display other than the state's is a new connection after a reconnect:
/// the requests of the old one wait for activationConnected().
void activationGlobalAdded(ActivationState& state, struct wl_display* currentDisplay, struct wl_registry* registry,
                           uint32_t name, const char* interface, uint32_t version);

/// globalRemoved. On a connection with an error, Qt reconnects: the state
/// leaves that connection without a word to it, and waits for
/// activationConnected().
void activationGlobalRemoved(ActivationState& state, uint32_t name);

/// connected: Qt's connection is up with all its globals. Reports support and
/// finishes the requests of a replaced connection with an empty token.
void activationConnected(ActivationState& state);

/// destroyed of Qt's display: Qt closed the connection. Finishes every open
/// request with an empty token and reports no support.
void activationDisplayClosed(ActivationState& state);

} // namespace PhosphorWayland
