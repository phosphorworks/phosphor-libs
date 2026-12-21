// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <QMetaObject>
#include <QSize>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

struct ext_image_capture_source_v1;
struct wl_display;
struct wl_shm;

namespace QtWaylandClient {
class QWaylandDisplay;
}

namespace PhosphorWayland {

class ExtForeignToplevelHandle;
class ExtImageCaptureSource;
class ExtImageCopyCaptureManager;
class ShmBuffer;

/// Shared liveness state for proxies bound on one Wayland display.
///
/// Child objects hold a copy of this shared pointer so they can outlive their
/// manager. Before sending a Wayland destroy request, they check whether the
/// connection has already closed. Live sessions and frames also register close
/// callbacks to report disconnect immediately.
struct WaylandConnectionState
{
    using CloseCallback = std::function<void()>;
    using CloseToken = uint64_t;

    struct wl_display* display = nullptr;
    bool closed = false;
    std::vector<QMetaObject::Connection> qtConnections;
    CloseToken nextCloseToken = 1;
    std::vector<std::pair<CloseToken, CloseCallback>> closeCallbacks;

    ~WaylandConnectionState();

    void flush() const noexcept;

    [[nodiscard]] CloseToken addCloseCallback(CloseCallback callback);
    void removeCloseCallback(CloseToken token);
    void markClosed();
};

/// Connect @p connection to Qt's display lifecycle signals so it marks itself
/// closed on display destruction, fatal error, or reconnect.
void trackQtDisplayClose(QtWaylandClient::QWaylandDisplay* qtDisplay,
                         const std::shared_ptr<WaylandConnectionState>& connection);

/// Internal factory and connection lookup helpers (hidden visibility).
ExtImageCaptureSource createExtImageCaptureSource(struct ext_image_capture_source_v1* source,
                                                  std::shared_ptr<WaylandConnectionState> connection);

std::shared_ptr<WaylandConnectionState> extImageCaptureSourceConnection(const ExtImageCaptureSource& source);

std::shared_ptr<WaylandConnectionState> extForeignToplevelHandleConnection(const ExtForeignToplevelHandle& handle);

ShmBuffer createTrackedShmBuffer(struct wl_shm* shm, const QSize& size, uint32_t wlShmFormat,
                                 std::shared_ptr<WaylandConnectionState> connection);

std::shared_ptr<WaylandConnectionState> shmBufferConnection(const ShmBuffer& buffer);

void abandonCaptureManagerConnection(ExtImageCopyCaptureManager& manager, bool notify);

} // namespace PhosphorWayland
