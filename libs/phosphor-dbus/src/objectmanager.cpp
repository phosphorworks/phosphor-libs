// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/ObjectManager.h>

#include <PhosphorDBus/Logging.h>

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QLoggingCategory>
#include <QMetaType>
#include <QPointer>

#include <mutex>
#include <utility>
#include <vector>

namespace {

const QString& objectManagerInterface()
{
    static const QString name = QStringLiteral("org.freedesktop.DBus.ObjectManager");
    return name;
}

const QString& getManagedObjectsMethod()
{
    static const QString name = QStringLiteral("GetManagedObjects");
    return name;
}

const QString& interfacesAddedSignal()
{
    static const QString name = QStringLiteral("InterfacesAdded");
    return name;
}

const QString& interfacesRemovedSignal()
{
    static const QString name = QStringLiteral("InterfacesRemoved");
    return name;
}

int dbusArgumentTypeId()
{
    static const int id = qMetaTypeId<QDBusArgument>();
    return id;
}

int dbusObjectPathTypeId()
{
    static const int id = qMetaTypeId<QDBusObjectPath>();
    return id;
}

const QDBusArgument* extractDBusArgument(const QVariant& value)
{
    if (value.typeId() != dbusArgumentTypeId()) {
        return nullptr;
    }
    return static_cast<const QDBusArgument*>(value.constData());
}

QString extractObjectPath(const QVariant& value)
{
    if (value.typeId() == dbusObjectPathTypeId()) {
        const auto* path = static_cast<const QDBusObjectPath*>(value.constData());
        return path ? path->path() : QString();
    }
    return value.value<QDBusObjectPath>().path();
}

// Demarshal an `a{sa{sv}}` (interface-name -> property-dict) container from the
// current position of @p arg. The inner `a{sv}` demarshals straight into
// QVariantMap via Qt's built-in operators, so only the outer map is walked by
// hand.
PhosphorDBus::InterfaceMap demarshalInterfaceMap(const QDBusArgument& arg)
{
    PhosphorDBus::InterfaceMap interfaces;
    arg.beginMap();
    while (!arg.atEnd()) {
        arg.beginMapEntry();
        QString interfaceName;
        QVariantMap properties;
        arg >> interfaceName >> properties;
        arg.endMapEntry();
        interfaces[interfaceName] = std::move(properties);
    }
    arg.endMap();
    return interfaces;
}

// Pull the `as` second argument of InterfacesRemoved out of the message.
// Standard `as` arrives already demarshaled as QStringList. Fall back to
// hand-demarshaling a QDBusArgument for peers that leave it wrapped.
QStringList interfaceNames(const QVariant& value)
{
    if (value.typeId() == QMetaType::QStringList) {
        const auto* list = static_cast<const QStringList*>(value.constData());
        return list ? *list : QStringList{};
    }
    if (const QDBusArgument* arg = extractDBusArgument(value)) {
        QStringList names;
        *arg >> names;
        return names;
    }
    if (value.canConvert<QStringList>()) {
        return value.toStringList();
    }
    return {};
}

struct ManagedObjectEntry
{
    QString path;
    PhosphorDBus::InterfaceMap interfaces;
};

} // namespace

namespace PhosphorDBus {

class ObjectManager::Private
{
public:
    ObjectManager* owner = nullptr;
    QDBusConnection bus;
    QString service;
    QString rootPath;
    const QLoggingCategory* log = nullptr;
    bool ready = false;

    explicit Private(QDBusConnection connection)
        : bus(std::move(connection))
    {
    }

    void requestManagedObjects()
    {
        const QDBusMessage msg =
            QDBusMessage::createMethodCall(service, rootPath, objectManagerInterface(), getManagedObjectsMethod());
        auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(msg), owner);
        QObject::connect(watcher, &QDBusPendingCallWatcher::finished, owner, [this](QDBusPendingCallWatcher* call) {
            call->deleteLater();
            QPointer<ObjectManager> self(owner);
            const QDBusPendingReply<> reply = *call;
            if (reply.isError()) {
                // Debug, not warning: an absent service (e.g. the daemon is not
                // running) is an expected steady state, not an operator-visible
                // fault. The observer surfaces nothing until it appears.
                qCDebug(*log) << "GetManagedObjects failed for" << service << ":" << reply.error().message();
            } else {
                applyManagedObjects(reply.reply());
            }
            if (!self) {
                return;
            }
            // ready fires exactly once, the first time the round-trip
            // terminates (success or error), so a consumer has a deterministic
            // edge after the initial snapshot.
            if (ready) {
                return;
            }
            ready = true;
            Q_EMIT owner->ready();
        });
    }

    // Batch-demarshal the `a{oa{sa{sv}}}` GetManagedObjects reply first, then
    // dispatch each object in a flat pass guarded against slot reentrancy.
    void applyManagedObjects(const QDBusMessage& reply)
    {
        const QVariantList args = reply.arguments();
        const QDBusArgument* arg = args.isEmpty() ? nullptr : extractDBusArgument(args.at(0));
        if (!arg) {
            qCDebug(*log) << "GetManagedObjects returned an unexpected reply shape for" << service;
            return;
        }
        std::vector<ManagedObjectEntry> entries;
        arg->beginMap();
        while (!arg->atEnd()) {
            arg->beginMapEntry();
            QDBusObjectPath path;
            *arg >> path;
            InterfaceMap interfaces = demarshalInterfaceMap(*arg);
            arg->endMapEntry();
            entries.push_back(ManagedObjectEntry{path.path(), std::move(interfaces)});
        }
        arg->endMap();

        QPointer<ObjectManager> self(owner);
        for (const ManagedObjectEntry& entry : entries) {
            if (!self) {
                return;
            }
            Q_EMIT owner->interfacesAdded(entry.path, entry.interfaces);
        }
    }

    void handleInterfacesAdded(const QDBusMessage& message)
    {
        const QVariantList args = message.arguments();
        const QDBusArgument* arg = (args.size() >= 2) ? extractDBusArgument(args.at(1)) : nullptr;
        if (!arg) {
            qCDebug(*log) << "InterfacesAdded with an unexpected shape from" << service;
            return;
        }
        const QString path = extractObjectPath(args.at(0));
        const InterfaceMap interfaces = demarshalInterfaceMap(*arg);
        Q_EMIT owner->interfacesAdded(path, interfaces);
    }

    void handleInterfacesRemoved(const QDBusMessage& message)
    {
        const QVariantList args = message.arguments();
        if (args.size() < 2) {
            qCDebug(*log) << "InterfacesRemoved with an unexpected shape from" << service;
            return;
        }
        const QStringList interfaces = interfaceNames(args.at(1));
        if (interfaces.isEmpty()) {
            // A removal carrying no interface names is either malformed or a
            // no-op; emitting interfacesRemoved(path, {}) would be a signal
            // with no state transition behind it, so drop it.
            qCDebug(*log) << "InterfacesRemoved with no interface names from" << service << "for"
                          << extractObjectPath(args.at(0));
            return;
        }
        Q_EMIT owner->interfacesRemoved(extractObjectPath(args.at(0)), interfaces);
    }
};

ObjectManager::ObjectManager(QDBusConnection connection, QString service, QString rootPath, QObject* parent,
                             const QLoggingCategory* log)
    : QObject(parent)
    , d(std::make_unique<Private>(std::move(connection)))
{
    d->owner = this;
    d->service = std::move(service);
    d->rootPath = std::move(rootPath);
    d->log = log ? log : &lcPhosphorDBus();

    // interfacesAdded carries an InterfaceMap; register it so the signal can
    // also cross a queued (cross-thread) connection. Harmless and idempotent
    // for the common same-thread direct-connection consumer.
    static std::once_flag metaTypeOnce;
    std::call_once(metaTypeOnce, [] {
        qRegisterMetaType<InterfaceMap>("PhosphorDBus::InterfaceMap");
    });

    if (!d->bus.isConnected()) {
        qCWarning(*d->log) << "bus unavailable; ObjectManager inert for" << d->service;
        return;
    }

    // Subscribe before the initial walk so an object that appears between the
    // GetManagedObjects request and its reply is still surfaced.
    const bool addedOk = d->bus.connect(d->service, d->rootPath, objectManagerInterface(), interfacesAddedSignal(),
                                        this, SLOT(_q_onInterfacesAdded(QDBusMessage)));
    const bool removedOk = d->bus.connect(d->service, d->rootPath, objectManagerInterface(), interfacesRemovedSignal(),
                                          this, SLOT(_q_onInterfacesRemoved(QDBusMessage)));
    if (!addedOk || !removedOk) {
        qCWarning(*d->log) << "ObjectManager signal subscription failed for" << d->service;
    }

    d->requestManagedObjects();
}

ObjectManager::~ObjectManager() = default;

QString ObjectManager::service() const
{
    return d->service;
}

QString ObjectManager::rootPath() const
{
    return d->rootPath;
}

bool ObjectManager::isReady() const
{
    return d->ready;
}

void ObjectManager::_q_onInterfacesAdded(const QDBusMessage& message)
{
    d->handleInterfacesAdded(message);
}

void ObjectManager::_q_onInterfacesRemoved(const QDBusMessage& message)
{
    d->handleInterfacesRemoved(message);
}

} // namespace PhosphorDBus
