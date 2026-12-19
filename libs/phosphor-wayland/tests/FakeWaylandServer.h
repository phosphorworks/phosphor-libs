// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// An in-process libwayland server and one client connected to it over a
// socket pair. Both ends run on the test thread, and pump() exchanges the
// messages, so a test drives real Wayland wire traffic without a compositor.
// The test adds the globals it needs to `display`.

#pragma once

#include <QtGlobal>

#include <wayland-client.h>
#include <wayland-server.h>

#include <poll.h>
#include <sys/socket.h>

class FakeWaylandServer
{
    Q_DISABLE_COPY_MOVE(FakeWaylandServer)

public:
    FakeWaylandServer()
    {
        display = wl_display_create();
        if (!display) {
            qFatal("wl_display_create failed");
        }
        int fds[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
            qFatal("socketpair failed");
        }
        client = wl_client_create(display, fds[0]);
        if (!client) {
            qFatal("wl_client_create failed");
        }
        clientDisplay = wl_display_connect_to_fd(fds[1]);
        if (!clientDisplay) {
            qFatal("wl_display_connect_to_fd failed");
        }
    }

    ~FakeWaylandServer()
    {
        shutdown();
        if (display) {
            wl_event_loop_dispatch(wl_display_get_event_loop(display), 0);
            wl_display_destroy_clients(display);
            wl_display_destroy(display);
            display = nullptr;
        }
    }

    /// Exchange messages for 8 rounds, which is enough for the request chains
    /// of these tests. False when the client connection has a protocol or
    /// socket error, so a test writes `QVERIFY(server.pump());` and stops at
    /// the first error.
    [[nodiscard]] bool pump()
    {
        for (int round = 0; round < 8; ++round) {
            wl_display_flush(clientDisplay);
            wl_event_loop_dispatch(wl_display_get_event_loop(display), 0);
            wl_display_flush_clients(display);
            bool failed = false;
            while (wl_display_prepare_read(clientDisplay) != 0) {
                if (wl_display_dispatch_pending(clientDisplay) < 0) {
                    failed = true;
                    break;
                }
            }
            if (failed) {
                break;
            }
            pollfd fd{wl_display_get_fd(clientDisplay), POLLIN, 0};
            if (poll(&fd, 1, 0) > 0) {
                if (wl_display_read_events(clientDisplay) < 0) {
                    break;
                }
            } else {
                wl_display_cancel_read(clientDisplay);
            }
            if (wl_display_dispatch_pending(clientDisplay) < 0) {
                break;
            }
        }
        return wl_display_get_error(clientDisplay) == 0;
    }

    wl_display* display = nullptr;
    wl_client* client = nullptr;
    wl_display* clientDisplay = nullptr;

    /// Close the server end of the connection, as a compositor that dies
    /// does. The client display stays allocated, and its next read fails.
    void breakConnection()
    {
        if (client) {
            wl_client_destroy(client);
            client = nullptr;
        }
    }

protected:
    /// End the client and destroy its server objects, whose destroy handlers
    /// run now. A derived fixture calls this first in its destructor, while
    /// the members that those handlers touch still exist. A second call does
    /// nothing.
    void shutdown()
    {
        if (clientDisplay) {
            wl_display_disconnect(clientDisplay);
            clientDisplay = nullptr;
        }
        if (client) {
            wl_client_destroy(client);
            client = nullptr;
        }
    }
};
