// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorDBus/phosphordbus_export.h>

#include <QDBusConnection>
#include <QPointer>
#include <QString>
#include <QVariantList>

class QObject;

namespace PhosphorDBus {

/// The D-Bus identity of a program that runs once per session: the
/// well-known name it claims, the path it exports its object at, and the
/// interface of that object. One value, so that the three cannot drift.
struct PHOSPHORDBUS_EXPORT SingleInstanceIds
{
    QString serviceName;
    QString objectPath;
    QString interfaceName;

    /// The identity of the app @p appId (a reverse-DNS app id, such as
    /// `org.example.App`), after the freedesktop convention: the service
    /// name and the interface are the app id, and the object path is the app
    /// id with each `.` made `/` and each `-` made `_`, after a leading `/`.
    [[nodiscard]] static SingleInstanceIds forAppId(const QString& appId);

    bool operator==(const SingleInstanceIds&) const = default;
};

/// Owns the single-instance registration of a program on a bus: it claims
/// the well-known name and exports an object at the object path with its
/// adaptors (`QDBusConnection::ExportAdaptors`). The destructor releases
/// both.
///
/// The object that it exports usually owns it. A member is destroyed before
/// the QObject base, so the export ends while the owner is still a valid
/// QObject. Attach the object's QDBusAbstractAdaptor before claim().
///
/// The static functions are the other side: a second launch asks whether an
/// instance runs and forwards its request to it. They check for an owner of
/// the name first, with `NameHasOwner`, so that they never start a program
/// through D-Bus activation.
class PHOSPHORDBUS_EXPORT SingleInstanceService
{
public:
    /// Binds the identity to @p exportObject. Nothing goes to the bus until
    /// claim().
    SingleInstanceService(SingleInstanceIds ids, QObject* exportObject,
                          const QDBusConnection& connection = QDBusConnection::sessionBus());
    ~SingleInstanceService();

    SingleInstanceService(const SingleInstanceService&) = delete;
    SingleInstanceService& operator=(const SingleInstanceService&) = delete;

    /// Claims the name and exports the object. True when both succeed, or
    /// when this service has claimed them already. When the export fails, the
    /// name is released again, so that the bus never has the name with no
    /// object behind it, which a forwarder would wait on.
    bool claim();

    /// True from a successful claim() until the destructor.
    [[nodiscard]] bool isClaimed() const;

    [[nodiscard]] const SingleInstanceIds& ids() const;

    /// Whether the name of @p ids has an owner on @p connection. Never starts
    /// a program through D-Bus activation.
    [[nodiscard]] static bool isRunning(const SingleInstanceIds& ids,
                                        const QDBusConnection& connection = QDBusConnection::sessionBus());

    /// Calls @p method with @p args on the running instance and waits up to
    /// @p timeoutMs milliseconds for its reply. True only when a reply came:
    /// false when no instance runs, when the call fails or when it times out.
    static bool forward(const SingleInstanceIds& ids, const QString& method, const QVariantList& args,
                        int timeoutMs = 3000, const QDBusConnection& connection = QDBusConnection::sessionBus());

private:
    SingleInstanceIds m_ids;
    QPointer<QObject> m_exportObject;
    QDBusConnection m_connection;
    bool m_claimed = false;
};

} // namespace PhosphorDBus
