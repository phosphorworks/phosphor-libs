// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorwayland_export.h"

#include <QList>
#include <QObject>
#include <QString>

#include <memory>

struct ext_foreign_toplevel_handle_v1;
struct wl_display;

namespace PhosphorWayland {

class ExtForeignToplevelList;
struct WaylandConnectionState;

/**
 * @brief A mapped toplevel window exposed through `ext_foreign_toplevel_handle_v1`.
 *
 * Tracks the opaque stable identifier, title, application ID, and closed state
 * of one mapped toplevel. Property updates arrive atomically on the protocol
 * `done` event.
 *
 * Owned by ExtForeignToplevelList. Never construct this class directly.
 */
class PHOSPHORWAYLAND_EXPORT ExtForeignToplevelHandle : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtForeignToplevelHandle)
    Q_PROPERTY(QString identifier READ identifier NOTIFY identifierChanged FINAL)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged FINAL)
    Q_PROPERTY(QString appId READ appId NOTIFY appIdChanged FINAL)
    Q_PROPERTY(bool closed READ isClosed NOTIFY closedChanged FINAL)

public:
    ~ExtForeignToplevelHandle() override;

    /// Stable opaque identifier for this mapped toplevel.
    [[nodiscard]] QString identifier() const;

    /// Last committed title of this toplevel.
    [[nodiscard]] QString title() const;

    /// Last committed application ID of this toplevel.
    [[nodiscard]] QString appId() const;

    /// True once the compositor sends `closed` or tears down the connection.
    [[nodiscard]] bool isClosed() const;

    /// Underlying `ext_foreign_toplevel_handle_v1` proxy, or null once closed.
    /// Pass this handle to extension protocols such as
    /// `ext_foreign_toplevel_image_capture_source_manager_v1`.
    [[nodiscard]] struct ext_foreign_toplevel_handle_v1* rawHandle() const;

Q_SIGNALS:
    void identifierChanged();
    void titleChanged();
    void appIdChanged();
    void done();
    void closedChanged();

private:
    friend class ExtForeignToplevelList;
    friend std::shared_ptr<WaylandConnectionState>
    extForeignToplevelHandleConnection(const ExtForeignToplevelHandle& handle);
    class Private;
    explicit ExtForeignToplevelHandle(std::unique_ptr<Private> p);
    std::unique_ptr<Private> d;
};

/**
 * @brief Client-side wrapper around `ext_foreign_toplevel_list_v1`.
 *
 * Lists mapped toplevel windows from all Wayland clients and exposes one
 * ExtForeignToplevelHandle per toplevel. Initial properties are applied before
 * `toplevelAdded` fires.
 *
 * Connects directly to Qt's active Wayland display by default, so it works with
 * any Qt Wayland shell integration. Callers with an explicit `wl_display` can
 * use the second constructor.
 *
 * Threading: call every method on the thread that dispatches the Wayland
 * display (the GUI thread for Qt's display).
 */
class PHOSPHORWAYLAND_EXPORT ExtForeignToplevelList : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ExtForeignToplevelList)
    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged FINAL)
    Q_PROPERTY(bool finished READ isFinished NOTIFY finishedChanged FINAL)

public:
    /// Connect to Qt's active Wayland display. Stays inert without Wayland.
    explicit ExtForeignToplevelList(QObject* parent = nullptr);

    /// Connect to an explicit Wayland display. A null display stays inert.
    explicit ExtForeignToplevelList(struct wl_display* display, QObject* parent = nullptr);

    ~ExtForeignToplevelList() override;

    /// True while `ext_foreign_toplevel_list_v1` is bound and not finished.
    [[nodiscard]] bool isAvailable() const;

    /// True once the compositor has sent `finished`.
    [[nodiscard]] bool isFinished() const;

    /// Snapshot of currently mapped toplevel handles that completed initial `done`.
    [[nodiscard]] QList<ExtForeignToplevelHandle*> toplevels() const;

    /// Look up a live toplevel handle by its opaque protocol identifier.
    [[nodiscard]] ExtForeignToplevelHandle* findByIdentifier(const QString& identifier) const;

    /// Request the compositor to stop sending new toplevel events. Idempotent.
    /// The `finished` signal fires when the compositor acknowledges the stop.
    void stop();

Q_SIGNALS:
    void availableChanged(bool available);
    void finishedChanged();
    void finished();
    void toplevelAdded(PhosphorWayland::ExtForeignToplevelHandle* toplevel);
    void toplevelRemoved(PhosphorWayland::ExtForeignToplevelHandle* toplevel);

private:
    friend class ExtForeignToplevelHandle;
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorWayland

Q_DECLARE_METATYPE(PhosphorWayland::ExtForeignToplevelHandle*)
