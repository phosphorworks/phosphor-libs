// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/Logging.h>
#include <PhosphorDBus/SingleInstanceService.h>

#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QObject>

#include <utility>

namespace PhosphorDBus {

SingleInstanceIds SingleInstanceIds::forAppId(const QString& appId)
{
    const qsizetype len = appId.size();
    QString path(1 + len, Qt::Uninitialized);
    QChar* const dst = path.data();
    dst[0] = QLatin1Char('/');
    const QChar* const src = appId.constData();
    for (qsizetype i = 0; i < len; ++i) {
        const QChar c = src[i];
        if (c == QLatin1Char('.')) {
            dst[i + 1] = QLatin1Char('/');
        } else if (c == QLatin1Char('-')) {
            dst[i + 1] = QLatin1Char('_');
        } else {
            dst[i + 1] = c;
        }
    }
    return SingleInstanceIds{appId, std::move(path), appId};
}

SingleInstanceService::SingleInstanceService(SingleInstanceIds ids, QObject* exportObject,
                                             const QDBusConnection& connection)
    : m_ids(std::move(ids))
    , m_exportObject(exportObject)
    , m_connection(connection)
{
}

SingleInstanceService::~SingleInstanceService()
{
    if (!m_claimed) {
        return;
    }
    // The name goes first. A forward() that comes between the two steps then
    // finds no owner, never an owner without its object.
    //
    // A service that outlives Qt's D-Bus manager (a static, at the end of the
    // process) has a closed connection with no bus interface, and the bus
    // released the name already. The release goes through the connection,
    // not its interface, so the connection also forgets that it owns the
    // name. Otherwise it keeps delivering calls to the name locally.
    if (m_connection.interface()) {
        m_connection.unregisterService(m_ids.serviceName);
    }
    m_connection.unregisterObject(m_ids.objectPath);
}

bool SingleInstanceService::claim()
{
    if (m_claimed) {
        return true;
    }
    if (!m_exportObject) {
        qCWarning(lcPhosphorDBus) << "SingleInstanceService::claim: the object to export is gone";
        return false;
    }
    if (!m_connection.registerService(m_ids.serviceName)) {
        return false;
    }
    // Only the adaptors: the adaptor is the D-Bus contract, and the object's
    // own scriptable slots are not part of it.
    if (!m_connection.registerObject(m_ids.objectPath, m_exportObject, QDBusConnection::ExportAdaptors)) {
        qCWarning(lcPhosphorDBus) << "SingleInstanceService: cannot export an object at" << m_ids.objectPath
                                  << "- releasing the name" << m_ids.serviceName;
        m_connection.unregisterService(m_ids.serviceName);
        return false;
    }
    m_claimed = true;
    return true;
}

bool SingleInstanceService::isClaimed() const
{
    return m_claimed;
}

const SingleInstanceIds& SingleInstanceService::ids() const
{
    return m_ids;
}

bool SingleInstanceService::isRunning(const SingleInstanceIds& ids, const QDBusConnection& connection)
{
    if (!connection.isConnected()) {
        return false;
    }
    const QDBusConnectionInterface* const bus = connection.interface();
    return bus && bus->isServiceRegistered(ids.serviceName);
}

bool SingleInstanceService::forward(const SingleInstanceIds& ids, const QString& method, const QVariantList& args,
                                    int timeoutMs, const QDBusConnection& connection)
{
    // Ask for an owner first: a call to a name without one can start a
    // program through D-Bus activation when a .service file names it.
    if (!isRunning(ids, connection)) {
        return false;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(ids.serviceName, ids.objectPath, ids.interfaceName, method);
    if (!args.isEmpty()) {
        call.setArguments(args);
    }
    // Do not let the call start a program either, in case the owner went
    // away after the check.
    call.setAutoStartService(false);
    const QDBusMessage reply = connection.call(call, QDBus::Block, timeoutMs);
    return reply.type() == QDBusMessage::ReplyMessage;
}

} // namespace PhosphorDBus
