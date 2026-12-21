// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QObject>

#include <memory>

QT_BEGIN_NAMESPACE
class QScreen;
QT_END_NAMESPACE

struct ext_foreign_toplevel_handle_v1;
struct ext_image_capture_source_v1;
struct wl_display;
struct wl_output;

namespace PhosphorWayland {

class ExtForeignToplevelHandle;
struct WaylandConnectionState;

/**
 * @brief Move-only RAII owner of an `ext_image_capture_source_v1` proxy.
 *
 * Calls `ext_image_capture_source_v1_destroy` on destruction unless the
 * underlying Wayland connection has already closed. A capture source may
 * outlive the ExtImageCaptureSourceManager that created it.
 */
class PHOSPHORWAYLAND_EXPORT ExtImageCaptureSource
{
public:
    ExtImageCaptureSource();
    ~ExtImageCaptureSource();

    ExtImageCaptureSource(const ExtImageCaptureSource&) = delete;
    ExtImageCaptureSource& operator=(const ExtImageCaptureSource&) = delete;

    ExtImageCaptureSource(ExtImageCaptureSource&& other) noexcept;
    ExtImageCaptureSource& operator=(ExtImageCaptureSource&& other) noexcept;

    /// True while this object owns a live `ext_image_capture_source_v1` proxy.
    [[nodiscard]] bool isValid() const noexcept;
    explicit operator bool() const noexcept
    {
        return isValid();
    }

    /// Underlying `ext_image_capture_source_v1` proxy, or null when invalid.
    [[nodiscard]] struct ext_image_capture_source_v1* rawHandle() const noexcept;

    /// Destroy the owned `ext_image_capture_source_v1` proxy immediately. Idempotent.
    void reset();

private:
    friend ExtImageCaptureSource createExtImageCaptureSource(struct ext_image_capture_source_v1* source,
                                                             std::shared_ptr<WaylandConnectionState> connection);
    friend std::shared_ptr<WaylandConnectionState> extImageCaptureSourceConnection(const ExtImageCaptureSource& source);

    ExtImageCaptureSource(struct ext_image_capture_source_v1* source,
                          std::shared_ptr<WaylandConnectionState> connection);

    struct Private;
    std::unique_ptr<Private> d;
};

/**
 * @brief Client-side wrapper around `ext_output_image_capture_source_manager_v1`
 * and `ext_foreign_toplevel_image_capture_source_manager_v1`.
 *
 * Binds both image capture source managers on Qt's active Wayland display or an
 * explicit `wl_display`, and creates RAII ExtImageCaptureSource handles for
 * outputs and foreign toplevels.
 *
 * Threading: call every method on the thread that dispatches the Wayland
 * display (the GUI thread for Qt's display).
 */
class PHOSPHORWAYLAND_EXPORT ExtImageCaptureSourceManager : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtImageCaptureSourceManager)
    Q_PROPERTY(bool outputSourceSupported READ isOutputSourceSupported NOTIFY outputSourceSupportedChanged FINAL)
    Q_PROPERTY(bool toplevelSourceSupported READ isToplevelSourceSupported NOTIFY toplevelSourceSupportedChanged FINAL)

public:
    /// Connect to Qt's active Wayland display. Stays inert without Wayland.
    explicit ExtImageCaptureSourceManager(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display. A null display stays inert.
    explicit ExtImageCaptureSourceManager(struct wl_display* display, QObject* parent = nullptr);

    ~ExtImageCaptureSourceManager() override;

    /// True while `ext_output_image_capture_source_manager_v1` is bound.
    [[nodiscard]] bool isOutputSourceSupported() const;

    /// True while `ext_foreign_toplevel_image_capture_source_manager_v1` is bound.
    [[nodiscard]] bool isToplevelSourceSupported() const;

    /// Create an image capture source for @p output on this display.
    /// Returns an invalid source if output sources are unsupported or @p output is null.
    [[nodiscard]] ExtImageCaptureSource createOutputSource(struct wl_output* output) const;

    /// Create an image capture source for Qt screen @p screen.
    /// Only valid on an instance connected to Qt's active Wayland display.
    [[nodiscard]] ExtImageCaptureSource createOutputSource(QScreen* screen) const;

    /// Create an image capture source for foreign toplevel handle @p handle.
    /// Returns an invalid source if toplevel sources are unsupported or @p handle is null.
    [[nodiscard]] ExtImageCaptureSource createToplevelSource(struct ext_foreign_toplevel_handle_v1* handle) const;

    /// Create an image capture source for @p handle.
    /// Returns an invalid source when @p handle is null, closed, or unsupported.
    [[nodiscard]] ExtImageCaptureSource createToplevelSource(const ExtForeignToplevelHandle* handle) const;

Q_SIGNALS:
    void outputSourceSupportedChanged(bool supported);
    void toplevelSourceSupportedChanged(bool supported);
    void availabilityChanged();

private:
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland
