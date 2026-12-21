// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "waylandconnectionstate_internal.h"

#include "qtwaylanddisplay_internal.h"

#include <QObject>
#include <QPointer>

#include <wayland-client.h>

#include <algorithm>
#include <utility>

namespace PhosphorWayland {

WaylandConnectionState::~WaylandConnectionState()
{
    for (const auto& conn : qtConnections) {
        QObject::disconnect(conn);
    }
    qtConnections.clear();
}

void WaylandConnectionState::flush() const noexcept
{
    if (!closed && display) {
        wl_display_flush(display);
    }
}

WaylandConnectionState::CloseToken WaylandConnectionState::addCloseCallback(CloseCallback callback)
{
    if (closed || !callback) {
        return 0;
    }
    const CloseToken token = nextCloseToken++;
    closeCallbacks.emplace_back(token, std::move(callback));
    return token;
}

void WaylandConnectionState::removeCloseCallback(CloseToken token)
{
    if (token == 0) {
        return;
    }
    std::erase_if(closeCallbacks, [token](const auto& entry) {
        return entry.first == token;
    });
}

void WaylandConnectionState::markClosed()
{
    if (closed) {
        return;
    }
    closed = true;
    display = nullptr;

    auto qtConns = std::exchange(qtConnections, {});
    for (const auto& conn : qtConns) {
        QObject::disconnect(conn);
    }

    // Notify in reverse registration order (child frames before parent sessions).
    auto callbacks = std::exchange(closeCallbacks, {});
    for (auto it = callbacks.rbegin(); it != callbacks.rend(); ++it) {
        if (it->second) {
            it->second();
        }
    }
}

void trackQtDisplayClose(QtWaylandClient::QWaylandDisplay* qtDisplay,
                         const std::shared_ptr<WaylandConnectionState>& connection)
{
    if (!qtDisplay || !connection || connection->closed) {
        return;
    }

    const std::weak_ptr<WaylandConnectionState> weakConn(connection);
    QPointer<QtWaylandClient::QWaylandDisplay> displayGuard(qtDisplay);

    connection->qtConnections.push_back(QObject::connect(qtDisplay, &QObject::destroyed, [weakConn] {
        if (auto conn = weakConn.lock()) {
            conn->markClosed();
        }
    }));

    connection->qtConnections.push_back(
        QObject::connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::globalRemoved,
                         [weakConn](const QtWaylandClient::QWaylandDisplay::RegistryGlobal&) {
                             if (auto conn = weakConn.lock();
                                 conn && !conn->closed && conn->display && wl_display_get_error(conn->display) != 0) {
                                 conn->markClosed();
                             }
                         }));

    connection->qtConnections.push_back(
        QObject::connect(qtDisplay, &QtWaylandClient::QWaylandDisplay::connected, [weakConn, displayGuard] {
            if (auto conn = weakConn.lock();
                conn && !conn->closed && displayGuard && displayGuard->wl_display() != conn->display) {
                conn->markClosed();
            }
        }));
}

} // namespace PhosphorWayland
