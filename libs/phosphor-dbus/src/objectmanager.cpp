// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/ObjectManager.h>

#include <PhosphorDBus/Logging.h>

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QHashFunctions>
#include <QLoggingCategory>
#include <QMetaType>
#include <QPointer>
#include <QThread>

#include <memory>
#include <mutex>
#include <unordered_map>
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
    if (arg.currentType() != QDBusArgument::MapType) {
        return interfaces;
    }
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

bool parseInterfacesAddedMessage(const QDBusMessage& message, const QString& service, const QLoggingCategory& log,
                                 QString& outPath, PhosphorDBus::InterfaceMap& outInterfaces)
{
    const QVariantList args = message.arguments();
    const QDBusArgument* arg = (args.size() >= 2) ? extractDBusArgument(args.at(1)) : nullptr;
    if (!arg) {
        qCDebug(log) << "InterfacesAdded with an unexpected shape from" << service;
        return false;
    }
    outPath = extractObjectPath(args.at(0));
    outInterfaces = demarshalInterfaceMap(*arg);
    return true;
}

bool parseInterfacesRemovedMessage(const QDBusMessage& message, const QString& service, const QLoggingCategory& log,
                                   QString& outPath, QStringList& outInterfaces)
{
    const QVariantList args = message.arguments();
    if (args.size() < 2) {
        qCDebug(log) << "InterfacesRemoved with an unexpected shape from" << service;
        return false;
    }
    outInterfaces = interfaceNames(args.at(1));
    if (outInterfaces.isEmpty()) {
        qCDebug(log) << "InterfacesRemoved with no interface names from" << service << "for"
                     << extractObjectPath(args.at(0));
        return false;
    }
    outPath = extractObjectPath(args.at(0));
    return true;
}

struct ManagedObjectEntry
{
    QString path;
    PhosphorDBus::InterfaceMap interfaces;
};

} // namespace

namespace PhosphorDBus {

struct SignalHubKey
{
    QString connectionName;
    QString service;
    QString rootPath;

    bool operator==(const SignalHubKey&) const = default;
};

struct SignalHubKeyHash
{
    std::size_t operator()(const SignalHubKey& key) const noexcept
    {
        return qHashMulti(0, key.connectionName, key.service, key.rootPath);
    }
};

class ObjectManagerSignalHub;

struct SignalHubRegistry
{
    std::mutex mutex;
    std::unordered_map<SignalHubKey, std::weak_ptr<ObjectManagerSignalHub>, SignalHubKeyHash> hubs;
};

namespace {

std::shared_ptr<SignalHubRegistry> sharedHubRegistry()
{
    static const std::shared_ptr<SignalHubRegistry> registry = std::make_shared<SignalHubRegistry>();
    return registry;
}

} // namespace

// Process-wide demarshaler shared for each (connection, service, rootPath) key.
// QtDBus passes one QDBusMessage with a shared QDBusArgument cursor to every
// slot connected on a signal. If multiple ObjectManager instances demarshal
// that message independently, the first drains the cursor and the second
// aborts libdbus. Subscribing once and emitting demarshaled values prevents
// cursor exhaustion and removes duplicate D-Bus match rules.
class ObjectManagerSignalHub : public QObject, public std::enable_shared_from_this<ObjectManagerSignalHub>
{
    Q_OBJECT

public:
    static std::shared_ptr<ObjectManagerSignalHub> acquire(const QDBusConnection& bus, const QString& service,
                                                           const QString& rootPath, const QLoggingCategory* log)
    {
        const auto registry = sharedHubRegistry();
        SignalHubKey key{bus.name(), service, rootPath};

        std::scoped_lock lock(registry->mutex);
        if (const auto it = registry->hubs.find(key); it != registry->hubs.end()) {
            if (auto existing = it->second.lock(); existing && existing->isUsable()) {
                return existing;
            }
            registry->hubs.erase(it);
        }

        auto* rawHub = new ObjectManagerSignalHub(bus, service, rootPath, log, key, registry);
        if (auto* app = QCoreApplication::instance(); app && rawHub->thread() != app->thread()) {
            rawHub->moveToThread(app->thread());
        }

        auto hub = std::shared_ptr<ObjectManagerSignalHub>(rawHub, [](ObjectManagerSignalHub* ptr) {
            if (!ptr) {
                return;
            }
            if (auto reg = ptr->m_registry.lock()) {
                std::scoped_lock regLock(reg->mutex);
                if (const auto it = reg->hubs.find(ptr->m_key); it != reg->hubs.end() && it->second.expired()) {
                    reg->hubs.erase(it);
                }
            }
            ptr->disconnectBusSignals();
            if (QThread::currentThread() == ptr->thread()) {
                delete ptr;
            } else {
                ptr->deleteLater();
            }
        });
        // Connect after constructing the shared_ptr so enable_shared_from_this is
        // initialized before any D-Bus signal can invoke weak_from_this().
        hub->connectBusSignals();

        if (hub->isUsable()) {
            registry->hubs.emplace(std::move(key), hub);
        }
        return hub;
    }

    ~ObjectManagerSignalHub() override = default;

    [[nodiscard]] bool subscribed() const noexcept
    {
        return m_addedConnected && m_removedConnected;
    }

    [[nodiscard]] bool isUsable() const
    {
        return subscribed() && m_bus.isConnected();
    }

Q_SIGNALS:
    void interfacesAdded(const QString& path, const PhosphorDBus::InterfaceMap& interfaces);
    void interfacesRemoved(const QString& path, const QStringList& interfaces);

private Q_SLOTS:
    void onInterfacesAdded(const QDBusMessage& message)
    {
        const auto keepAlive = weak_from_this().lock();
        if (!keepAlive) {
            return;
        }
        QString path;
        InterfaceMap interfaces;
        if (!parseInterfacesAddedMessage(message, m_service, *m_log, path, interfaces)) {
            return;
        }
        Q_EMIT interfacesAdded(path, interfaces);
    }

    void onInterfacesRemoved(const QDBusMessage& message)
    {
        const auto keepAlive = weak_from_this().lock();
        if (!keepAlive) {
            return;
        }
        QString path;
        QStringList interfaces;
        if (!parseInterfacesRemovedMessage(message, m_service, *m_log, path, interfaces)) {
            return;
        }
        Q_EMIT interfacesRemoved(path, interfaces);
    }

private:
    ObjectManagerSignalHub(QDBusConnection bus, QString service, QString rootPath, const QLoggingCategory* log,
                           SignalHubKey key, std::weak_ptr<SignalHubRegistry> registry)
        : m_bus(std::move(bus))
        , m_service(std::move(service))
        , m_rootPath(std::move(rootPath))
        , m_log(log ? log : &lcPhosphorDBus())
        , m_key(std::move(key))
        , m_registry(std::move(registry))
    {
    }

    void connectBusSignals()
    {
        m_addedConnected = m_bus.connect(m_service, m_rootPath, objectManagerInterface(), interfacesAddedSignal(), this,
                                         SLOT(onInterfacesAdded(QDBusMessage)));
        m_removedConnected = m_bus.connect(m_service, m_rootPath, objectManagerInterface(), interfacesRemovedSignal(),
                                           this, SLOT(onInterfacesRemoved(QDBusMessage)));
    }

    void disconnectBusSignals()
    {
        if (m_addedConnected) {
            m_bus.disconnect(m_service, m_rootPath, objectManagerInterface(), interfacesAddedSignal(), this,
                             SLOT(onInterfacesAdded(QDBusMessage)));
            m_addedConnected = false;
        }
        if (m_removedConnected) {
            m_bus.disconnect(m_service, m_rootPath, objectManagerInterface(), interfacesRemovedSignal(), this,
                             SLOT(onInterfacesRemoved(QDBusMessage)));
            m_removedConnected = false;
        }
    }

    QDBusConnection m_bus;
    QString m_service;
    QString m_rootPath;
    const QLoggingCategory* m_log = nullptr;
    SignalHubKey m_key;
    std::weak_ptr<SignalHubRegistry> m_registry;
    bool m_addedConnected = false;
    bool m_removedConnected = false;
};

class ObjectManager::Private
{
public:
    ObjectManager* owner = nullptr;
    QDBusConnection bus;
    QString service;
    QString rootPath;
    const QLoggingCategory* log = nullptr;
    std::shared_ptr<ObjectManagerSignalHub> signalHub;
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
        if (!arg || arg->currentType() != QDBusArgument::MapType) {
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
        QString path;
        InterfaceMap interfaces;
        if (!parseInterfacesAddedMessage(message, service, *log, path, interfaces)) {
            return;
        }
        Q_EMIT owner->interfacesAdded(path, interfaces);
    }

    void handleInterfacesRemoved(const QDBusMessage& message)
    {
        QString path;
        QStringList interfaces;
        if (!parseInterfacesRemovedMessage(message, service, *log, path, interfaces)) {
            return;
        }
        Q_EMIT owner->interfacesRemoved(path, interfaces);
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
    d->signalHub = ObjectManagerSignalHub::acquire(d->bus, d->service, d->rootPath, d->log);
    if (!d->signalHub->subscribed()) {
        qCWarning(*d->log) << "ObjectManager signal subscription failed for" << d->service;
    }
    connect(d->signalHub.get(), &ObjectManagerSignalHub::interfacesAdded, this, &ObjectManager::interfacesAdded);
    connect(d->signalHub.get(), &ObjectManagerSignalHub::interfacesRemoved, this, &ObjectManager::interfacesRemoved);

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

#include "objectmanager.moc"
