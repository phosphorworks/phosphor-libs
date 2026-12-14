// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorCompositor/DBusPlacementTransport.h>

#include <PhosphorProtocol/ClientHelpers.h>
#include <PhosphorProtocol/ServiceConstants.h>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QLoggingCategory>
#include <QObject>
#include <QPointer>

#include <utility>

namespace PhosphorCompositor {

DBusPlacementTransport::DBusPlacementTransport(QObject* owner)
    : m_owner(owner)
    , m_hasOwner(owner != nullptr)
{
}

void DBusPlacementTransport::callAsync(QObject* context, const QString& interface, const QString& method,
                                       const QVariantList& args, ReplyCallback onReply, int timeoutMs)
{
    if (!context && m_hasOwner && m_owner.isNull()) {
        return;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(PhosphorProtocol::Service::Name,
                                                      PhosphorProtocol::Service::ObjectPath, interface, method);
    if (!args.isEmpty()) {
        msg.setArguments(args);
    }

    QDBusPendingCall pending = (timeoutMs >= 0) ? QDBusConnection::sessionBus().asyncCall(msg, timeoutMs)
                                                : QDBusConnection::sessionBus().asyncCall(msg);

    QObject* watcherParent = context ? context : m_owner.data();
    auto* watcher = new QDBusPendingCallWatcher(pending, watcherParent);
    QObject* receiver = watcherParent ? watcherParent : static_cast<QObject*>(watcher);
    QPointer<QObject> guard(watcherParent);

    QObject::connect(
        watcher, &QDBusPendingCallWatcher::finished, receiver,
        [guard, hasGuard = (watcherParent != nullptr), onReply = std::move(onReply)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            if (hasGuard && guard.isNull()) {
                return;
            }
            if (!onReply) {
                return;
            }
            const QDBusMessage replyMsg = w->reply();
            TransportReply tr;
            if (replyMsg.type() == QDBusMessage::ReplyMessage) {
                tr.ok = true;
                tr.values = replyMsg.arguments();
            } else {
                tr.ok = false;
                tr.errorName = replyMsg.errorName();
                tr.errorMessage = replyMsg.errorMessage();
            }
            onReply(tr);
        });
}

void DBusPlacementTransport::callFireAndForget(QObject* context, const QString& interface, const QString& method,
                                               const QVariantList& args, const QString& logContext)
{
    if (!context && m_hasOwner && m_owner.isNull()) {
        return;
    }

    QObject* parent = context ? context : m_owner.data();
    if (parent) {
        PhosphorProtocol::ClientHelpers::fireAndForget(parent, interface, method, args, logContext);
        return;
    }

    callAsync(nullptr, interface, method, args, [method, logContext](const TransportReply& reply) {
        if (!reply.ok) {
            const QString& label = logContext.isEmpty() ? method : logContext;
            qCWarning(PhosphorProtocol::lcPhosphorProtocol) << label << "failed:" << reply.errorMessage;
        }
    });
}

void DBusPlacementTransport::sendOneWay(const QString& interface, const QString& method, const QVariantList& args)
{
    PhosphorProtocol::ClientHelpers::sendOneWay(interface, method, args);
}

bool DBusPlacementTransport::connectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                                           const char* slot)
{
    return QDBusConnection::sessionBus().connect(PhosphorProtocol::Service::Name, PhosphorProtocol::Service::ObjectPath,
                                                 interface, signalName, receiver, slot);
}

void DBusPlacementTransport::disconnectSignal(const QString& interface, const QString& signalName, QObject* receiver,
                                              const char* slot)
{
    QDBusConnection::sessionBus().disconnect(PhosphorProtocol::Service::Name, PhosphorProtocol::Service::ObjectPath,
                                             interface, signalName, receiver, slot);
}

void DBusPlacementTransport::loadSettingAsync(QObject* context, const QString& name,
                                              std::function<void(const QVariant&)> onValue)
{
    if (!onValue) {
        return;
    }
    callAsync(context, PhosphorProtocol::Service::Interface::Settings, QStringLiteral("getSetting"), {name},
              [name, onValue = std::move(onValue)](const TransportReply& reply) {
                  if (reply.ok && reply.count() > 0) {
                      onValue(reply.unwrappedAt(0));
                      qCDebug(PhosphorProtocol::lcPhosphorProtocol) << "Loaded" << name;
                  } else {
                      qCWarning(PhosphorProtocol::lcPhosphorProtocol)
                          << "loadSettingAsync: failed to load" << name << ":" << reply.errorMessage;
                  }
              });
}

} // namespace PhosphorCompositor
